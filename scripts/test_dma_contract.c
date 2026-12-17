/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "dma.h"
#include "paging.h"

#include <assert.h>
#include <stdint.h>

/* Allocation paths are not exercised by this pure validation contract test. */
uint64_t paging_virtual_to_physical(uintptr_t address, uint64_t length)
{ (void)length; return (uint64_t)address; }
int pmm_is_initialized(void) { return 0; }
void* pmm_alloc_block(void) { return 0; }
void* pmm_alloc_block_below(uint64_t limit) { (void)limit; return 0; }
int pmm_alloc_contiguous_blocks(uint32_t count, void** base)
{ (void)count; (void)base; return 0; }
int pmm_alloc_contiguous_blocks_below(uint32_t count, uint64_t limit,
                                      void** base)
{ (void)count; (void)limit; (void)base; return 0; }
int pmm_alloc_contiguous_blocks_constrained(uint32_t count, uint64_t limit,
    uint64_t alignment, uint64_t boundary, void** base)
{ (void)count; (void)limit; (void)alignment; (void)boundary; (void)base; return 0; }
static void* freed_page;
void pmm_free_block(void* page) { freed_page = page; }

int main(void)
{
    dma_page_t page = {
        .virtual_address = (void*)(uintptr_t)0x1000U,
        .physical_address = 0x1000U,
        .size = 4096U
    };
    dma_device_t device = {
        .dma_mask = 0x1FFFU, .address_bits = 13U, .alignment = 4096U
    };

    assert(dma_page_is_valid_for_device(&device, &page));
    device.address_bits = 0U;
    device.dma_mask = 0x1FFEU;
    assert(!dma_page_is_valid_for_device(&device, &page));
    device.dma_mask = 0x0FFFU;
    assert(!dma_page_is_valid_for_device(&device, &page));
    device.dma_mask = UINT64_MAX;
    device.address_bits = 64U;
    assert(dma_page_is_valid_for_device(&device, &page));
    assert(dma_page_is_valid(&page));
    assert(dma_device_constraints_valid(&device, 4096U));
    assert(dma_range_is_valid_for_device(&device, 0x1000U, 4096U));
    assert(!dma_range_is_valid_for_device(&device, 0x1001U, 4096U));
    device.address_bits = 32U;
    device.dma_mask = 0xFFFFFFFFULL;
    device.alignment = 8192U;
    assert(!dma_range_is_valid_for_device(&device, 0x1000U, 4096U));
    assert(dma_range_is_valid_for_device(&device, 0x2000U, 4096U));
    device.address_bits = 32U;
    device.dma_mask = 0xFFFFFFFFULL;
    device.alignment = 4096U;
    device.boundary = 0x10000U;
    assert(dma_range_is_valid_for_device(&device, 0xF000U, 4096U));
    assert(!dma_range_is_valid_for_device(&device, 0xF000U, 8192U));
    assert(!dma_range_is_valid_for_device(&device, 0xF800U, 4096U));
    device.boundary = 0x2000U;
    assert(dma_range_is_valid_for_device(&device, 0x2000U, 8192U));
    assert(!dma_range_is_valid_for_device(&device, 0x1000U, 8192U));
    device.address_bits = 64U;
    device.dma_mask = UINT64_MAX;
    device.boundary = 0U;
    assert(dma_range_is_valid_for_device(&device,
        UINT64_MAX - 4095U, 4096U));
    assert(!dma_range_is_valid_for_device(&device,
        UINT64_MAX - 4095U, 8192U));
    device.address_bits = 32U;
    device.dma_mask = 0xFFFFFFFFULL;
    device.boundary = 0U;
    device.address_bits = 65U;
    assert(!dma_device_constraints_valid(&device, 4096U));
    device.address_bits = 32U;
    device.dma_mask = 0xFFFFU;
    assert(!dma_device_constraints_valid(&device, 4096U));
    device.dma_mask = 0xFFFFFFFFULL;

    page.physical_address = 0x1001U;
    page.virtual_address = (void*)(uintptr_t)0x1001U;
    assert(!dma_page_is_valid_for_device(&device, &page));

    page.physical_address = 0xFFFFF000ULL;
    page.virtual_address = (void*)(uintptr_t)0xFFFFF000ULL;
    assert(dma_page_is_valid(&page));

    page.physical_address = 0x100000000ULL;
    page.virtual_address = (void*)(uintptr_t)0x100000000ULL;
    device.address_bits = 64U;
    device.dma_mask = UINT64_MAX;
    assert(dma_page_is_valid_for_device(&device, &page));
    assert(!dma_page_is_valid(&page));

    /* Release validates ownership shape, not the allocator's default mask. */
    freed_page = NULL;
    dma_free_page(&page);
    assert(freed_page == (void*)(uintptr_t)0x100000000ULL);
    assert(page.virtual_address == NULL);
    assert(page.physical_address == 0U);
    assert(page.size == 0U);
    return 0;
}
