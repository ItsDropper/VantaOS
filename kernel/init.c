/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "kernel_init.h"
#include "ktrace.h"

#include "apic.h"
#include "cpu_features.h"
#include "drivers_init.h"
#include "gdt.h"
#include "heap.h"
#include "interrupts.h"
#include "paging.h"
#include "panic.h"
#include "pci.h"
#include "pmm.h"
#include "serial.h"
#include "smp.h"
#ifdef VANTAOS_SELF_TEST
#include "selftest/selftest.h"
#endif

static inline unsigned long long read_tsc(void)
{
    unsigned int low;
    unsigned int high;

    __asm__ volatile (
        "rdtsc"
        : "=a"(low), "=d"(high)
    );

    return ((unsigned long long)high << 32) | low;
}

static unsigned long long boot_gdt;
static unsigned long long boot_interrupts;

#ifdef VANTAOS_PMM_HIGH_MEMORY_TEST
static void pmm_high_memory_boot_probe(void)
{
    const uint64_t minimum = 0x100000000ULL;
    void* frame = pmm_alloc_block_in_range(
        minimum, PMM_MAX_PHYSICAL_ADDRESS);
    if (!frame)
    {
        serial_write(pmm_get_total_blocks() <= minimum / PAGE_SIZE ?
                     "VANTAOS_PMM_HIGH_MEMORY_SKIPPED\n" :
                     "VANTAOS_PMM_HIGH_MEMORY_FAIL\n");
        return;
    }

    uint64_t physical = paging_virtual_to_physical(
        (uintptr_t)frame, PAGE_SIZE);
    int ok = physical >= minimum && physical < PMM_MAX_PHYSICAL_ADDRESS;
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_PHYS_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_PHYS_FAIL\n");
    paging_address_space_t* test_space = NULL;
    if (ok)
    {
        test_space = paging_create_address_space();
        ok = test_space != NULL;
    }
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_SPACE_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_SPACE_FAIL\n");
    if (ok)
    {
        ok = paging_map_user_page_ex(test_space, PAGING_USER_BASE,
                                     (uintptr_t)physical, 1, 0);
    }
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_MAP_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_MAP_FAIL\n");
    if (ok)
    {
        /*
         * The direct-map PML4 slot must remain shared while the CPU runs with
         * a user CR3; otherwise kernel access to this high frame faults.
         */
        paging_switch_address_space(test_space);
        volatile uint64_t* probe = (volatile uint64_t*)frame;
        uint64_t original = *probe;
        *probe = 0x56414E5441484947ULL;
        ok = *probe == 0x56414E5441484947ULL;
        *probe = original;
        paging_switch_address_space(paging_get_kernel_address_space());
    }
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_ACCESS_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_ACCESS_FAIL\n");
    if (test_space && !paging_destroy_address_space(test_space))
        ok = 0;
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_DESTROY_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_DESTROY_FAIL\n");

    pmm_free_block(frame);
    serial_write(ok ? "VANTAOS_PMM_HIGH_MEMORY_OK\n" :
                      "VANTAOS_PMM_HIGH_MEMORY_FAIL\n");
}
#endif

void kernel_initialize(const vanta_boot_info_t* boot_info)
{
    ktrace_emit(KTRACE_EVENT_BOOT_PHASE, KTRACE_CPU_UNKNOWN, 0U, 1U);
    /* Inventory capabilities before any subsystem considers optional ISA. */
    if (!cpu_features_initialize())
        serial_write("VANTAOS_CPU_DISCOVERY_UNAVAILABLE\n");

    /* Phase 1: establish CPU tables, then map validated RAM before PMM uses it. */
    gdt_initialize();
    boot_gdt = read_tsc();
    ktrace_emit(KTRACE_EVENT_BOOT_PHASE, KTRACE_CPU_UNKNOWN, 1U, 2U);

    paging_initialize(boot_info);
    pmm_initialize(boot_info);
#ifdef VANTAOS_PMM_HIGH_MEMORY_TEST
    pmm_high_memory_boot_probe();
#endif
    ktrace_emit(KTRACE_EVENT_BOOT_PHASE, KTRACE_CPU_UNKNOWN, 2U,
                pmm_is_initialized() ? 1U : 0U);
    interrupts_initialize();
    boot_interrupts = read_tsc();

    /* Phase 2: interrupt controller and CPU topology. */
    apic_initialize();
    smp_init_result_t smp_result = smp_initialize();
    ktrace_emit(KTRACE_EVENT_BOOT_PHASE, KTRACE_CPU_UNKNOWN, 3U,
                (uint64_t)smp_result);
    if (smp_result == SMP_INIT_FAILED)
    {
        serial_write("VANTAOS_SMP_INIT_FATAL_FAIL\n");
        kernel_panic_halt_all();
    }
#ifdef VANTAOS_SELF_TEST
    kernel_platform_selftest();
#endif

    /* Phase 3: bus discovery and allocation services precede device drivers. */
    pci_initialize();
    ktrace_emit(KTRACE_EVENT_BOOT_PHASE, KTRACE_CPU_UNKNOWN, 4U, 1U);
    heap_initialize();
#ifdef VANTAOS_SELF_TEST
    kernel_heap_selftest();
#endif

    /* Phase 4: hand ownership to the bus/device subsystem coordinators. */
    drivers_initialize();
    ktrace_emit(KTRACE_EVENT_DRIVER_INIT, KTRACE_CPU_UNKNOWN, 1U, 0U);
    ktrace_emit(KTRACE_EVENT_BOOT_PHASE, KTRACE_CPU_UNKNOWN, 5U, 1U);
}

unsigned long long kernel_boot_gdt(void)
{
    return boot_gdt;
}

unsigned long long kernel_boot_interrupts(void)
{
    return boot_interrupts;
}
