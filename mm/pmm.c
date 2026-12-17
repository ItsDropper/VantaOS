/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "pmm.h"
#include "ktrace.h"
#include "spinlock.h"
#include "paging.h"

#include <stdint.h>
#include <stddef.h>

/*
 * 64 GiB / 4 KiB = 16,777,216 physical frames. Each bitmap uses 2 MiB.
 * The bitmaps live in BSS and are covered by the reserved kernel image range.
 */
static uint32_t pmm_bitmap[PMM_BITMAP_WORDS]
    __attribute__((aligned(4096)));

static uint32_t pmm_reserved_bitmap[PMM_BITMAP_WORDS]
    __attribute__((aligned(4096)));

static uint32_t total_blocks;
static uint32_t free_blocks;
/* Next-fit hint avoids rescanning allocated low memory on every allocation. */
static uint32_t allocation_hint;
static int initialized;
static spinlock_t pmm_lock = SPINLOCK_INITIALIZER;

static inline void bitmap_set(uint32_t* bitmap, uint32_t bit)
{
    bitmap[bit / 32U] |= (1U << (bit % 32U));
}

static inline void bitmap_clear(uint32_t* bitmap, uint32_t bit)
{
    bitmap[bit / 32U] &= ~(1U << (bit % 32U));
}

static inline int bitmap_test(const uint32_t* bitmap, uint32_t bit)
{
    return (bitmap[bit / 32U] & (1U << (bit % 32U))) != 0;
}

static int memory_region_end(
    const vanta_memory_region_t* region,
    uint64_t* end_address
)
{
    if (!region || !end_address ||
        region->length > UINT64_MAX - region->base)
        return 0;

    *end_address = region->base + region->length;
    return 1;
}

static void pmm_reserve_range(uint64_t start, uint64_t end_address)
{
    if (!initialized ||
        start >= PMM_MAX_PHYSICAL_ADDRESS ||
        end_address <= start)
        return;

    if (end_address > PMM_MAX_PHYSICAL_ADDRESS)
        end_address = PMM_MAX_PHYSICAL_ADDRESS;

    uint32_t first = (uint32_t)(start / PAGE_SIZE);
    uint32_t last =
        (uint32_t)((end_address + PAGE_SIZE - 1U) / PAGE_SIZE);

    if (last > total_blocks)
        last = total_blocks;

    for (uint32_t block = first; block < last; block++)
    {
        if (!bitmap_test(pmm_bitmap, block))
        {
            bitmap_set(pmm_bitmap, block);
            if (free_blocks > 0)
                free_blocks--;
        }

        bitmap_set(pmm_reserved_bitmap, block);
    }
}

static void pmm_release_frame_range(uint32_t first, uint32_t last)
{
    if (first > total_blocks)
        first = total_blocks;
    if (last > total_blocks)
        last = total_blocks;
    for (uint32_t block = first; block < last; block++)
    {
        if (bitmap_test(pmm_bitmap, block))
        {
            bitmap_clear(pmm_bitmap, block);
            bitmap_clear(pmm_reserved_bitmap, block);
            free_blocks++;
        }
    }
}

static void pmm_make_usable_range(uint64_t start, uint64_t end_address)
{
    if (!initialized || start >= PMM_MAX_PHYSICAL_ADDRESS ||
        end_address <= start)
        return;
    if (end_address > PMM_MAX_PHYSICAL_ADDRESS)
        end_address = PMM_MAX_PHYSICAL_ADDRESS;

    /* Low RAM keeps 4 KiB identity mappings; high RAM requires a full 2 MiB
       direct-map chunk so every allocated frame has a valid kernel pointer. */
    uint64_t low_end = end_address < PMM_IDENTITY_MAP_LIMIT ?
                       end_address : PMM_IDENTITY_MAP_LIMIT;
    if (start < low_end)
    {
        uint32_t first = (uint32_t)((start + PAGE_SIZE - 1U) / PAGE_SIZE);
        uint32_t last = (uint32_t)(low_end / PAGE_SIZE);
        pmm_release_frame_range(first, last);
    }

    uint64_t high_start = start > PMM_IDENTITY_MAP_LIMIT ?
                          start : PMM_IDENTITY_MAP_LIMIT;
    if (high_start > UINT64_MAX - 0x1FFFFFULL)
        return;
    high_start = (high_start + 0x1FFFFFULL) & ~0x1FFFFFULL;
    uint64_t high_end = end_address & ~0x1FFFFFULL;
    for (uint64_t chunk = high_start; chunk < high_end;
         chunk += 0x200000ULL)
    {
        if (!paging_direct_map_covers_range(chunk, 0x200000ULL))
            continue;
        uint32_t first = (uint32_t)(chunk / PAGE_SIZE);
        pmm_release_frame_range(first, first + 512U);
    }
}

