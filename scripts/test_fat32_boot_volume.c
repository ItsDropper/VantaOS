/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 *
 * Host regression for firmware-selected FAT32 boot-disk and data-volume policy.
 */
#include "fat32.h"
#include "block_device.h"
#include "partition_scan.h"
#include "vanta_boot_info.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

#define TEST_SECTORS 1024U
#define TEST_SECTOR_SIZE 512U
#define ESP_GUID \
    { 0x28U, 0x73U, 0x2AU, 0xC1U, 0x1FU, 0xF8U, 0xD2U, 0x11U, \
      0xBAU, 0x4BU, 0x00U, 0xA0U, 0xC9U, 0x3EU, 0xC9U, 0x3BU }

static uint8_t images[3][TEST_SECTORS * TEST_SECTOR_SIZE];
static block_device_t devices[3];
static block_device_t *enumeration[3];
static device_t test_parent_disk;
static device_t test_other_parent_disk;
static vanta_boot_info_t boot_info;

const vanta_boot_info_t *kernel_get_boot_info(void)
{
    return &boot_info;
}

void serial_write(const char *text)
{
    (void)text;
}

uint32_t block_device_count(void)
{
    return 3U;
}

block_device_t *block_device_get(uint32_t index)
{
    return index < 3U ? enumeration[index] : NULL;
}

block_status_t block_device_read(block_device_t *device, uint64_t lba,
                                 uint32_t count, void *buffer)
{
    if (!device || !buffer || count == 0U || lba >= TEST_SECTORS ||
        (uint64_t)count > TEST_SECTORS - lba)
        return BLOCK_STATUS_INVALID;
    unsigned index = device == &devices[0] ? 0U :
                     device == &devices[1] ? 1U :
                     device == &devices[2] ? 2U : 3U;
    if (index >= 3U)
        return BLOCK_STATUS_INVALID;
    memcpy(buffer, &images[index][(size_t)lba * TEST_SECTOR_SIZE],
           (size_t)count * TEST_SECTOR_SIZE);
    return BLOCK_STATUS_OK;
}

block_status_t block_device_write(block_device_t *device, uint64_t lba,
                                  uint32_t count, const void *buffer)
{
    (void)device;
    (void)lba;
    (void)count;
    (void)buffer;
    return BLOCK_STATUS_READ_ONLY;
}

block_status_t block_device_flush(block_device_t *device)
{
    (void)device;
    return BLOCK_STATUS_OK;
}

int partition_device_has_table(const block_device_t *device)
{
    (void)device;
    return 0;
}

static void put16(uint8_t *bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8U);
}

static void put32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8U);
    bytes[2] = (uint8_t)(value >> 16U);
    bytes[3] = (uint8_t)(value >> 24U);
}

static void make_volume(unsigned index, uint32_t root_cluster)
{
    memset(images[index], 0, sizeof(images[index]));
    uint8_t *boot = images[index];
    put16(boot + 11U, TEST_SECTOR_SIZE);
    boot[13U] = 1U;
    put16(boot + 14U, 1U);
    boot[16U] = 1U;
    put32(boot + 32U, TEST_SECTORS);
    put32(boot + 36U, 8U);
    put32(boot + 44U, root_cluster);
    boot[510U] = 0x55U;
    boot[511U] = 0xAAU;
}

static void initialize_devices(void)
{
    static const uint8_t esp_guid[16] = ESP_GUID;
    memset(devices, 0, sizeof(devices));
    memset(&test_parent_disk, 0, sizeof(test_parent_disk));
    memset(&test_other_parent_disk, 0, sizeof(test_other_parent_disk));
    memset(&boot_info, 0, sizeof(boot_info));
    make_volume(0U, 2U);
    make_volume(1U, 3U);
    make_volume(2U, 4U);

    for (unsigned i = 0U; i < 3U; ++i)
    {
        devices[i].sector_count = TEST_SECTORS;
        devices[i].sector_size = TEST_SECTOR_SIZE;
        devices[i].flags = BLOCK_DEVICE_PARTITION;
        devices[i].parent_device = i == 2U ? &test_other_parent_disk :
                                                &test_parent_disk;
        devices[i].partition_scheme = PARTITION_SCHEME_GPT;
        devices[i].partition_start_lba = 40U + i * 200U;
        devices[i].partition_size_lba = TEST_SECTORS;
        if (i == 0U)
            memcpy(devices[i].partition_type_guid, esp_guid, 16U);
        else
            memset(devices[i].partition_type_guid, 0xAA, 16U);
        for (unsigned j = 0U; j < 16U; ++j)
            devices[i].partition_unique_guid[j] =
                (uint8_t)((i == 0U ? 0xA0U : i == 1U ? 0xB0U : 0xC0U) + j);
    }
    enumeration[0] = &devices[0];
    enumeration[1] = &devices[1];
    enumeration[2] = &devices[2];
    boot_info.magic = VANTA_BOOT_INFO_MAGIC;
    boot_info.struct_size = sizeof(boot_info);
    boot_info.version = VANTA_BOOT_INFO_VERSION;
    boot_info.source = VANTA_BOOT_SOURCE_UEFI;
    boot_info.flags = VANTA_BOOT_FLAG_DEVICE_IDENTITY_VALID;
    boot_info.boot_device_identity_scheme = VANTA_BOOT_DEVICE_IDENTITY_GPT;
    boot_info.boot_device_partition_start_lba = 40U;
    boot_info.boot_device_partition_size_lba = TEST_SECTORS;
    for (unsigned i = 0U; i < 16U; ++i)
        boot_info.boot_device_signature[i] = (uint8_t)(0xA0U + i);
}

