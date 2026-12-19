/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

/*
 * Fault-injected host test for whole-file FAT32 replacement. The backing disk
 * is a private in-memory FAT32 image; failures are injected only into writes
 * made by this test, never into a host block device.
 */
#include "fat32.h"
#include "block_device.h"
#include "partition_device.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_TOTAL_SECTORS 70000U
#define TEST_RESERVED_SECTORS 32U
#define TEST_FAT_SECTORS 550U
#define TEST_FAT1_LBA TEST_RESERVED_SECTORS
#define TEST_FAT2_LBA (TEST_FAT1_LBA + TEST_FAT_SECTORS)
#define TEST_DATA_LBA (TEST_FAT2_LBA + TEST_FAT_SECTORS)
#define TEST_ROOT_CLUSTER 2U
#define TEST_ROOT_LBA TEST_DATA_LBA
#define TEST_BYTES_PER_SECTOR 512U

static uint8_t* disk_image;
static block_device_t test_device;
static uint64_t last_written_lba;
static int fail_next_nonzero_data_write;
static int fail_next_root_flush;

/* FAT32 mount diagnostics normally go to the kernel serial console. */
void serial_write(const char* text)
{
    (void)text;
}

static void put16(uint8_t* bytes, uint16_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8U);
}

static void put32(uint8_t* bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8U);
    bytes[2] = (uint8_t)(value >> 16U);
    bytes[3] = (uint8_t)(value >> 24U);
}

static uint32_t get32(const uint8_t* bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8U) |
           ((uint32_t)bytes[2] << 16U) |
           ((uint32_t)bytes[3] << 24U);
}

static int sector_is_zero(const uint8_t* bytes)
{
    for (uint32_t i = 0U; i < TEST_BYTES_PER_SECTOR; ++i)
        if (bytes[i] != 0U)
            return 0;
    return 1;
}

block_status_t block_device_read(block_device_t* device, uint64_t lba,
                                 uint32_t count, void* buffer)
{
    if (device != &test_device || !buffer || count == 0U ||
        lba >= device->sector_count ||
        (uint64_t)count > device->sector_count - lba)
        return BLOCK_STATUS_INVALID;
    memcpy(buffer, disk_image + (size_t)lba * TEST_BYTES_PER_SECTOR,
           (size_t)count * TEST_BYTES_PER_SECTOR);
    return BLOCK_STATUS_OK;
}

block_status_t block_device_write(block_device_t* device, uint64_t lba,
                                  uint32_t count, const void* buffer)
{
    if (device != &test_device || !buffer || count == 0U ||
        lba >= device->sector_count ||
        (uint64_t)count > device->sector_count - lba)
        return BLOCK_STATUS_INVALID;

    const uint8_t* source = (const uint8_t*)buffer;
    if (fail_next_nonzero_data_write && lba >= TEST_DATA_LBA &&
        lba != TEST_ROOT_LBA && !sector_is_zero(source))
    {
        fail_next_nonzero_data_write = 0;
        return BLOCK_STATUS_IO_ERROR;
    }

    memcpy(disk_image + (size_t)lba * TEST_BYTES_PER_SECTOR, source,
           (size_t)count * TEST_BYTES_PER_SECTOR);
    last_written_lba = lba + count - 1U;
    return BLOCK_STATUS_OK;
}

block_status_t block_device_flush(block_device_t* device)
{
    if (device != &test_device)
        return BLOCK_STATUS_INVALID;
    if (fail_next_root_flush && last_written_lba == TEST_ROOT_LBA)
    {
        fail_next_root_flush = 0;
        return BLOCK_STATUS_IO_ERROR;
    }
    return BLOCK_STATUS_OK;
}

uint32_t block_device_count(void)
{
    return 1U;
}

block_device_t* block_device_get(uint32_t index)
{
    return index == 0U ? &test_device : NULL;
}

int partition_device_has_table(const block_device_t* device)
{
    return device == &test_device ? 0 : 1;
}

static uint32_t fat_entry(uint32_t copy_lba, uint32_t cluster)
{
    const uint64_t byte_offset = (uint64_t)cluster * 4U;
    const uint64_t lba = (uint64_t)copy_lba +
                         byte_offset / TEST_BYTES_PER_SECTOR;
    const uint32_t offset = (uint32_t)(byte_offset % TEST_BYTES_PER_SECTOR);
    assert(lba < TEST_TOTAL_SECTORS);
    return get32(disk_image + (size_t)lba * TEST_BYTES_PER_SECTOR + offset) &
           0x0FFFFFFFU;
}

static fat32_dirent_t find_file(void)
{
    fat32_dirent_t entries[16];
    int count = fat32_list_directory(fat32_root_cluster(), entries, 16U);
    assert(count >= 0);
    for (int i = 0; i < count; ++i)
        if (strcmp(entries[i].name, "SAFE.TXT") == 0)
            return entries[i];
    fprintf(stderr, "SAFE.TXT disappeared from the root directory\n");
    abort();
}

static void expect_file_contents(const char* expected, uint32_t length)
{
    fat32_dirent_t entry = find_file();
    char contents[2048];
    assert(length < sizeof(contents));
    assert(entry.size == length);
    int read = fat32_read_file(entry.first_cluster, entry.size,
                               contents, sizeof(contents));
    assert(read == (int)length);
    assert(memcmp(contents, expected, length) == 0);
}