static int is_releasable_type(uint32_t type)
{
    return type == VANTA_MEMORY_USABLE ||
           type == VANTA_MEMORY_BOOTLOADER_RECLAIMABLE;
}

void pmm_initialize(const vanta_boot_info_t* boot_info)
{
    spinlock_init(&pmm_lock);
    initialized = 0;
    total_blocks = 0;
    free_blocks = 0;
    allocation_hint = 0U;

    for (uint32_t i = 0; i < PMM_BITMAP_WORDS; i++)
    {
        pmm_bitmap[i] = 0xFFFFFFFFU;
        pmm_reserved_bitmap[i] = 0xFFFFFFFFU;
    }

    if (!boot_info ||
        boot_info->magic != VANTA_BOOT_INFO_MAGIC ||
        boot_info->version != VANTA_BOOT_INFO_VERSION ||
        boot_info->struct_size < sizeof(*boot_info) ||
        boot_info->memory_region_count >
            VANTA_BOOT_INFO_MAX_MEMORY_REGIONS ||
        boot_info->kernel_image_end <= boot_info->kernel_image_start)
        return;

    const int use_memory_map =
        (boot_info->flags & VANTA_BOOT_FLAG_MEMORY_MAP_VALID) != 0 &&
        boot_info->memory_region_count > 0U;

    uint64_t highest_addr = 0;
    uint64_t physical_limit = paging_physical_address_limit();
    if (physical_limit == 0U || physical_limit > PMM_MAX_PHYSICAL_ADDRESS)
        physical_limit = PMM_MAX_PHYSICAL_ADDRESS;

    if (use_memory_map)
    {
        for (uint32_t i = 0; i < boot_info->memory_region_count; i++)
        {
            const vanta_memory_region_t* region =
                &boot_info->memory_regions[i];
            uint64_t region_end;

            if (!memory_region_end(region, &region_end))
                return;

            if (is_releasable_type(region->type) &&
                region_end > region->base &&
                region->base < physical_limit)
            {
                uint64_t top = region_end;
                if (top > physical_limit)
                    top = physical_limit;
                if (top > highest_addr)
                    highest_addr = top;
            }
        }
    }
    else if (boot_info->source == VANTA_BOOT_SOURCE_MULTIBOOT1 &&
             (boot_info->flags & VANTA_BOOT_FLAG_LEGACY_INFO_PRESENT))
    {
        /* Compatibility fallback for old Multiboot handoffs without a map. */
        highest_addr = 0x100000ULL +
            ((uint64_t)boot_info->legacy_mem_upper_kib * 1024ULL);
        /* Without a normalized map there is no proof of high RAM mappings. */
        if (highest_addr > PMM_IDENTITY_MAP_LIMIT)
            highest_addr = PMM_IDENTITY_MAP_LIMIT;
        if (highest_addr > physical_limit)
            highest_addr = physical_limit;
    }
    else
    {
        return;
    }

    if (highest_addr > physical_limit)
        highest_addr = physical_limit;

    total_blocks =
        (uint32_t)((highest_addr + PAGE_SIZE - 1U) / PAGE_SIZE);
    if (total_blocks > PMM_MAX_BLOCKS)
        total_blocks = PMM_MAX_BLOCKS;
    if (total_blocks == 0)
        return;

    initialized = 1;

    if (use_memory_map)
    {
        /*
         * Release only usable/reclaimable ranges first. Then overlay every
         * non-usable range so reserved entries win if a map overlaps.
         */
        for (uint32_t i = 0; i < boot_info->memory_region_count; i++)
        {
            const vanta_memory_region_t* region =
                &boot_info->memory_regions[i];
            uint64_t region_end;

            if (!memory_region_end(region, &region_end))
            {
                initialized = 0;
                total_blocks = 0;
                free_blocks = 0;
                return;
            }

            if (is_releasable_type(region->type))
                pmm_make_usable_range(region->base, region_end);
        }

        for (uint32_t i = 0; i < boot_info->memory_region_count; i++)
        {
            const vanta_memory_region_t* region =
                &boot_info->memory_regions[i];
            uint64_t region_end;

            if (!memory_region_end(region, &region_end))
            {
                initialized = 0;
                total_blocks = 0;
                free_blocks = 0;
                return;
            }

            if (!is_releasable_type(region->type))
                pmm_reserve_range(region->base, region_end);
        }
    }
    else
    {
        pmm_make_usable_range(0x100000ULL, highest_addr);
    }

    /* Firmware/legacy low memory is never handed to the page allocator. */
    pmm_reserve_range(0, 0x100000ULL);
    pmm_reserve_range(
        boot_info->kernel_image_start,
        boot_info->kernel_image_end
    );

    if (boot_info->flags & VANTA_BOOT_FLAG_LEGACY_INFO_PRESENT)
    {
        if (boot_info->legacy_info_length <=
            UINT64_MAX - boot_info->legacy_info_address)
        {
            pmm_reserve_range(
                boot_info->legacy_info_address,
                boot_info->legacy_info_address +
                    boot_info->legacy_info_length
            );
        }

        if (boot_info->legacy_mmap_length <=
            UINT64_MAX - boot_info->legacy_mmap_address)
        {
            pmm_reserve_range(
                boot_info->legacy_mmap_address,
                boot_info->legacy_mmap_address +
                    boot_info->legacy_mmap_length
            );
        }
    }

    if ((boot_info->flags & VANTA_BOOT_FLAG_FRAMEBUFFER_VALID) &&
        boot_info->framebuffer.height != 0 &&
        boot_info->framebuffer.pitch != 0)
    {
        uint64_t framebuffer_size =
            (uint64_t)boot_info->framebuffer.pitch *
            boot_info->framebuffer.height;

        if (framebuffer_size <=
            UINT64_MAX - boot_info->framebuffer.address)
        {
            pmm_reserve_range(
                boot_info->framebuffer.address,
                boot_info->framebuffer.address + framebuffer_size
            );
        }
    }

    /* Frames above the reported physical limit remain unavailable. */
    for (uint32_t block = total_blocks;
         block < PMM_MAX_BLOCKS;
         block++)
    {
        bitmap_set(pmm_bitmap, block);
        bitmap_set(pmm_reserved_bitmap, block);
    }

    ktrace_emit(KTRACE_EVENT_PMM_READY, KTRACE_CPU_UNKNOWN,
                total_blocks, free_blocks);
}

