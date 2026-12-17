/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef PMM_H
#define PMM_H

#include "vanta_boot_info.h"
#include <stddef.h>
#include <stdint.h>

#define PAGE_SIZE 4096U
#define PMM_MAX_PHYSICAL_ADDRESS 0x1000000000ULL
#define PMM_IDENTITY_MAP_LIMIT 0x40000000ULL
#define PMM_MAX_BLOCKS 16777216U
#define PMM_BITMAP_WORDS (PMM_MAX_BLOCKS / 32U)

void pmm_initialize(const vanta_boot_info_t* boot_info);
/* Legacy allocation returns an identity-mapped frame below 1 GiB. */
void* pmm_alloc_block(void);
/* General allocation may return a direct-map virtual pointer for high RAM. */
void* pmm_alloc_block_any(void);
/* Allocate a frame in [min_address, max_address_exclusive). */
void* pmm_alloc_block_in_range(uint64_t min_address,
                               uint64_t max_address_exclusive);
/* Allocate one frame below an exclusive physical limit. The returned pointer
 * is identity-mapped below 1 GiB and direct-mapped for higher RAM. */
void* pmm_alloc_block_below(uint64_t max_address_exclusive);
/* Atomically reserve a contiguous run; base_address is a kernel virtual pointer. */
int pmm_alloc_contiguous_blocks(uint32_t count, void **base_address);
/* Contiguous variant; the complete run must end at or below the limit. */
int pmm_alloc_contiguous_blocks_below(uint32_t count,
                                      uint64_t max_address_exclusive,
                                      void **base_address);
/*
 * Allocate a physically contiguous run whose base satisfies alignment and
 * whose complete byte range does not cross boundary (zero disables it).
 * Alignment and nonzero boundary must be powers of two and page multiples.
 */
int pmm_alloc_contiguous_blocks_constrained(
    uint32_t count, uint64_t max_address_exclusive,
    uint64_t alignment, uint64_t boundary, void **base_address);
/* Free a pointer returned by a PMM allocator (identity or direct-map alias). */
void pmm_free_block(void* ptr);
uint32_t pmm_get_total_blocks(void);
uint32_t pmm_get_used_blocks(void);
uint32_t pmm_get_free_blocks(void);
int pmm_is_initialized(void);

#endif
