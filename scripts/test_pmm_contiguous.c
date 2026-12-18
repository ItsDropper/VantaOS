/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "pmm.h"
#include "ktrace.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#define HIGH_TEST_BASE 0x100000000ULL
static unsigned char high_test_ram[0x400000];

uint64_t paging_physical_address_limit(void) { return PMM_MAX_PHYSICAL_ADDRESS; }
int paging_direct_map_covers_range(uint64_t physical, uint64_t length)
{
    if (length == 0U || length > UINT64_MAX - physical) return 0;
    uint64_t end = physical + length;
    return end <= PMM_IDENTITY_MAP_LIMIT ||
           (physical >= HIGH_TEST_BASE &&
            end <= HIGH_TEST_BASE + sizeof(high_test_ram));
}
uintptr_t paging_physical_to_virtual(uint64_t physical, uint64_t length)
{
    if (physical < PMM_IDENTITY_MAP_LIMIT &&
        length <= PMM_IDENTITY_MAP_LIMIT - physical)
        return (uintptr_t)physical;
    if (!paging_direct_map_covers_range(physical, length)) return 0U;
    return (uintptr_t)(high_test_ram + (size_t)(physical - HIGH_TEST_BASE));
}
uint64_t paging_virtual_to_physical(uintptr_t virtual_address, uint64_t length)
{
    uintptr_t base = (uintptr_t)high_test_ram;
    if (virtual_address < PMM_IDENTITY_MAP_LIMIT &&
        length <= PMM_IDENTITY_MAP_LIMIT - virtual_address)
        return (uint64_t)virtual_address;
    if (virtual_address >= base && length <= sizeof(high_test_ram) &&
        virtual_address - base <= sizeof(high_test_ram) - length)
        return HIGH_TEST_BASE + (uint64_t)(virtual_address - base);
    return UINT64_MAX;
}

/* PMM is tested in isolation; tracing is a no-op in this host harness. */
void ktrace_emit(uint32_t type, uint32_t cpu_id, uint64_t arg0, uint64_t arg1)
{
    (void)type;
    (void)cpu_id;
    (void)arg0;
    (void)arg1;
}


