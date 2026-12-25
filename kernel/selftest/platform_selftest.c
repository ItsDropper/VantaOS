/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "selftest.h"
#include "heap.h"

#include <stdint.h>
#include "cpu_local.h"
#include "paging.h"
#include "pmm.h"
#include "serial.h"
#include "spinlock.h"
#include "user_mode_selftest.h"
#include "../proc/process_internal.h"
#include "../../mm/paging_internal.h"

#ifdef VANTAOS_SELF_TEST
static void spinlock_primitive_probe(void)
{
    spinlock_t lock = SPINLOCK_INITIALIZER;
    uint64_t flags = 0;
    int ok = spinlock_try_lock_irqsave(&lock, &flags);
    ok = !spinlock_try_lock(&lock) && ok;
    spinlock_unlock_irqrestore(&lock, flags);

    flags = 0;
    int reacquired = spinlock_try_lock_irqsave(&lock, &flags);
    ok = reacquired && ok;
    if (reacquired)
        spinlock_unlock_irqrestore(&lock, flags);

    serial_write(ok ?
        "VANTAOS_SPINLOCK_PRIMITIVE_OK\n" :
        "VANTAOS_SPINLOCK_PRIMITIVE_FAIL\n");
}

static void kernel_mapping_probe(void)
{
    const uintptr_t window_end =
        (uintptr_t)(PAGING_MMIO_BASE + PAGING_MMIO_SIZE);
    uintptr_t virtual_address = 0U;
    void* first_frame = pmm_alloc_block();
    void* replacement_frame = pmm_alloc_block();
    int mapped = 0;
    int ok = first_frame != NULL && replacement_frame != NULL;

    /* Find an unused MMIO-window slot without disturbing live mappings. */
    for (uintptr_t candidate = window_end;
         candidate > (uintptr_t)PAGING_MMIO_BASE;)
    {
        candidate -= PAGE_SIZE;
        if ((paging_get_page_flags(candidate) & PAGE_PRESENT) == 0U)
        {
            virtual_address = candidate;
            break;
        }
    }
    ok = ok && virtual_address != 0U;

    if (ok)
    {
        mapped = paging_map_page(virtual_address,
                                 (uintptr_t)first_frame);
        ok = mapped &&
             !paging_map_page(virtual_address,
                              (uintptr_t)replacement_frame) &&
             paging_get_physical(virtual_address) ==
                 (uintptr_t)first_frame;
    }

    if (mapped)
    {
        paging_unmap_page(virtual_address);
        ok = ok && paging_get_physical(virtual_address) == 0U;
    }
    if (first_frame)
        pmm_free_block(first_frame);
    if (replacement_frame)
        pmm_free_block(replacement_frame);

    serial_write(ok ?
        "VANTAOS_KERNEL_MAPPING_GUARDS_OK\n" :
        "VANTAOS_KERNEL_MAPPING_GUARDS_FAIL\n");
}

