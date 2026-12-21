/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef VANTA_FAT32_VOLUME_POLICY_H
#define VANTA_FAT32_VOLUME_POLICY_H

#include <stdint.h>
#include "partition_scan.h"

/*
 * EFI System Partitions are boot media, not the writable system data volume.
 * GPT identifies them by type GUID; legacy MBR uses partition type 0xEF.
 */
static inline int fat32_volume_is_efi_system_partition(
    uint8_t scheme, uint8_t mbr_type, const uint8_t type_guid[16])
{
    static const uint8_t efi_system_type_guid[16] = {
        0x28U, 0x73U, 0x2AU, 0xC1U, 0x1FU, 0xF8U, 0xD2U, 0x11U,
        0xBAU, 0x4BU, 0x00U, 0xA0U, 0xC9U, 0x3EU, 0xC9U, 0x3BU
    };

    if (scheme == PARTITION_SCHEME_MBR)
        return mbr_type == 0xEFU;
    if (scheme != PARTITION_SCHEME_GPT || !type_guid)
        return 0;

    for (uint32_t i = 0U; i < sizeof(efi_system_type_guid); ++i)
        if (type_guid[i] != efi_system_type_guid[i])
            return 0;
    return 1;
}

#endif