/*
 * Find the first free frame in [start, end). The bitmap is scanned a word at
 * a time and the first available bit is selected with a bit-scan instruction.
 * Caller holds pmm_lock.
 */
static int pmm_find_free_block_locked(uint32_t start, uint32_t end,
                                      uint32_t* block_out)
{
    if (!block_out || start >= end || end > total_blocks)
        return 0;

    uint32_t first_word = start / 32U;
    uint32_t last_word = (end - 1U) / 32U;
    for (uint32_t word = first_word; word <= last_word; ++word)
    {
        uint32_t low_bit = word == first_word ? start % 32U : 0U;
        uint32_t high_bit = word == last_word ?
            ((end - 1U) % 32U) + 1U : 32U;
        uint32_t mask = UINT32_MAX << low_bit;
        if (high_bit < 32U)
            mask &= (1U << high_bit) - 1U;

        uint32_t available = ~(pmm_bitmap[word] |
                               pmm_reserved_bitmap[word]) & mask;
        if (available != 0U)
        {
            *block_out = word * 32U +
                         (uint32_t)__builtin_ctz(available);
            return 1;
        }
    }
    return 0;
}

void* pmm_alloc_block_in_range(uint64_t min_address,
                               uint64_t max_address_exclusive)
{
    void *result = NULL;
    uint32_t first_block;
    uint32_t limit_blocks;
    uint32_t search_start;
    uint32_t block = 0U;
    uint64_t physical_limit = paging_physical_address_limit();

    if (physical_limit == 0U || physical_limit > PMM_MAX_PHYSICAL_ADDRESS)
        physical_limit = PMM_MAX_PHYSICAL_ADDRESS;
    if (max_address_exclusive > physical_limit)
        max_address_exclusive = physical_limit;
    if (min_address > UINT64_MAX - (PAGE_SIZE - 1U))
        return NULL;
    first_block = (uint32_t)((min_address + PAGE_SIZE - 1U) / PAGE_SIZE);
    limit_blocks = (uint32_t)(max_address_exclusive / PAGE_SIZE);
    if (limit_blocks == 0U || first_block >= limit_blocks)
        return NULL;

    spinlock_lock(&pmm_lock);
    if (!initialized || total_blocks == 0U)
    {
        spinlock_unlock(&pmm_lock);
        return NULL;
    }
    if (limit_blocks > total_blocks)
        limit_blocks = total_blocks;
    if (first_block >= limit_blocks)
    {
        spinlock_unlock(&pmm_lock);
        return NULL;
    }

    search_start = allocation_hint >= first_block &&
                   allocation_hint < limit_blocks ?
                   allocation_hint : first_block;
    for (;;)
    {
        int found = pmm_find_free_block_locked(search_start, limit_blocks, &block);
        if (!found && search_start > first_block)
            found = pmm_find_free_block_locked(first_block, search_start, &block);
        if (!found)
            break;

        uint64_t physical = (uint64_t)block * PAGE_SIZE;
        uintptr_t virtual_address = paging_physical_to_virtual(physical, PAGE_SIZE);
        if (virtual_address != 0U)
        {
            bitmap_set(pmm_bitmap, block);
            if (free_blocks > 0U)
                free_blocks--;
            allocation_hint = block + 1U;
            if (allocation_hint >= total_blocks)
                allocation_hint = 0U;
            result = (void*)virtual_address;
            break;
        }

        /* A frame without a valid kernel mapping must never be allocated. */
        bitmap_set(pmm_bitmap, block);
        bitmap_set(pmm_reserved_bitmap, block);
        if (free_blocks > 0U)
            free_blocks--;
        search_start = block + 1U;
        if (search_start >= limit_blocks)
            search_start = first_block;
    }

    uint32_t free_snapshot = free_blocks;
    spinlock_unlock(&pmm_lock);
    if (!result)
        ktrace_emit(KTRACE_EVENT_PMM_ALLOC_FAILURE, KTRACE_CPU_UNKNOWN,
                    limit_blocks, free_snapshot);
    return result;
}