static void kernel_heap_shared_mapping_probe(void)
{
    const uintptr_t probe_address =
        (uintptr_t)HEAP_VIRTUAL_BASE + (uintptr_t)HEAP_MAX_SIZE - PAGE_SIZE;
    void* frame = pmm_alloc_block();
    paging_address_space_t* space = paging_create_address_space();
    uint64_t physical = frame ?
        paging_virtual_to_physical((uintptr_t)frame, PAGE_SIZE) : UINT64_MAX;
    int mapped = 0;
    int unmapped = 0;
    int ok = frame != NULL && space != NULL &&
             physical != UINT64_MAX &&
             paging_get_physical(probe_address) == 0U;

    if (ok)
    {
        paging_switch_address_space(space);
        ok = paging_get_current_address_space() == space;
        mapped = paging_map_fresh_kernel_heap_page(probe_address,
                                              (uintptr_t)physical);
        ok = mapped && ok;
        if (mapped)
        {
            volatile uint64_t* probe =
                (volatile uint64_t*)probe_address;
            *probe = 0x56414E5441484541ULL;
            ok = *probe == 0x56414E5441484541ULL && ok;
        }

        size_t heap_before = heap_get_total_size();
        size_t free_before = heap_get_free_size();
        if (free_before <= HEAP_MAX_SIZE - PAGE_SIZE)
        {
            size_t request = free_before + PAGE_SIZE;
            void* allocation = kmalloc(request);
            size_t heap_after = heap_get_total_size();
            ok = allocation != NULL && heap_after > heap_before && ok;
            if (allocation)
            {
                volatile uint8_t* bytes = (volatile uint8_t*)allocation;
                bytes[0] = 0x5AU;
                bytes[request - 1U] = 0xA5U;
                ok = bytes[0] == 0x5AU &&
                     bytes[request - 1U] == 0xA5U && ok;
                kfree(allocation);
            }
        }
        else
            ok = 0;

        paging_switch_address_space(paging_get_kernel_address_space());
        if (mapped)
        {
            ok = paging_get_physical(probe_address) ==
                 (uintptr_t)physical && ok;
            paging_unmap_page(probe_address);
            unmapped = paging_get_physical(probe_address) == 0U;
            ok = unmapped && ok;
        }
    }

    if (space)
    {
        if (paging_get_current_address_space() == space)
            paging_switch_address_space(paging_get_kernel_address_space());
        ok = paging_destroy_address_space(space) && ok;
    }
    /* Never free a frame while a test mapping might still reference it. */
    if (frame && (!mapped || unmapped))
        pmm_free_block(frame);

    serial_write(ok ?
        "VANTAOS_KERNEL_HEAP_SHARED_MAPPING_OK\n" :
        "VANTAOS_KERNEL_HEAP_SHARED_MAPPING_FAIL\n");
}

static void unpublished_image_cleanup_probe(void)
{
    const uint32_t free_before = pmm_get_free_blocks();
    paging_address_space_t* space = paging_create_address_space();
    void* code_frame = pmm_alloc_block();
    void* stack_frame = pmm_alloc_block();
    int ok = space != NULL && code_frame != NULL && stack_frame != NULL;
    int code_mapped = 0;
    int stack_mapped = 0;

    if (ok)
    {
        code_mapped = paging_map_user_page_ex(
            space, (uintptr_t)PAGING_USER_BASE,
            (uintptr_t)code_frame, 0, 1);
        stack_mapped = paging_map_user_page_ex(
            space, (uintptr_t)(PAGING_USER_BASE + PAGE_SIZE),
            (uintptr_t)stack_frame, 1, 0);
        ok = code_mapped && stack_mapped;
    }

    if (ok)
    {
        /* Destruction must fail while this CPU still has the space loaded. */
        paging_switch_address_space(space);
        /* Deterministically model a teardown blocked by an outstanding shootdown. */
        __atomic_store_n(&space->pending_shootdowns, 1U, __ATOMIC_RELEASE);
        process_release_unpublished_user_image(space, code_frame, stack_frame);
        ok = space->used != 0 &&
             paging_get_physical((uintptr_t)PAGING_USER_BASE) ==
                 (uintptr_t)code_frame &&
             paging_get_physical((uintptr_t)(PAGING_USER_BASE + PAGE_SIZE)) ==
                 (uintptr_t)stack_frame &&
             pmm_get_free_blocks() < free_before;
        __atomic_store_n(&space->pending_shootdowns, 0U, __ATOMIC_RELEASE);
        paging_switch_address_space(paging_get_kernel_address_space());

        /* Once inactive, teardown and frame release must complete. */
        process_release_unpublished_user_image(space, code_frame, stack_frame);
        ok = ok && space->used == 0 &&
             pmm_get_free_blocks() == free_before;
    }
    else
    {
        if (space)
        {
            if (paging_get_current_address_space() == space)
                paging_switch_address_space(paging_get_kernel_address_space());
            process_release_unpublished_user_image(space, code_frame, stack_frame);
        }
        else
        {
            if (code_frame)
                pmm_free_block(code_frame);
            if (stack_frame)
                pmm_free_block(stack_frame);
        }
    }

    serial_write(ok ?
        "VANTAOS_UNPUBLISHED_IMAGE_CLEANUP_OK\n" :
        "VANTAOS_UNPUBLISHED_IMAGE_CLEANUP_FAIL\n");
}

