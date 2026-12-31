/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 *
 * Host regression for the real read-only ELF page cache. The test substitutes
 * host allocators for PMM/heap but keeps the production cache and ticket lock.
 */

#define VANTAOS_SELF_TEST 1
#define _XOPEN_SOURCE 700
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VM_PAGE_CACHE_PHYSICAL_LIMIT UINTPTR_MAX
#include "../mm/vm_page_cache.c"

static atomic_int fail_frame_allocation;
static atomic_int fail_heap_allocation;
static atomic_uint allocated_frames;
static atomic_uint freed_frames;

void* pmm_alloc_block_below(uint64_t limit)
{
    (void)limit;
    if (atomic_load(&fail_frame_allocation))
        return NULL;
    void* frame = aligned_alloc(PAGE_SIZE, PAGE_SIZE);
    if (frame)
    {
        memset(frame, 0xA5, PAGE_SIZE);
        atomic_fetch_add(&allocated_frames, 1U);
    }
    return frame;
}

void pmm_free_block(void* frame)
{
    if (!frame)
        return;
    atomic_fetch_add(&freed_frames, 1U);
    free(frame);
}

void* kmalloc(size_t size)
{
    if (atomic_load(&fail_heap_allocation))
        return NULL;
    return malloc(size);
}

void kfree(void* ptr) { free(ptr); }

int vm_region_copy_file_page(const vm_region_t* region, uintptr_t page,
                             void* destination)
{
    if (!region || !destination || !region->file_data ||
        region->backing != VM_BACKING_FILE || page < region->start ||
        page >= region->end || (page & (PAGE_SIZE - 1U)) != 0U ||
        region->file_prefix >= PAGE_SIZE)
        return 0;
    uint64_t page_offset = (uint64_t)(page - region->start);
    uint64_t end = (uint64_t)region->file_prefix + region->file_bytes;
    if (end > (uint64_t)(region->end - region->start) ||
        page_offset >= end ||
        region->file_offset > UINT64_MAX - (page_offset > region->file_prefix ?
                                             page_offset - region->file_prefix : 0U))
        return 0;
    uint64_t copy_start = page_offset > region->file_prefix ?
                          page_offset : region->file_prefix;
    uint64_t copy_end = end < page_offset + PAGE_SIZE ?
                        end : page_offset + PAGE_SIZE;
    size_t dst = (size_t)(copy_start - page_offset);
    size_t src = (size_t)(region->file_offset + copy_start -
                          region->file_prefix);
    size_t bytes = (size_t)(copy_end - copy_start);
    memcpy((uint8_t*)destination + dst, region->file_data + src, bytes);
    return 1;
}

static vm_region_t make_region(const uint8_t* bytes, size_t length)
{
    vm_region_t region = {0};
    region.start = (uintptr_t)0x8000000000ULL;
    region.end = region.start + PAGE_SIZE;
    region.type = VM_REGION_ELF;
    region.prot = VM_PROT_READ;
    region.backing = VM_BACKING_FILE;
    region.file_data = bytes;
    region.file_bytes = length;
    return region;
}

static void test_dedup_release_and_reclaim(void)
{
    uint8_t first[PAGE_SIZE], duplicate[PAGE_SIZE];
    for (size_t i = 0; i < PAGE_SIZE; i++)
        first[i] = duplicate[i] = (uint8_t)(i * 37U + 11U);
    vm_region_t a = make_region(first, sizeof(first));
    vm_region_t b = make_region(duplicate, sizeof(duplicate));
    uintptr_t frame_a = 0U, frame_b = 0U;
    assert(vm_page_cache_acquire_file_page(&a, a.start, &frame_a) ==
           VM_PAGE_CACHE_SHARED);
    assert(vm_page_cache_acquire_file_page(&b, b.start, &frame_b) ==
           VM_PAGE_CACHE_SHARED);
    assert(frame_a == frame_b);
    assert(vm_page_cache_file_page_reference_count(&a, a.start) == 2U);

    vm_page_cache_stats_t stats;
    vm_page_cache_get_stats(&stats);
    assert(stats.entries == 1U);
    assert(stats.active_mappings == 2U);
    assert(stats.misses == 1U);
    assert(stats.hits == 1U);

    assert(vm_page_cache_release(frame_a) == 1);
    assert(vm_page_cache_file_page_reference_count(&a, a.start) == 1U);
    assert(vm_page_cache_release(frame_b) == 1);
    assert(vm_page_cache_file_page_reference_count(&a, a.start) == 0U);
    assert(vm_page_cache_release(frame_a) == 0);
    vm_page_cache_get_stats(&stats);
    assert(stats.active_mappings == 0U);
    assert(vm_page_cache_reclaim(VM_PAGE_CACHE_MAX_ENTRIES) == 1U);
    vm_page_cache_get_stats(&stats);
    assert(stats.entries == 0U && stats.active_mappings == 0U);
    assert(vm_page_cache_file_page_reference_count(&a, a.start) == 0U);
    assert(stats.evictions == 1U);
}

