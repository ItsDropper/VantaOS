/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "block_device.h"
#include "partition_device.h"
#include "vanta_boot_info.h"

#include <assert.h>
#include <string.h>

static vanta_boot_info_t test_boot_info;
const vanta_boot_info_t* kernel_get_boot_info(void) { return &test_boot_info; }

static unsigned read_calls;

static uint8_t valid_mbr[512];
static uint8_t gpt_disk[128U * 512U];

static void write_u32(uint8_t *out, uint32_t value);

static uint32_t test_crc(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < length; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0U; bit < 8U; ++bit)
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

static void write_u64(uint8_t *out, uint64_t value)
{
    write_u32(out, (uint32_t)value);
    write_u32(out + 4U, (uint32_t)(value >> 32U));
}

static void make_gpt_header(uint8_t *header, uint64_t current,
                            uint64_t backup, uint64_t entries_lba,
                            uint32_t entries_crc)
{
    memset(header, 0, 512U);
    memcpy(header, "EFI PART", 8U);
    write_u32(header + 8U, 0x00010000U);
    write_u32(header + 12U, 92U);
    write_u64(header + 24U, current);
    write_u64(header + 32U, backup);
    write_u64(header + 40U, 34U);
    write_u64(header + 48U, 94U);
    for (unsigned i = 0U; i < 16U; ++i)
        header[56U + i] = (uint8_t)(0x20U + i);
    write_u64(header + 72U, entries_lba);
    write_u32(header + 80U, 1U);
    write_u32(header + 84U, 128U);
    write_u32(header + 88U, entries_crc);
    write_u32(header + 16U, test_crc(header, 92U));
}

static void make_gpt_disk(void)
{
    memset(gpt_disk, 0, sizeof(gpt_disk));
    gpt_disk[510] = 0x55U;
    gpt_disk[511] = 0xAAU;
    gpt_disk[446U + 4U] = 0xEEU;
    write_u32(gpt_disk + 446U + 8U, 1U);
    write_u32(gpt_disk + 446U + 12U, 127U);

    uint8_t *entry = gpt_disk + 2U * 512U;
    for (unsigned i = 0U; i < 16U; ++i) {
        entry[i] = (uint8_t)(0x11U + i);
        entry[16U + i] = (uint8_t)(0xA0U + i);
    }
    write_u64(entry + 32U, 40U);
    write_u64(entry + 40U, 80U);
    const uint32_t entries_crc = test_crc(entry, 128U);
    memcpy(gpt_disk + 126U * 512U, entry, 128U);
    make_gpt_header(gpt_disk + 512U, 1U, 127U, 2U, entries_crc);
    make_gpt_header(gpt_disk + 127U * 512U, 127U, 1U, 126U, entries_crc);
}

static block_status_t gpt_read(block_device_t *device, uint64_t lba,
                               uint32_t count, void *buffer)
{
    (void)device;
    if (!buffer || !count || lba >= 128U || (uint64_t)count > 128U - lba)
        return BLOCK_STATUS_OUT_OF_RANGE;
    memcpy(buffer, gpt_disk + (size_t)lba * 512U, (size_t)count * 512U);
    return BLOCK_STATUS_OK;
}

static const block_device_ops_t gpt_ops = { gpt_read, 0, 0 };

static void write_u32(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8U);
    out[2] = (uint8_t)(value >> 16U);
    out[3] = (uint8_t)(value >> 24U);
}

static block_status_t valid_read(block_device_t *device, uint64_t lba,
                                 uint32_t count, void *buffer)
{
    (void)device;
    if (!buffer || !count || lba >= 128U || (uint64_t)count > 128U - lba)
        return BLOCK_STATUS_OUT_OF_RANGE;
    memset(buffer, 0, (size_t)count * 512U);
    if (lba == 0U)
        memcpy(buffer, valid_mbr, sizeof(valid_mbr));
    return BLOCK_STATUS_OK;
}

static const block_device_ops_t valid_ops = {
    valid_read, 0, 0
};



static block_status_t failing_read(block_device_t *device, uint64_t lba,
                                   uint32_t count, void *buffer)
{
    (void)device;
    (void)lba;
    (void)count;
    (void)buffer;
    ++read_calls;
    return BLOCK_STATUS_IO_ERROR;
}