static void address_space_lifecycle_probe(void)
{
    int ok = paging_selftest_address_space_lifecycle();
    serial_write(ok ?
        "VANTAOS_ADDRESS_SPACE_LIFECYCLE_OK\n" :
        "VANTAOS_ADDRESS_SPACE_LIFECYCLE_FAIL\n");
}

static void user_mapping_probe(void)
{
    paging_address_space_t* space = paging_create_address_space();
    void* writable_frame = pmm_alloc_block();
    void* readonly_frame = pmm_alloc_block();
    int ok = space != NULL && writable_frame != NULL &&
             readonly_frame != NULL;
    int per_cpu_ok = 0;
    const cpu_local_t* bsp_local = cpu_local_current();
    int writable_mapped = 0;
    int readonly_mapped = 0;

    if (ok)
    {
        writable_mapped = paging_map_user_page(
            space, (uintptr_t)PAGING_USER_BASE,
            (uintptr_t)writable_frame, 1);
        readonly_mapped = paging_map_user_page(
            space, (uintptr_t)(PAGING_USER_BASE + PAGE_SIZE),
            (uintptr_t)readonly_frame, 0);

        ok = writable_mapped && readonly_mapped;
        ok = !paging_map_user_page(
            space, (uintptr_t)PAGING_USER_BASE,
            (uintptr_t)writable_frame, 1) && ok;
        ok = !paging_map_user_page(
            space, (uintptr_t)(PAGING_USER_BASE + 1U),
            (uintptr_t)writable_frame, 1) && ok;
        ok = !paging_map_user_page(
            space, (uintptr_t)0x100000U,
            (uintptr_t)writable_frame, 1) && ok;
    }

    if (space && ok)
    {
        paging_switch_address_space(space);
        ok = paging_get_current_address_space() == space && ok;
        per_cpu_ok = paging_get_current_address_space() == space &&
                     bsp_local &&
                     bsp_local->current_address_space == space &&
                     (space->active_cpu_mask &
                      (1U << bsp_local->logical_id)) != 0U &&
                     space->pending_shootdowns == 0U;
        for (uint32_t cpu = 0; cpu < cpu_local_capacity(); cpu++)
        {
            const cpu_local_t* local = cpu_local_get(cpu);
            if (local && local != bsp_local)
                per_cpu_ok =
                    local->current_address_space ==
                    paging_get_kernel_address_space() && per_cpu_ok;
        }
        ok = paging_get_physical(
            (uintptr_t)(PAGING_USER_BASE + 64U)) ==
            (uintptr_t)writable_frame + 64U && ok;
        ok = (paging_get_page_flags(
            (uintptr_t)PAGING_USER_BASE) &
            (PAGE_PRESENT | PAGE_USER | PAGE_WRITE)) ==
            (PAGE_PRESENT | PAGE_USER | PAGE_WRITE) && ok;
        ok = (paging_get_page_flags(
            (uintptr_t)(PAGING_USER_BASE + PAGE_SIZE)) &
            (PAGE_PRESENT | PAGE_USER)) ==
            (PAGE_PRESENT | PAGE_USER) && ok;
        ok = (paging_get_page_flags(
            (uintptr_t)(PAGING_USER_BASE + PAGE_SIZE)) &
            PAGE_WRITE) == 0 && ok;

        if (ok)
        {
            volatile uint64_t* user_word =
                (volatile uint64_t*)(uintptr_t)(PAGING_USER_BASE + 64U);
            *user_word = 0x56414E5441555345ULL;
            ok = *user_word == 0x56414E5441555345ULL;
        }
    }

    if (space)
    {
        if (paging_get_current_address_space() == space)
        {
            if (writable_mapped)
                ok = paging_unmap_user_page(
                    space, (uintptr_t)PAGING_USER_BASE) && ok;
            if (readonly_mapped)
                ok = paging_unmap_user_page(
                    space, (uintptr_t)(PAGING_USER_BASE + PAGE_SIZE)) && ok;
            ok = paging_get_physical(
                (uintptr_t)PAGING_USER_BASE) == 0 && ok;
            paging_switch_address_space(paging_get_kernel_address_space());
            per_cpu_ok =
                paging_get_current_address_space() ==
                paging_get_kernel_address_space() &&
                space->active_cpu_mask == 0U &&
                space->pending_shootdowns == 0U && per_cpu_ok;
        }
        paging_destroy_address_space(space);
        per_cpu_ok = space->used == 0 &&
                     space->active_cpu_mask == 0U &&
                     space->pending_shootdowns == 0U && per_cpu_ok;
    }

    if (writable_frame)
        pmm_free_block(writable_frame);
    if (readonly_frame)
        pmm_free_block(readonly_frame);

    serial_write(per_cpu_ok ?
        "VANTAOS_PER_CPU_ADDRESS_SPACE_OK\n" :
        "VANTAOS_PER_CPU_ADDRESS_SPACE_FAIL\n");
    serial_write(ok ?
        "VANTAOS_USER_MAPPING_OK\n" :
        "VANTAOS_USER_MAPPING_FAIL\n");
}

