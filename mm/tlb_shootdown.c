/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "paging.h"
#include "cpu_local.h"
#include "apic.h"

#include <stdint.h>

#define TLB_SHOOTDOWN_VECTOR 0xF4U
#define TLB_SHOOTDOWN_SPIN_LIMIT 100000000U
static volatile uint32_t tlb_shootdown_lock;
static uint64_t tlb_shootdown_generation;



static inline void invalidate_page(uintptr_t address)
{
    __asm__ volatile ("invlpg (%0)" : : "r"(address) : "memory");
}

/*
 * Service a published mailbox without EOI. A caller that entered with IF=0
 * cannot wait for the IPI handler while contending for the shootdown lock:
 * the lock owner may be waiting for this CPU's acknowledgement. The
 * invalidation itself is safe to perform synchronously in that critical
 * section; a later delivered IPI will observe an empty mailbox and EOI.
 */
static void paging_tlb_shootdown_service_pending(cpu_local_t* local)
{
    if (!local || local->self != local || local->online == 0U)
        return;

    uint32_t pending = __atomic_exchange_n(
        &local->tlb_request_pending, 0U, __ATOMIC_ACQUIRE);
    if (pending == 0U)
        return;

    uint64_t generation = __atomic_load_n(
        &local->tlb_request_generation, __ATOMIC_RELAXED);
    paging_address_space_t* target_space = __atomic_load_n(
        &local->tlb_address_space, __ATOMIC_RELAXED);
    uintptr_t address = __atomic_load_n(
        &local->tlb_address, __ATOMIC_RELAXED);

    if (!target_space ||
        __atomic_load_n(&local->current_address_space,
                        __ATOMIC_ACQUIRE) == target_space)
        invalidate_page(address);

    __atomic_store_n(&local->tlb_ack_generation, generation,
                     __ATOMIC_RELEASE);
}

/*
 * One outstanding shootdown is allowed globally until every targeted CPU has
 * acknowledged it. This keeps the per-CPU mailbox single-slot and prevents a
 * later request from overwriting an unacknowledged invalidation.
 */
int paging_tlb_shootdown(paging_address_space_t* address_space,
                         uintptr_t virtual_address)
{
    if (!address_space ||
        __atomic_load_n(&address_space->used, __ATOMIC_ACQUIRE) == 0 ||
        (virtual_address & (PAGE_SIZE - 1U)) != 0)
        return 0;

    /*
     * The kernel page tables are shared by every address space. A change to
     * that root must invalidate the translation on every online CPU, even
     * when it is currently executing a user address space.
     */
    int global_mapping = address_space == paging_get_kernel_address_space();

    uint64_t saved_flags;
    __asm__ volatile ("pushfq; popq %0" : "=r"(saved_flags));

    /*
     * Keep interrupts enabled while waiting for the global lock: the current
     * CPU may itself be a target of the lock holder's shootdown. Disable local
     * interrupts only after acquiring the lock, and only restore their prior
     * state when leaving the critical section.
     */
    cpu_local_t* current = cpu_local_current();
    uint32_t spins = 0;
    while (__atomic_exchange_n(&tlb_shootdown_lock, 1U,
                               __ATOMIC_ACQUIRE) != 0U)
    {
        if ((saved_flags & (1ULL << 9)) == 0U && current &&
            __atomic_load_n(&current->tlb_request_pending,
                            __ATOMIC_ACQUIRE) != 0U)
            paging_tlb_shootdown_service_pending(current);
        if (spins++ >= TLB_SHOOTDOWN_SPIN_LIMIT)
            return 0;
        __asm__ volatile ("pause" ::: "memory");
    }
    __asm__ volatile ("cli" ::: "memory");
    if (current && current->self == current &&
        (global_mapping ||
         __atomic_load_n(&current->current_address_space, __ATOMIC_ACQUIRE) ==
             address_space))
        invalidate_page(virtual_address);

    uint64_t generation = ++tlb_shootdown_generation;
    if (generation == 0U)
        generation = ++tlb_shootdown_generation;

    uint64_t expected[CPU_LOCAL_MAX] = {0};
    int ok = 1;
    for (uint32_t i = 0; i < cpu_local_capacity(); i++)
    {
        cpu_local_t* target = (cpu_local_t*)cpu_local_get(i);
        if (!target || target == current ||
            __atomic_load_n(&target->online, __ATOMIC_ACQUIRE) == 0U ||
            (!global_mapping &&
             __atomic_load_n(&target->current_address_space,
                             __ATOMIC_ACQUIRE) != address_space))
            continue;

        /* NULL is the mailbox's explicit all-address-spaces target. */
        __atomic_store_n(&target->tlb_address_space,
                         global_mapping ? NULL : address_space,
                         __ATOMIC_RELAXED);
        __atomic_store_n(&target->tlb_address, virtual_address,
                         __ATOMIC_RELAXED);
        __atomic_store_n(&target->tlb_request_generation, generation,
                         __ATOMIC_RELAXED);
        __atomic_store_n(&target->tlb_request_pending, 1U,
                         __ATOMIC_RELEASE);

        if (!apic_send_fixed_ipi(target->apic_id, TLB_SHOOTDOWN_VECTOR))
        {
            ok = 0;
            continue;
        }
        expected[i] = generation;
    }

    if (!ok)
    {
        /*
         * Fail closed: an IPI delivery failure means a CPU may retain a stale
         * translation. Keep the mailbox lock held rather than permit another
         * request to overwrite this possibly-undelivered one.
         */
        if (saved_flags & (1ULL << 9))
            __asm__ volatile ("sti" ::: "memory");
        return 0;
    }

    spins = 0;
    for (;;)
    {
        int pending = 0;
        for (uint32_t i = 0; i < cpu_local_capacity(); i++)
        {
            if (expected[i] == 0U)
                continue;
            const cpu_local_t* target = cpu_local_get(i);
            /*
             * Acknowledgements identify one exact serialized request. Ordered
             * comparisons are invalid when the 64-bit generation wraps: an
             * old UINT64_MAX acknowledgement would look newer than generation
             * 1. No later request can be published while this lock is held, so
             * only equality means this target completed the current request.
             */
            if (!target ||
                __atomic_load_n(&target->tlb_ack_generation,
                                __ATOMIC_ACQUIRE) != expected[i])
                pending = 1;
        }

        if (!pending)
            break;
        if (spins++ >= TLB_SHOOTDOWN_SPIN_LIMIT)
        {
            /*
             * Fail closed on a non-responsive target: do not recycle its
             * mailbox while it may still need to acknowledge this request.
             */
            if (saved_flags & (1ULL << 9))
                __asm__ volatile ("sti" ::: "memory");
            return 0;
        }
        __asm__ volatile ("pause" ::: "memory");
    }

    __atomic_store_n(&tlb_shootdown_lock, 0U, __ATOMIC_RELEASE);
    if (saved_flags & (1ULL << 9))
        __asm__ volatile ("sti" ::: "memory");
    return ok;
}