void* pmm_alloc_block_below(uint64_t max_address_exclusive)
{
    return pmm_alloc_block_in_range(0U, max_address_exclusive);
}

void* pmm_alloc_block_any(void)
{
    return pmm_alloc_block_below(PMM_MAX_PHYSICAL_ADDRESS);
}

void* pmm_alloc_block(void)
{
    /* Preserve the legacy identity-pointer contract for unmigrated callers. */
    return pmm_alloc_block_below(PMM_IDENTITY_MAP_LIMIT);
}

int pmm_alloc_contiguous_blocks_constrained(
    uint32_t count, uint64_t max_address_exclusive,
    uint64_t alignment, uint64_t boundary, void **base_address)
{
    uint32_t run_length = 0U;
    uint32_t limit_blocks;
    uint64_t allocation_bytes;

    if (!base_address)
        return 0;
    *base_address = NULL;
    if (count == 0U || alignment < PAGE_SIZE ||
        (alignment & (PAGE_SIZE - 1U)) != 0U ||
        (alignment & (alignment - 1U)) != 0U ||
        (uint64_t)count > UINT64_MAX / PAGE_SIZE)
        return 0;

    allocation_bytes = (uint64_t)count * PAGE_SIZE;
    if (boundary != 0U &&
        (boundary < PAGE_SIZE ||
         (boundary & (PAGE_SIZE - 1U)) != 0U ||
         (boundary & (boundary - 1U)) != 0U ||
         allocation_bytes > boundary))
        return 0;

    uint64_t physical_limit = paging_physical_address_limit();
    if (physical_limit == 0U || physical_limit > PMM_MAX_PHYSICAL_ADDRESS)
        physical_limit = PMM_MAX_PHYSICAL_ADDRESS;
    if (max_address_exclusive > physical_limit)
        max_address_exclusive = physical_limit;
    limit_blocks = (uint32_t)(max_address_exclusive / PAGE_SIZE);
    if (limit_blocks < count)
        return 0;

    spinlock_lock(&pmm_lock);
    if (!initialized || count > total_blocks || count > free_blocks)
    {
        spinlock_unlock(&pmm_lock);
        return 0;
    }
    if (limit_blocks > total_blocks)
        limit_blocks = total_blocks;
    if (count > limit_blocks)
    {
        spinlock_unlock(&pmm_lock);
        return 0;
    }

    /*
     * Scan the complete eligible range. Evaluate every sliding run so an
     * alignment or boundary miss does not hide a later valid candidate.
     */
    for (uint32_t block = 0U; block < limit_blocks; ++block)
    {
        if (bitmap_test(pmm_bitmap, block) ||
            bitmap_test(pmm_reserved_bitmap, block))
        {
            run_length = 0U;
            continue;
        }

        if (run_length < count)
            ++run_length;
        if (run_length < count)
            continue;

        uint32_t run_start = block + 1U - count;
        uint64_t physical = (uint64_t)run_start * PAGE_SIZE;
        uint64_t last = physical + allocation_bytes - 1U;
        if ((physical & (alignment - 1U)) != 0U ||
            (boundary != 0U &&
             (physical & ~(boundary - 1U)) != (last & ~(boundary - 1U))))
            continue;

        uintptr_t virtual_address = paging_physical_to_virtual(
            physical, allocation_bytes);
        if (virtual_address == 0U)
            continue;

        for (uint32_t i = 0U; i < count; ++i)
            bitmap_set(pmm_bitmap, run_start + i);
        free_blocks -= count;
        *base_address = (void*)virtual_address;
        spinlock_unlock(&pmm_lock);
        return 1;
    }

    spinlock_unlock(&pmm_lock);
    return 0;
}