static void high_memory_allocator_probe(void)
{
    const uint64_t high_memory_start = 0x100000000ULL;
    void* frame = pmm_alloc_block_in_range(
        high_memory_start, PMM_MAX_PHYSICAL_ADDRESS);
    if (!frame)
    {
        serial_write(pmm_get_total_blocks() <=
                     high_memory_start / PAGE_SIZE ?
                     "VANTAOS_PMM_HIGH_MEMORY_SKIPPED\n" :
                     "VANTAOS_PMM_HIGH_MEMORY_FAIL\n");
        return;
    }

    uint64_t physical = paging_virtual_to_physical(
        (uintptr_t)frame, PAGE_SIZE);
    int ok = physical >= high_memory_start &&
             physical < PMM_MAX_PHYSICAL_ADDRESS;
    if (ok)
    {
        volatile uint64_t* probe = (volatile uint64_t*)frame;
        uint64_t original = *probe;
        *probe = 0x56414E5441484947ULL;
        ok = *probe == 0x56414E5441484947ULL;
        *probe = original;
    }

    pmm_free_block(frame);
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_FAIL\n");
}

void kernel_platform_selftest(void)
{
    spinlock_primitive_probe();
    high_memory_allocator_probe();
    kernel_mapping_probe();
    int tlb_shootdown_ok = paging_tlb_shootdown(
        paging_get_kernel_address_space(), (uintptr_t)0xC0000000ULL);
    serial_write(tlb_shootdown_ok ?
        "VANTAOS_TLB_SHOOTDOWN_OK\n" :
        "VANTAOS_TLB_SHOOTDOWN_FAIL\n");
    int tlb_pending_service_ok =
        paging_tlb_shootdown_selftest_pending_service();
    serial_write(tlb_pending_service_ok ?
        "VANTAOS_TLB_PENDING_SERVICE_OK\n" :
        "VANTAOS_TLB_PENDING_SERVICE_FAIL\n");
    address_space_lifecycle_probe();
    user_mapping_probe();
    unpublished_image_cleanup_probe();
    storage_framework_selftest();
    (void)user_mode_selftest_run();
}
void kernel_heap_selftest(void)
{
    kernel_heap_shared_mapping_probe();
}
#endif