int main(void)
{
    vanta_boot_info_t info;
    void *run = (void *)(uintptr_t)1U;
    uint32_t free_before;

    memset(&info, 0, sizeof(info));
    info.magic = VANTA_BOOT_INFO_MAGIC;
    info.struct_size = sizeof(info);
    info.version = VANTA_BOOT_INFO_VERSION;
    info.source = VANTA_BOOT_SOURCE_MULTIBOOT1;
    info.flags = VANTA_BOOT_FLAG_MEMORY_MAP_VALID |
                 VANTA_BOOT_FLAG_LEGACY_INFO_PRESENT;
    info.memory_region_count = 2U;
    info.kernel_image_start = 0x100000ULL;
    info.kernel_image_end = 0x101000ULL;
    info.legacy_info_address = 0x200000ULL;
    info.legacy_info_length = 0x1000ULL;
    info.legacy_mmap_address = 0x201000ULL;
    info.legacy_mmap_length = 0x1000ULL;
    info.memory_regions[0] = (vanta_memory_region_t){
        .base = 0x100000ULL,
        .length = 0xA000ULL,
        .type = VANTA_MEMORY_USABLE
    };
    info.memory_regions[1] = (vanta_memory_region_t){
        .base = 0x103000ULL,
        .length = 0x1000ULL,
        .type = VANTA_MEMORY_RESERVED
    };

    pmm_initialize(&info);
    assert(pmm_is_initialized());
    assert(pmm_get_free_blocks() == 8U);
    free_before = pmm_get_free_blocks();

    assert(!pmm_alloc_contiguous_blocks(0U, &run));
    assert(run == 0 && pmm_get_free_blocks() == free_before);
    assert(!pmm_alloc_contiguous_blocks(1U, 0));
    assert(!pmm_alloc_contiguous_blocks(7U, &run));
    assert(run == 0 && pmm_get_free_blocks() == free_before);

    assert(pmm_alloc_contiguous_blocks(4U, &run));
    assert(run == (void *)(uintptr_t)0x104000ULL);
    assert(pmm_get_free_blocks() == free_before - 4U);
    pmm_free_block(run);
    pmm_free_block((void *)((uintptr_t)run + PAGE_SIZE));
    pmm_free_block((void *)((uintptr_t)run + 2U * PAGE_SIZE));
    pmm_free_block((void *)((uintptr_t)run + 3U * PAGE_SIZE));
    assert(pmm_get_free_blocks() == free_before);

    /* A second allocation must reuse the same contiguous run after release. */
    run = 0;
    assert(pmm_alloc_contiguous_blocks(4U, &run));
    assert(run == (void *)(uintptr_t)0x104000ULL);
    for (uint32_t i = 0U; i < 4U; ++i)
        pmm_free_block((void *)((uintptr_t)run + (uintptr_t)i * PAGE_SIZE));
    assert(pmm_get_free_blocks() == free_before);

    /* Single-page allocations advance from the next-fit hint. */
    void *single = pmm_alloc_block();
    assert(single == (void *)(uintptr_t)0x101000ULL);
    void *following = pmm_alloc_block();
    assert(following == (void *)(uintptr_t)0x102000ULL);
    pmm_free_block(single);
    pmm_free_block(following);
    assert(pmm_get_free_blocks() == free_before);

    /*
     * Place the next-fit hint inside a four-frame free run. Contiguous
     * allocation must still discover the complete physical run.
     */
    void *prefix_a = pmm_alloc_block();
    void *prefix_b = pmm_alloc_block();
    assert(prefix_a == (void *)(uintptr_t)0x104000ULL);
    assert(prefix_b == (void *)(uintptr_t)0x105000ULL);
    pmm_free_block(prefix_a);
    pmm_free_block(prefix_b);

    run = 0;
    assert(pmm_alloc_contiguous_blocks(4U, &run));
    assert(run == (void *)(uintptr_t)0x104000ULL);
    for (uint32_t i = 0U; i < 4U; ++i)
        pmm_free_block((void *)((uintptr_t)run + (uintptr_t)i * PAGE_SIZE));
    assert(pmm_get_free_blocks() == free_before);

    /*
     * DMA-style constraints must be satisfied by the allocator itself, not
     * merely detected and rejected after an arbitrary run is returned.
     */
    run = NULL;
    assert(pmm_alloc_contiguous_blocks_constrained(
        1U, 0x110000ULL, 8192U, 0U, &run));
    assert(run == (void*)(uintptr_t)0x102000ULL);
    assert(((uintptr_t)run & 8191U) == 0U);
    pmm_free_block(run);
    assert(pmm_get_free_blocks() == free_before);

    /* A two-page DMA segment must fit wholly inside its 8 KiB boundary. */
    run = NULL;
    assert(pmm_alloc_contiguous_blocks_constrained(
        2U, 0x110000ULL, 4096U, 8192U, &run));
    assert(run == (void*)(uintptr_t)0x104000ULL);
    assert(((uintptr_t)run & 8191U) == 0U);
    pmm_free_block(run);
    pmm_free_block((void*)((uintptr_t)run + PAGE_SIZE));
    assert(pmm_get_free_blocks() == free_before);

    run = (void*)(uintptr_t)1U;
    assert(!pmm_alloc_contiguous_blocks_constrained(
        2U, 0x110000ULL, 4096U, 4096U, &run));
    assert(run == NULL);
    assert(!pmm_alloc_contiguous_blocks_constrained(
        1U, 0x110000ULL, 6144U, 0U, &run));
    assert(run == NULL);
    assert(pmm_get_free_blocks() == free_before);

    /* Address-limited single-page allocations must not cross the ceiling. */
    void* limited_a = pmm_alloc_block_below(0x104000ULL);
    void* limited_b = pmm_alloc_block_below(0x104000ULL);
    assert(limited_a == (void*)(uintptr_t)0x101000ULL);
    assert(limited_b == (void*)(uintptr_t)0x102000ULL);
    assert((uintptr_t)limited_a + PAGE_SIZE <= 0x104000ULL);
    assert((uintptr_t)limited_b + PAGE_SIZE <= 0x104000ULL);
    assert(pmm_alloc_block_below(0x101000ULL) == 0);
    pmm_free_block(limited_a);
    pmm_free_block(limited_b);
    assert(pmm_get_free_blocks() == free_before);

    /* Contiguous allocations obey the same complete-range ceiling. */
    run = 0;
    assert(pmm_alloc_contiguous_blocks_below(2U, 0x104000ULL, &run));
    assert(run == (void*)(uintptr_t)0x101000ULL);
    assert((uintptr_t)run + 2U * PAGE_SIZE <= 0x104000ULL);
    pmm_free_block(run);
    pmm_free_block((void*)((uintptr_t)run + PAGE_SIZE));
    run = (void*)(uintptr_t)1U;
    assert(!pmm_alloc_contiguous_blocks_below(3U, 0x104000ULL, &run));
    assert(run == 0);
    assert(pmm_get_free_blocks() == free_before);

    /* A high usable region is released only because its direct map is present. */
    memset(&info, 0, sizeof(info));
    info.magic = VANTA_BOOT_INFO_MAGIC;
    info.struct_size = sizeof(info);
    info.version = VANTA_BOOT_INFO_VERSION;
    info.source = VANTA_BOOT_SOURCE_MULTIBOOT1;
    info.flags = VANTA_BOOT_FLAG_MEMORY_MAP_VALID;
    info.memory_region_count = 2U;
    info.kernel_image_start = 0x100000ULL;
    info.kernel_image_end = 0x101000ULL;
    info.memory_regions[0] = (vanta_memory_region_t){
        .base = HIGH_TEST_BASE,
        .length = sizeof(high_test_ram),
        .type = VANTA_MEMORY_USABLE
    };
    info.memory_regions[1] = (vanta_memory_region_t){
        .base = HIGH_TEST_BASE + PAGE_SIZE,
        .length = PAGE_SIZE,
        .type = VANTA_MEMORY_RESERVED
    };
    pmm_initialize(&info);
    assert(pmm_is_initialized());
    assert(pmm_get_free_blocks() == 1023U);

    void* high = pmm_alloc_block_any();
    assert(high == high_test_ram);
    assert(paging_virtual_to_physical((uintptr_t)high, PAGE_SIZE) ==
           HIGH_TEST_BASE);
    memset(high, 0xA5, PAGE_SIZE);
    assert(high_test_ram[0] == 0xA5U);
    pmm_free_block(high);
    assert(pmm_get_free_blocks() == 1023U);

    void* high_run = 0;
    assert(pmm_alloc_contiguous_blocks_below(
        2U, HIGH_TEST_BASE + sizeof(high_test_ram), &high_run));
    uint64_t high_run_physical = paging_virtual_to_physical(
        (uintptr_t)high_run, 2U * PAGE_SIZE);
    assert(high_run_physical == HIGH_TEST_BASE + 2U * PAGE_SIZE);
    memset(high_run, 0x5A, 2U * PAGE_SIZE);
    assert(high_test_ram[2U * PAGE_SIZE] == 0x5AU);
    pmm_free_block(high_run);
    pmm_free_block((void*)((uintptr_t)high_run + PAGE_SIZE));
    assert(pmm_get_free_blocks() == 1023U);

    /* A high usable descriptor without a direct-map PDE must stay reserved. */
    memset(&info, 0, sizeof(info));
    info.magic = VANTA_BOOT_INFO_MAGIC;
    info.struct_size = sizeof(info);
    info.version = VANTA_BOOT_INFO_VERSION;
    info.source = VANTA_BOOT_SOURCE_MULTIBOOT1;
    info.flags = VANTA_BOOT_FLAG_MEMORY_MAP_VALID;
    info.memory_region_count = 1U;
    info.kernel_image_start = 0x100000ULL;
    info.kernel_image_end = 0x101000ULL;
    info.memory_regions[0] = (vanta_memory_region_t){
        .base = HIGH_TEST_BASE + 0x800000ULL,
        .length = 0x200000ULL,
        .type = VANTA_MEMORY_USABLE
    };
    pmm_initialize(&info);
    assert(pmm_is_initialized());
    assert(pmm_get_total_blocks() >
           (HIGH_TEST_BASE + 0x800000ULL) / PAGE_SIZE);
    assert(pmm_get_free_blocks() == 0U);
    assert(pmm_alloc_block_any() == 0);
    return 0;
}
