/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "fat32_volume_policy.h"

#include <assert.h>
#include <stdint.h>

int main(void)
{
    static const uint8_t efi_guid[16] = {
        0x28U, 0x73U, 0x2AU, 0xC1U, 0x1FU, 0xF8U, 0xD2U, 0x11U,
        0xBAU, 0x4BU, 0x00U, 0xA0U, 0xC9U, 0x3EU, 0xC9U, 0x3BU
    };
    static const uint8_t data_guid[16] = {
        0xAFU, 0x3DU, 0xC6U, 0x0FU, 0x83U, 0x84U, 0x72U, 0x47U,
        0x8EU, 0x79U, 0x3DU, 0x69U, 0xD8U, 0x47U, 0x7DU, 0xE4U
    };

    assert(fat32_volume_is_efi_system_partition(
        PARTITION_SCHEME_MBR, 0xEFU, 0));
    assert(!fat32_volume_is_efi_system_partition(
        PARTITION_SCHEME_MBR, 0x0CU, efi_guid));
    assert(!fat32_volume_is_efi_system_partition(
        PARTITION_SCHEME_MBR, 0x07U, data_guid));
    assert(fat32_volume_is_efi_system_partition(
        PARTITION_SCHEME_GPT, 0U, efi_guid));
    assert(!fat32_volume_is_efi_system_partition(
        PARTITION_SCHEME_GPT, 0xEFU, data_guid));
    assert(!fat32_volume_is_efi_system_partition(
        PARTITION_SCHEME_GPT, 0U, 0));
    assert(!fat32_volume_is_efi_system_partition(
        0U, 0xEFU, efi_guid));
    return 0;
}
