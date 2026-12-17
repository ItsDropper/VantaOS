/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "dma.h"
#include "pmm.h"
#include "paging.h"

#include <string.h>

#define DMA_PAGE_SIZE 4096U
#define DMA_PHYSICAL_LIMIT PMM_MAX_PHYSICAL_ADDRESS

static int dma_is_power_of_two(size_t value)
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

static uint64_t dma_device_address_mask(const dma_device_t* device)
{
    if (!device || device->address_bits == 0U)
        return device ? device->dma_mask : DMA_DEFAULT_MASK;
    if (device->address_bits > 64U)
        return 0U;
    if (device->address_bits == 64U)
        return UINT64_MAX;
    return (1ULL << device->address_bits) - 1ULL;
}

static size_t dma_device_alignment(const dma_device_t* device)
{
    size_t alignment = device ? device->alignment : 0U;
    return alignment == 0U ? DMA_PAGE_SIZE : alignment;
}

static size_t dma_device_boundary(const dma_device_t* device)
{
    return device ? device->boundary : 0U;
}

int dma_device_constraints_valid(const dma_device_t* device, size_t size)
{
    size_t alignment = dma_device_alignment(device);
    size_t boundary = dma_device_boundary(device);
    uint64_t mask = dma_device_address_mask(device);

    if ((device && device->address_bits > 64U) ||
        (device && device->address_bits != 0U &&
         device->dma_mask != 0U && device->dma_mask != mask) ||
        (mask < DMA_PAGE_SIZE - 1U) ||
        size == 0U || alignment < DMA_PAGE_SIZE ||
        (alignment & (DMA_PAGE_SIZE - 1U)) != 0U ||
        !dma_is_power_of_two(alignment))
        return 0;
    if (boundary != 0U &&
        (boundary < DMA_PAGE_SIZE ||
         (boundary & (DMA_PAGE_SIZE - 1U)) != 0U ||
         !dma_is_power_of_two(boundary) || size > boundary))
        return 0;
    return 1;
}

int dma_range_is_valid_for_device(const dma_device_t* device,
                                  uint64_t physical_address, size_t size)
{
    uint64_t mask = dma_device_address_mask(device);
    size_t alignment = dma_device_alignment(device);
    size_t boundary = dma_device_boundary(device);

    if (!dma_device_constraints_valid(device, size) ||
        physical_address > mask ||
        (uint64_t)(size - 1U) > mask - physical_address ||
        (physical_address & ((uint64_t)alignment - 1U)) != 0U)
        return 0;
    if (boundary != 0U) {
        uint64_t last = physical_address + (uint64_t)size - 1U;
        if ((physical_address & ~((uint64_t)boundary - 1U)) !=
            (last & ~((uint64_t)boundary - 1U)))
            return 0;
    }
    return 1;
}

static uint64_t dma_limit_exclusive(const dma_device_t* device)
{
    uint64_t mask = dma_device_address_mask(device);

    /* The PMM direct map exposes RAM frames up to its CPU-safe ceiling. */
    if (mask >= DMA_PHYSICAL_LIMIT - 1U)
        return DMA_PHYSICAL_LIMIT;
    if (mask < DMA_PAGE_SIZE - 1U)
        return 0U;
    return mask + 1U;
}

static int dma_page_is_well_formed(const dma_page_t* page)
{
    return page && page->virtual_address &&
           page->size == DMA_PAGE_SIZE &&
           (page->physical_address & (DMA_PAGE_SIZE - 1U)) == 0U &&
           ((uintptr_t)page->virtual_address & (DMA_PAGE_SIZE - 1U)) == 0U &&
           paging_virtual_to_physical((uintptr_t)page->virtual_address,
                                      DMA_PAGE_SIZE) == page->physical_address;
}

int dma_page_is_valid_for_device(const dma_device_t* device,
                                 const dma_page_t* page)
{
    if (!dma_page_is_well_formed(page))
        return 0;
    return dma_range_is_valid_for_device(device, page->physical_address,
                                         DMA_PAGE_SIZE);
}

int dma_page_is_valid(const dma_page_t* page)
{
    return dma_page_is_valid_for_device(NULL, page);
}