int pmm_alloc_contiguous_blocks_below(uint32_t count,
                                      uint64_t max_address_exclusive,
                                      void **base_address)
{
    return pmm_alloc_contiguous_blocks_constrained(
        count, max_address_exclusive, PAGE_SIZE, 0U, base_address);
}
int pmm_alloc_contiguous_blocks(uint32_t count, void **base_address)
{
    return pmm_alloc_contiguous_blocks_below(
        count, PMM_MAX_PHYSICAL_ADDRESS, base_address);
}

void pmm_free_block(void* ptr)
{
    if (!ptr)
        return;

    uint64_t physical = paging_virtual_to_physical((uintptr_t)ptr, PAGE_SIZE);
    if (physical == UINT64_MAX ||
        (physical & (PAGE_SIZE - 1U)) != 0U ||
        physical >= PMM_MAX_PHYSICAL_ADDRESS)
        return;

    spinlock_lock(&pmm_lock);
    if (!initialized)
    {
        spinlock_unlock(&pmm_lock);
        return;
    }

    uint32_t block = (uint32_t)(physical / PAGE_SIZE);

    if (block >= total_blocks ||
        bitmap_test(pmm_reserved_bitmap, block) ||
        !bitmap_test(pmm_bitmap, block))
    {
        spinlock_unlock(&pmm_lock);
        return;
    }

    bitmap_clear(pmm_bitmap, block);
    ++free_blocks;
    spinlock_unlock(&pmm_lock);
}

uint32_t pmm_get_total_blocks(void)
{
    uint32_t result;
    spinlock_lock(&pmm_lock);
    result = total_blocks;
    spinlock_unlock(&pmm_lock);
    return result;
}

uint32_t pmm_get_used_blocks(void)
{
    uint32_t result;
    spinlock_lock(&pmm_lock);
    result = total_blocks - free_blocks;
    spinlock_unlock(&pmm_lock);
    return result;
}

uint32_t pmm_get_free_blocks(void)
{
    uint32_t result;
    spinlock_lock(&pmm_lock);
    result = free_blocks;
    spinlock_unlock(&pmm_lock);
    return result;
}

int pmm_is_initialized(void)
{
    return initialized != 0;
}