static void initialize_test_volume(void)
{
    disk_image = (uint8_t*)calloc((size_t)TEST_TOTAL_SECTORS,
                                  TEST_BYTES_PER_SECTOR);
    assert(disk_image != NULL);
    memset(&test_device, 0, sizeof(test_device));
    memcpy(test_device.name, "fault-disk", sizeof("fault-disk"));
    test_device.sector_count = TEST_TOTAL_SECTORS;
    test_device.sector_size = TEST_BYTES_PER_SECTOR;
    test_device.flags = BLOCK_DEVICE_TRANSPORT_ATA;

    uint8_t* boot = disk_image;
    put16(&boot[11], TEST_BYTES_PER_SECTOR);
    boot[13] = 1U;
    put16(&boot[14], TEST_RESERVED_SECTORS);
    boot[16] = 2U;
    put32(&boot[32], TEST_TOTAL_SECTORS);
    put32(&boot[36], TEST_FAT_SECTORS);
    put32(&boot[44], TEST_ROOT_CLUSTER);
    boot[510] = 0x55U;
    boot[511] = 0xAAU;

    for (uint32_t copy = 0U; copy < 2U; ++copy)
    {
        uint32_t fat_lba = copy == 0U ? TEST_FAT1_LBA : TEST_FAT2_LBA;
        uint8_t* fat = disk_image + (size_t)fat_lba * TEST_BYTES_PER_SECTOR;
        put32(&fat[0], 0x0FFFFFF8U);
        put32(&fat[4], 0xFFFFFFFFU);
        put32(&fat[8], 0x0FFFFFFFU);
    }

    fat32_initialize();
    assert(fat32_is_mounted());
    assert(fat32_root_cluster() == TEST_ROOT_CLUSTER);
}

int main(void)
{
    initialize_test_volume();

    assert(fat32_create_file("/SAFE.TXT") == 0);
    char original[900];
    char replacement[1300];
    char final_contents[320];
    for (uint32_t i = 0U; i < sizeof(original); ++i)
        original[i] = (char)('A' + (i % 23U));
    for (uint32_t i = 0U; i < sizeof(replacement); ++i)
        replacement[i] = (char)('a' + (i % 23U));
    for (uint32_t i = 0U; i < sizeof(final_contents); ++i)
        final_contents[i] = (char)('0' + (i % 10U));

    assert(fat32_write_file("/SAFE.TXT", original, sizeof(original)) == 0);
    fat32_dirent_t original_entry = find_file();
    assert(original_entry.first_cluster >= 2U);
    assert(fat_entry(TEST_FAT1_LBA, original_entry.first_cluster) != 0U);
    expect_file_contents(original, sizeof(original));

    /* A data-sector write fails after the replacement chain was allocated. */
    fail_next_nonzero_data_write = 1;
    assert(fat32_write_file("/SAFE.TXT", replacement,
                            sizeof(replacement)) == -1);
    expect_file_contents(original, sizeof(original));
    assert(fat_entry(TEST_FAT1_LBA, original_entry.first_cluster) != 0U);
    assert(fat_entry(TEST_FAT2_LBA, original_entry.first_cluster) != 0U);

    /*
     * The root-directory write reaches the image, but its flush reports an
     * error. The caller must not reclaim the old chain because the commit
     * outcome is ambiguous; after remount, the new entry is still readable.
     */
    fail_next_root_flush = 1;
    assert(fat32_write_file("/SAFE.TXT", replacement,
                            sizeof(replacement)) == -1);
    fat32_dirent_t ambiguous_entry = find_file();
    assert(ambiguous_entry.first_cluster != original_entry.first_cluster);
    assert(fat_entry(TEST_FAT1_LBA, original_entry.first_cluster) != 0U);
    assert(fat_entry(TEST_FAT2_LBA, original_entry.first_cluster) != 0U);
    fat32_initialize();
    assert(fat32_is_mounted());
    expect_file_contents(replacement, sizeof(replacement));

    /* A subsequent successful commit retires the currently visible old chain. */
    fat32_dirent_t before_success = find_file();
    assert(fat32_write_file("/SAFE.TXT", final_contents,
                            sizeof(final_contents)) == 0);
    expect_file_contents(final_contents, sizeof(final_contents));
    assert(fat_entry(TEST_FAT1_LBA, before_success.first_cluster) == 0U);
    assert(fat_entry(TEST_FAT2_LBA, before_success.first_cluster) == 0U);

    fat32_dirent_t before_truncate = find_file();
    assert(fat32_write_file("/SAFE.TXT", "", 0U) == 0);
    fat32_dirent_t empty_entry = find_file();
    assert(empty_entry.size == 0U);
    assert(empty_entry.first_cluster == 0U);
    assert(fat_entry(TEST_FAT1_LBA, before_truncate.first_cluster) == 0U);
    assert(fat_entry(TEST_FAT2_LBA, before_truncate.first_cluster) == 0U);

    puts("VANTAOS_FAT32_STAGED_REPLACEMENT_OK");
    free(disk_image);
    disk_image = NULL;
    return 0;
}