int dma_alloc_page_for_device(const dma_device_t* device, dma_page_t* page)
{
    void* memory;
    uint64_t limit;
    uint64_t physical;

    if (!page)
        return 0;
    page->virtual_address = NULL;
    page->physical_address = 0U;
    page->size = 0U;
    if (!pmm_is_initialized() ||
        !dma_device_constraints_valid(device, DMA_PAGE_SIZE))
        return 0;

    limit = dma_limit_exclusive(device);
    if (limit == 0U)
        return 0;
    if (!pmm_alloc_contiguous_blocks_constrained(
            1U, limit, dma_device_alignment(device),
            dma_device_boundary(device), &memory) || !memory)
        return 0;

    physical = paging_virtual_to_physical((uintptr_t)memory, DMA_PAGE_SIZE);
    if (physical == UINT64_MAX)
    {
        pmm_free_block(memory);
        return 0;
    }
    page->virtual_address = memory;
    page->physical_address = physical;
    page->size = DMA_PAGE_SIZE;
    if (!dma_page_is_valid_for_device(device, page))
    {
        pmm_free_block(memory);
        page->virtual_address = NULL;
        page->physical_address = 0U;
        page->size = 0U;
        return 0;
    }

    memset(memory, 0, DMA_PAGE_SIZE);
    return 1;
}

int dma_alloc_page(dma_page_t* page)
{
    return dma_alloc_page_for_device(NULL, page);
}

int dma_alloc_contiguous_for_device(const dma_device_t* device,
                                    dma_page_t* pages, size_t count)
{
    void* base_address = NULL;
    uint64_t base_physical;
    uint64_t limit;
    uint32_t page_count;

    if (!pages || count == 0U ||
        count > DMA_MAX_CONTIGUOUS_PAGES || count > UINT32_MAX)
        return 0;
    for (size_t i = 0U; i < count; ++i)
    {
        pages[i].virtual_address = NULL;
        pages[i].physical_address = 0U;
        pages[i].size = 0U;
    }

    if (!pmm_is_initialized() ||
        count > SIZE_MAX / DMA_PAGE_SIZE ||
        !dma_device_constraints_valid(device, count * DMA_PAGE_SIZE))
        return 0;
    limit = dma_limit_exclusive(device);
    if (limit == 0U)
        return 0;
    page_count = (uint32_t)count;
    if (!pmm_alloc_contiguous_blocks_constrained(
            page_count, limit, dma_device_alignment(device),
            dma_device_boundary(device), &base_address) || !base_address)
        return 0;

    base_physical = paging_virtual_to_physical(
        (uintptr_t)base_address, (uint64_t)count * DMA_PAGE_SIZE);
    if (base_physical == UINT64_MAX ||
        !dma_range_is_valid_for_device(device, base_physical,
                                       count * DMA_PAGE_SIZE))
    {
        for (size_t i = 0U; i < count; ++i)
            pmm_free_block((void*)((uintptr_t)base_address +
                                   i * DMA_PAGE_SIZE));
        return 0;
    }
    for (size_t i = 0U; i < count; ++i)
    {
        uint64_t physical = base_physical + (uint64_t)i * DMA_PAGE_SIZE;
        pages[i].virtual_address = (void*)((uintptr_t)base_address +
                                           i * DMA_PAGE_SIZE);
        pages[i].physical_address = physical;
        pages[i].size = DMA_PAGE_SIZE;
        if (!dma_page_is_valid_for_device(device, &pages[i]))
        {
            for (size_t j = 0U; j < count; ++j)
            {
                pmm_free_block(pages[j].virtual_address);
                pages[j].virtual_address = NULL;
                pages[j].physical_address = 0U;
                pages[j].size = 0U;
            }
            return 0;
        }
    }

    for (size_t i = 0U; i < count; ++i)
        memset(pages[i].virtual_address, 0, DMA_PAGE_SIZE);
    return 1;
}

int dma_alloc_contiguous(dma_page_t* pages, size_t count)
{
    return dma_alloc_contiguous_for_device(NULL, pages, count);
}

void dma_free_contiguous(dma_page_t* pages, size_t count)
{
    if (!pages || count > DMA_MAX_CONTIGUOUS_PAGES)
        return;
    for (size_t i = 0U; i < count; ++i)
        dma_free_page(&pages[i]);
}

void dma_free_page(dma_page_t* page)
{
    /* Freeing must not depend on the device mask used at allocation time. */
    if (!dma_page_is_well_formed(page))
        return;
    pmm_free_block(page->virtual_address);
    page->virtual_address = NULL;
    page->physical_address = 0U;
    page->size = 0U;
}