void paging_tlb_shootdown_handle_interrupt(void)
{
    paging_tlb_shootdown_service_pending(cpu_local_current());
    apic_send_eoi();
}

#ifdef VANTAOS_SELF_TEST
int paging_tlb_shootdown_selftest_pending_service(void)
{
    uint64_t saved_flags;
    __asm__ volatile ("pushfq; popq %0" : "=r"(saved_flags));
    cpu_local_t* local = cpu_local_current();
    if (!local || local->self != local || local->online == 0U)
        return 0;

    uint32_t spins = 0U;
    while (__atomic_exchange_n(&tlb_shootdown_lock, 1U,
                               __ATOMIC_ACQUIRE) != 0U)
    {
        if ((saved_flags & (1ULL << 9)) == 0U &&
            __atomic_load_n(&local->tlb_request_pending,
                            __ATOMIC_ACQUIRE) != 0U)
            paging_tlb_shootdown_service_pending(local);
        if (spins++ >= TLB_SHOOTDOWN_SPIN_LIMIT)
            return 0;
        __asm__ volatile ("pause" ::: "memory");
    }
    __asm__ volatile ("cli" ::: "memory");

    if (__atomic_load_n(&local->tlb_request_pending,
                        __ATOMIC_ACQUIRE) != 0U)
    {
        __atomic_store_n(&tlb_shootdown_lock, 0U, __ATOMIC_RELEASE);
        if (saved_flags & (1ULL << 9))
            __asm__ volatile ("sti" ::: "memory");
        return 0;
    }

    paging_address_space_t* old_space = __atomic_load_n(
        &local->tlb_address_space, __ATOMIC_RELAXED);
    uintptr_t old_address = __atomic_load_n(
        &local->tlb_address, __ATOMIC_RELAXED);
    uint64_t old_generation = __atomic_load_n(
        &local->tlb_request_generation, __ATOMIC_RELAXED);
    uint64_t old_ack = __atomic_load_n(
        &local->tlb_ack_generation, __ATOMIC_RELAXED);
    uint64_t test_generation = old_ack + 1U;
    if (test_generation == 0U)
        test_generation = 1U;

    __atomic_store_n(&local->tlb_address_space, NULL, __ATOMIC_RELAXED);
    __atomic_store_n(&local->tlb_address, (uintptr_t)0xC0000000ULL,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&local->tlb_request_generation, test_generation,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&local->tlb_request_pending, 1U, __ATOMIC_RELEASE);
    paging_tlb_shootdown_service_pending(local);

    int ok = __atomic_load_n(&local->tlb_request_pending,
                             __ATOMIC_ACQUIRE) == 0U &&
             __atomic_load_n(&local->tlb_ack_generation,
                             __ATOMIC_ACQUIRE) == test_generation;

    __atomic_store_n(&local->tlb_address_space, old_space, __ATOMIC_RELAXED);
    __atomic_store_n(&local->tlb_address, old_address, __ATOMIC_RELAXED);
    __atomic_store_n(&local->tlb_request_generation, old_generation,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&local->tlb_ack_generation, old_ack, __ATOMIC_RELAXED);
    __atomic_store_n(&tlb_shootdown_lock, 0U, __ATOMIC_RELEASE);
    if (saved_flags & (1ULL << 9))
        __asm__ volatile ("sti" ::: "memory");
    return ok;
}
#endif