static void test_zero_padding_and_failures(void)
{
    uint8_t image[128];
    for (size_t i = 0; i < sizeof(image); i++)
        image[i] = (uint8_t)(i + 1U);
    vm_region_t region = make_region(image, sizeof(image));
    region.file_prefix = 64U;
    region.file_bytes = sizeof(image);

    uintptr_t frame = 0U;
    assert(vm_page_cache_acquire_file_page(&region, region.start, &frame) ==
           VM_PAGE_CACHE_SHARED);
    const uint8_t* page = (const uint8_t*)frame;
    for (size_t i = 0; i < 64U; i++)
        assert(page[i] == 0U);
    for (size_t i = 0; i < sizeof(image); i++)
        assert(page[64U + i] == image[i]);
    for (size_t i = 64U + sizeof(image); i < PAGE_SIZE; i++)
        assert(page[i] == 0U);
    assert(vm_page_cache_release(frame) == 1);
    assert(vm_page_cache_reclaim(VM_PAGE_CACHE_MAX_ENTRIES) == 1U);

    atomic_store(&fail_frame_allocation, 1);
    uintptr_t untouched = (uintptr_t)0x1234U;
    assert(vm_page_cache_acquire_file_page(&region, region.start, &untouched) ==
           VM_PAGE_CACHE_FAILED);
    assert(untouched == (uintptr_t)0x1234U);
    atomic_store(&fail_frame_allocation, 0);

    atomic_store(&fail_heap_allocation, 1);
    assert(vm_page_cache_acquire_file_page(&region, region.start, &frame) ==
           VM_PAGE_CACHE_PRIVATE);
    assert(frame != 0U);
    pmm_free_block((void*)frame);
    atomic_store(&fail_heap_allocation, 0);
}

#define THREADS 8
typedef struct
{
    pthread_barrier_t* barrier;
    const vm_region_t* region;
    uintptr_t frame;
    vm_page_cache_result_t result;
} acquire_args_t;

static void* concurrent_acquire(void* opaque)
{
    acquire_args_t* args = (acquire_args_t*)opaque;
    int barrier_result = pthread_barrier_wait(args->barrier);
    assert(barrier_result == 0 || barrier_result == PTHREAD_BARRIER_SERIAL_THREAD);
    args->result = vm_page_cache_acquire_file_page(args->region,
                                                    args->region->start,
                                                    &args->frame);
    return NULL;
}

static void test_distinct_contents_and_invalid_regions(void)
{
    uint8_t first[PAGE_SIZE], second[PAGE_SIZE];
    memset(first, 0x11, sizeof(first));
    memset(second, 0x22, sizeof(second));
    vm_region_t a = make_region(first, sizeof(first));
    vm_region_t b = make_region(second, sizeof(second));
    uintptr_t frame_a = 0U, frame_b = 0U;
    assert(vm_page_cache_acquire_file_page(&a, a.start, &frame_a) ==
           VM_PAGE_CACHE_SHARED);
    assert(vm_page_cache_acquire_file_page(&b, b.start, &frame_b) ==
           VM_PAGE_CACHE_SHARED);
    assert(frame_a != 0U && frame_b != 0U && frame_a != frame_b);
    assert(((const uint8_t*)frame_a)[0] == 0x11U);
    assert(((const uint8_t*)frame_b)[0] == 0x22U);

    uintptr_t untouched = (uintptr_t)0x4321U;
    b.prot |= VM_PROT_WRITE;
    assert(vm_page_cache_acquire_file_page(&b, b.start, &untouched) ==
           VM_PAGE_CACHE_INVALID);
    assert(untouched == (uintptr_t)0x4321U);

    assert(vm_page_cache_release(frame_a) == 1);
    assert(vm_page_cache_release(frame_b) == 1);
    assert(vm_page_cache_reclaim(VM_PAGE_CACHE_MAX_ENTRIES) == 2U);
}

static void test_concurrent_first_faults(void)
{
    uint8_t image[PAGE_SIZE];
    memset(image, 0x6D, sizeof(image));
    vm_region_t region = make_region(image, sizeof(image));
    pthread_barrier_t barrier;
    assert(pthread_barrier_init(&barrier, NULL, THREADS) == 0);
    pthread_t threads[THREADS];
    acquire_args_t args[THREADS] = {0};

    for (unsigned i = 0; i < THREADS; i++)
    {
        args[i].barrier = &barrier;
        args[i].region = &region;
        assert(pthread_create(&threads[i], NULL, concurrent_acquire,
                              &args[i]) == 0);
    }
    for (unsigned i = 0; i < THREADS; i++)
        assert(pthread_join(threads[i], NULL) == 0);
    assert(pthread_barrier_destroy(&barrier) == 0);

    uintptr_t shared_frame = args[0].frame;
    assert(shared_frame != 0U);
    for (unsigned i = 0; i < THREADS; i++)
    {
        assert(args[i].result == VM_PAGE_CACHE_SHARED);
        assert(args[i].frame == shared_frame);
    }

    vm_page_cache_stats_t stats;
    vm_page_cache_get_stats(&stats);
    assert(stats.entries == 1U);
    assert(stats.active_mappings == THREADS);
    assert(vm_page_cache_file_page_reference_count(&region, region.start) ==
           THREADS);
    for (unsigned i = 0; i < THREADS; i++)
        assert(vm_page_cache_release(shared_frame) == 1);
    assert(vm_page_cache_file_page_reference_count(&region, region.start) ==
           0U);
    assert(vm_page_cache_release(shared_frame) == 0);
    vm_page_cache_get_stats(&stats);
    assert(stats.active_mappings == 0U);
    assert(vm_page_cache_reclaim(VM_PAGE_CACHE_MAX_ENTRIES) == 1U);
    vm_page_cache_get_stats(&stats);
    assert(stats.entries == 0U && stats.active_mappings == 0U);
}

int main(void)
{
    test_dedup_release_and_reclaim();
    test_zero_padding_and_failures();
    test_distinct_contents_and_invalid_regions();
    test_concurrent_first_faults();
    vm_page_cache_stats_t stats;
    vm_page_cache_get_stats(&stats);
    assert(stats.entries == 0U && stats.active_mappings == 0U);
    assert(atomic_load(&allocated_frames) == atomic_load(&freed_frames));
    puts("VM page-cache lifetime tests passed");
    return 0;
}