static const block_device_ops_t failing_ops = {
    failing_read, 0, 0
};

void serial_write(const char *text)
{
    (void)text;
}

int main(void)
{
    block_device_t disk;
    memset(&disk, 0, sizeof(disk));
    memcpy(disk.name, "failing-disk", sizeof("failing-disk"));
    disk.sector_count = 128U;
    disk.sector_size = 512U;
    disk.ops = &failing_ops;

    assert(block_device_register(&disk) == BLOCK_STATUS_OK);
    assert(!partition_device_has_table(&disk));

    /* A failed first scan must not become a false success on repeat. */
    assert(partition_device_scan_disk(&disk) == 0);
    unsigned calls_after_first_scan = read_calls;
    assert(calls_after_first_scan > 0U);
    assert(partition_device_scan_disk(&disk) == 0);
    assert(read_calls == calls_after_first_scan);
    assert(!partition_device_has_table(&disk));

    assert(block_device_unregister(&disk) == BLOCK_STATUS_OK);

    /* A name collision on partition 2 must roll back partition 1. */
    block_device_t disk2;
    block_device_t conflict;
    memset(&disk2, 0, sizeof(disk2));
    memset(&conflict, 0, sizeof(conflict));
    memset(valid_mbr, 0, sizeof(valid_mbr));
    valid_mbr[510] = 0x55U;
    valid_mbr[511] = 0xAAU;
    valid_mbr[446U + 4U] = 0x0CU;
    write_u32(valid_mbr + 446U + 8U, 1U);
    write_u32(valid_mbr + 446U + 12U, 10U);
    valid_mbr[462U + 4U] = 0x0CU;
    write_u32(valid_mbr + 462U + 8U, 20U);
    write_u32(valid_mbr + 462U + 12U, 10U);

    memcpy(disk2.name, "rollback", sizeof("rollback"));
    disk2.sector_count = 128U;
    disk2.sector_size = 512U;
    disk2.ops = &valid_ops;
    disk2.driver_data = valid_mbr;
    memcpy(conflict.name, "rollbackp2", sizeof("rollbackp2"));
    conflict.sector_count = 1U;
    conflict.sector_size = 512U;
    conflict.ops = &failing_ops;

    assert(block_device_register(&conflict) == BLOCK_STATUS_OK);
    assert(block_device_register(&disk2) == BLOCK_STATUS_OK);
    uint32_t count_before_scan = block_device_count();
    assert(partition_device_scan_disk(&disk2) == 0);
    assert(block_device_count() == count_before_scan);
    assert(block_device_find("rollbackp1") == 0);
    assert(block_device_find("rollbackp2") == &conflict);
    assert(partition_device_has_table(&disk2));
    assert(partition_device_scan_disk(&disk2) == 0);
    assert(block_device_count() == count_before_scan);
    assert(block_device_unregister(&disk2) == BLOCK_STATUS_OK);
    assert(block_device_unregister(&conflict) == BLOCK_STATUS_OK);

    /* A successfully published partition is a child of its whole-disk node. */
    block_device_t disk3;
    memset(&disk3, 0, sizeof(disk3));
    memset(valid_mbr, 0, sizeof(valid_mbr));
    valid_mbr[510] = 0x55U;
    valid_mbr[511] = 0xAAU;
    valid_mbr[440U] = 0x12U;
    valid_mbr[441U] = 0x34U;
    valid_mbr[442U] = 0x56U;
    valid_mbr[443U] = 0x78U;
    valid_mbr[446U + 4U] = 0x0CU;
    write_u32(valid_mbr + 446U + 8U, 1U);
    write_u32(valid_mbr + 446U + 12U, 10U);
    memcpy(disk3.name, "parent-disk", sizeof("parent-disk"));
    disk3.sector_count = 128U;
    disk3.sector_size = 512U;
    disk3.ops = &valid_ops;
    assert(block_device_register(&disk3) == BLOCK_STATUS_OK);
    assert(partition_device_scan_disk(&disk3) == 1);
    block_device_t* partition = block_device_find("parent-diskp1");
    assert(partition != NULL);
    assert(partition->parent_device == &disk3.core);
    assert(partition->core.parent == &disk3.core);
    assert(partition->partition_start_lba == 1U);
    assert(partition->partition_size_lba == 10U);
    assert(partition->partition_mbr_disk_signature[0] == 0x12U);
    assert(partition->partition_mbr_disk_signature[3] == 0x78U);
    for (unsigned i = 0U; i < 16U; ++i) {
        assert(partition->partition_type_guid[i] == 0U);
        assert(partition->partition_unique_guid[i] == 0U);
    }
    assert(device_find(DEVICE_BUS_VIRTUAL, "parent-diskp1") ==
           &partition->core);
    assert(block_device_unregister(&disk3) == BLOCK_STATUS_BUSY);
    assert(block_device_unregister(partition) == BLOCK_STATUS_OK);
    assert(block_device_unregister(&disk3) == BLOCK_STATUS_OK);
    assert(device_count() == 0U);

    /* GPT unique partition identity survives partition-device publication. */
    block_device_t gpt_parent;
    memset(&gpt_parent, 0, sizeof(gpt_parent));
    make_gpt_disk();
    memcpy(gpt_parent.name, "guid-disk", sizeof("guid-disk"));
    gpt_parent.sector_count = 128U;
    gpt_parent.sector_size = 512U;
    gpt_parent.ops = &gpt_ops;
    assert(block_device_register(&gpt_parent) == BLOCK_STATUS_OK);
    assert(partition_device_scan_disk(&gpt_parent) == 1);
    partition = block_device_find("guid-diskp1");
    assert(partition != NULL);
    assert(partition->partition_scheme == 2U);
    assert(partition->partition_start_lba == 40U);
    assert(partition->partition_size_lba == 41U);
    for (unsigned i = 0U; i < 4U; ++i)
        assert(partition->partition_mbr_disk_signature[i] == 0U);
    for (unsigned i = 0U; i < 16U; ++i) {
        assert(partition->partition_type_guid[i] == (uint8_t)(0x11U + i));
        assert(partition->partition_unique_guid[i] == (uint8_t)(0xA0U + i));
    }
    assert(block_device_unregister(&gpt_parent) == BLOCK_STATUS_BUSY);
    assert(block_device_unregister(partition) == BLOCK_STATUS_OK);
    assert(block_device_unregister(&gpt_parent) == BLOCK_STATUS_OK);

    /* UEFI live-boot protection propagates from the whole disk to partitions. */
    block_device_t disk4;
    memset(&disk4, 0, sizeof(disk4));
    memset(valid_mbr, 0, sizeof(valid_mbr));
    valid_mbr[510] = 0x55U;
    valid_mbr[511] = 0xAAU;
    valid_mbr[446U + 4U] = 0x0CU;
    write_u32(valid_mbr + 446U + 8U, 1U);
    write_u32(valid_mbr + 446U + 12U, 10U);
    memcpy(disk4.name, "uefi-parent", sizeof("uefi-parent"));
    disk4.sector_count = 128U;
    disk4.sector_size = 512U;
    disk4.ops = &valid_ops;
    test_boot_info.source = VANTA_BOOT_SOURCE_UEFI;
    test_boot_info.flags = VANTA_BOOT_FLAG_STORAGE_READ_ONLY;
    assert(block_device_register_disk(&disk4) == BLOCK_STATUS_OK);
    assert((disk4.flags & BLOCK_DEVICE_READ_ONLY) != 0U);
    assert(partition_device_scan_disk(&disk4) == 1);
    partition = block_device_find("disk0p1");
    assert(partition != NULL);
    assert((partition->flags & BLOCK_DEVICE_READ_ONLY) != 0U);
    assert(block_device_write(partition, 0U, 1U, valid_mbr) ==
           BLOCK_STATUS_READ_ONLY);
    assert(block_device_unregister(partition) == BLOCK_STATUS_OK);
    assert(block_device_unregister(&disk4) == BLOCK_STATUS_OK);
    test_boot_info.source = VANTA_BOOT_SOURCE_MULTIBOOT1;
    test_boot_info.flags = 0U;
    assert(device_count() == 0U);
    return 0;
}
