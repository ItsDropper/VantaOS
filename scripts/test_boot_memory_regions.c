/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "vanta_boot_info.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    vanta_boot_info_t info;
    memset(&info, 0, sizeof(info));

    assert(vanta_boot_info_append_memory_region(
        &info, 0x100000ULL, 0x1000ULL, VANTA_MEMORY_USABLE));
    assert(vanta_boot_info_append_memory_region(
        &info, 0x101000ULL, 0x3000ULL, VANTA_MEMORY_USABLE));
    assert(info.memory_region_count == 1U);
    assert(info.memory_regions[0].base == 0x100000ULL);
    assert(info.memory_regions[0].length == 0x4000ULL);

    assert(vanta_boot_info_append_memory_region(
        &info, 0x105000ULL, 0x1000ULL, VANTA_MEMORY_USABLE));
    assert(vanta_boot_info_append_memory_region(
        &info, 0x106000ULL, 0x1000ULL, VANTA_MEMORY_RESERVED));
    assert(info.memory_region_count == 3U);
    assert(info.memory_regions[1].base == 0x105000ULL);
    assert(info.memory_regions[2].type == VANTA_MEMORY_RESERVED);

    uint32_t count_before = info.memory_region_count;
    assert(vanta_boot_info_append_memory_region(
        &info, 0x107000ULL, 0U, VANTA_MEMORY_RESERVED));
    assert(info.memory_region_count == count_before);
    assert(!vanta_boot_info_append_memory_region(
        &info, UINT64_MAX - 7U, 16U, VANTA_MEMORY_USABLE));
    assert(info.memory_region_count == count_before);

    memset(&info, 0, sizeof(info));
    for (uint32_t i = 0; i < VANTA_BOOT_INFO_MAX_MEMORY_REGIONS + 64U; ++i)
        assert(vanta_boot_info_append_memory_region(
            &info, 0x100000ULL + (uint64_t)i * 0x1000ULL,
            0x1000ULL, VANTA_MEMORY_USABLE));
    assert(info.memory_region_count == 1U);
    assert(info.memory_regions[0].length ==
           (uint64_t)(VANTA_BOOT_INFO_MAX_MEMORY_REGIONS + 64U) * 0x1000ULL);

    memset(&info, 0, sizeof(info));
    for (uint32_t i = 0; i < VANTA_BOOT_INFO_MAX_MEMORY_REGIONS; ++i)
        assert(vanta_boot_info_append_memory_region(
            &info, 0x100000ULL + (uint64_t)i * 0x2000ULL,
            0x1000ULL, VANTA_MEMORY_USABLE));
    assert(info.memory_region_count == VANTA_BOOT_INFO_MAX_MEMORY_REGIONS);
    assert(!vanta_boot_info_append_memory_region(
        &info, 0x100000ULL + (uint64_t)VANTA_BOOT_INFO_MAX_MEMORY_REGIONS *
            0x2000ULL, 0x1000ULL, VANTA_MEMORY_USABLE));
    assert(info.memory_region_count == VANTA_BOOT_INFO_MAX_MEMORY_REGIONS);

    puts("VANTAOS_BOOT_MEMORY_REGION_COALESCING_OK");
    return 0;
}