int main(void)
{
    assert(vanta_boot_device_identity_scheme_from_efi_types(
               1U, 1U) == VANTA_BOOT_DEVICE_IDENTITY_MBR);
    assert(vanta_boot_device_identity_scheme_from_efi_types(
               2U, 2U) == VANTA_BOOT_DEVICE_IDENTITY_GPT);
    assert(vanta_boot_device_identity_scheme_from_efi_types(
               1U, 2U) == VANTA_BOOT_DEVICE_IDENTITY_NONE);
    assert(vanta_boot_device_identity_scheme_from_efi_types(
               2U, 1U) == VANTA_BOOT_DEVICE_IDENTITY_NONE);
    assert(vanta_boot_device_identity_scheme_from_efi_types(
               0U, 0U) == VANTA_BOOT_DEVICE_IDENTITY_NONE);

    initialize_devices();

    /* Firmware identifies the ESP, but installed system data lives on its
       non-ESP sibling. The data partition must win regardless of enumeration. */
    fat32_initialize();
    assert(fat32_is_mounted());
    assert(fat32_root_cluster() == 3U);

    enumeration[0] = &devices[1];
    enumeration[1] = &devices[2];
    enumeration[2] = &devices[0];
    fat32_initialize();
    assert(fat32_is_mounted());
    assert(fat32_root_cluster() == 3U);

    /* A second valid non-ESP sibling on the same disk is ambiguous. */
    devices[2].parent_device = &test_parent_disk;
    fat32_initialize();
    assert(!fat32_is_mounted());
    devices[2].parent_device = &test_other_parent_disk;

    /* A stale identity must not fall back to another disk or partition. */
    boot_info.boot_device_partition_start_lba = 900U;
    fat32_initialize();
    assert(!fat32_is_mounted());

    /* Cloned GPT identities are ambiguous and must fail closed. */
    initialize_devices();
    memcpy(devices[1].partition_unique_guid,
           devices[0].partition_unique_guid, 16U);
    devices[1].partition_start_lba = devices[0].partition_start_lba;
    devices[1].partition_size_lba = devices[0].partition_size_lba;
    fat32_initialize();
    assert(!fat32_is_mounted());

    /* MBR uses disk signature + extent to identify the ESP, then its
       non-ESP sibling is selected as the installed data volume. */
    initialize_devices();
    for (unsigned i = 0U; i < 3U; ++i)
    {
        devices[i].partition_scheme = PARTITION_SCHEME_MBR;
        devices[i].partition_mbr_disk_signature[0] =
            i == 2U ? 0x9AU : 0x12U;
        devices[i].partition_mbr_disk_signature[1] =
            i == 2U ? 0xBCU : 0x34U;
        devices[i].partition_mbr_disk_signature[2] =
            i == 2U ? 0xDEU : 0x56U;
        devices[i].partition_mbr_disk_signature[3] =
            i == 2U ? 0xF0U : 0x78U;
    }
    devices[0].partition_type = 0xEFU;
    devices[1].partition_type = 0x07U;
    boot_info.boot_device_identity_scheme = VANTA_BOOT_DEVICE_IDENTITY_MBR;
    boot_info.boot_device_signature[0] = 0x12U;
    boot_info.boot_device_signature[1] = 0x34U;
    boot_info.boot_device_signature[2] = 0x56U;
    boot_info.boot_device_signature[3] = 0x78U;
    fat32_initialize();
    assert(fat32_is_mounted());
    assert(fat32_root_cluster() == 3U);

    /* A wrong MBR disk signature must not match the same start/size. */
    devices[0].partition_mbr_disk_signature[3] ^= 0x01U;
    fat32_initialize();
    assert(!fat32_is_mounted());

    /* A live read-only image with only an ESP may use that ESP as fallback. */
    initialize_devices();
    memset(images[1], 0, sizeof(images[1]));
    devices[0].flags |= BLOCK_DEVICE_READ_ONLY;
    devices[1].flags |= BLOCK_DEVICE_READ_ONLY;
    boot_info.flags |= VANTA_BOOT_FLAG_STORAGE_READ_ONLY;
    fat32_initialize();
    assert(fat32_is_mounted());
    assert(fat32_root_cluster() == 2U);
    assert((devices[0].flags & BLOCK_DEVICE_READ_ONLY) != 0U);

    /* The same missing data volume is not acceptable for an installed,
       writable system. */
    boot_info.flags &= ~VANTA_BOOT_FLAG_STORAGE_READ_ONLY;
    fat32_initialize();
    assert(!fat32_is_mounted());

    return 0;
}
