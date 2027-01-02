/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef VANTA_BOOT_INFO_H
#define VANTA_BOOT_INFO_H

#include <stdint.h>

/*
 * Stable, loader-independent handoff contract.
 *
 * Bump VANTA_BOOT_INFO_VERSION when an incompatible layout/meaning change is
 * made. Loaders must set struct_size to sizeof(vanta_boot_info_t); consumers
 * must validate magic, version, and size before using the structure.
 */
#define VANTA_BOOT_INFO_MAGIC 0x56424F49U /* "VBOI" */
#define VANTA_BOOT_INFO_VERSION 4U
#define VANTA_BOOT_INFO_MAX_MEMORY_REGIONS 256U

#define VANTA_BOOT_FLAG_MEMORY_MAP_VALID      (1U << 0)
#define VANTA_BOOT_FLAG_MEMORY_MAP_TRUNCATED  (1U << 1)
#define VANTA_BOOT_FLAG_FRAMEBUFFER_VALID     (1U << 2)
#define VANTA_BOOT_FLAG_ACPI_RSDP_VALID       (1U << 3)
#define VANTA_BOOT_FLAG_LEGACY_INFO_PRESENT   (1U << 4)
/* UEFI live boots must not write to any detected block device. */
#define VANTA_BOOT_FLAG_STORAGE_READ_ONLY    (1U << 5)
/* Explicit UEFI LoadOptions request to enter the interactive recovery UI. */
#define VANTA_BOOT_FLAG_RECOVERY_REQUESTED    (1U << 6)
/* Firmware identified the partition containing the loaded EFI application. */
#define VANTA_BOOT_FLAG_DEVICE_IDENTITY_VALID  (1U << 7)

typedef enum vanta_boot_device_identity_scheme
{
    VANTA_BOOT_DEVICE_IDENTITY_NONE = 0,
    VANTA_BOOT_DEVICE_IDENTITY_MBR = 1,
    VANTA_BOOT_DEVICE_IDENTITY_GPT = 2
} vanta_boot_device_identity_scheme_t;

/*
 * EFI Hard Drive Media Device Path MBRType and SignatureType must describe
 * the same partition format. Reject inconsistent or unsupported pairs rather
 * than deriving an identity from only one field.
 */
static inline uint32_t vanta_boot_device_identity_scheme_from_efi_types(
    uint8_t mbr_type, uint8_t signature_type)
{
    if (mbr_type != signature_type)
        return VANTA_BOOT_DEVICE_IDENTITY_NONE;
    if (signature_type == 1U)
        return VANTA_BOOT_DEVICE_IDENTITY_MBR;
    if (signature_type == 2U)
        return VANTA_BOOT_DEVICE_IDENTITY_GPT;
    return VANTA_BOOT_DEVICE_IDENTITY_NONE;
}

typedef enum vanta_boot_source
{
    VANTA_BOOT_SOURCE_UNKNOWN = 0,
    VANTA_BOOT_SOURCE_MULTIBOOT1 = 1,
    VANTA_BOOT_SOURCE_UEFI = 2
} vanta_boot_source_t;

typedef enum vanta_memory_region_type
{
    VANTA_MEMORY_USABLE = 1,
    VANTA_MEMORY_RESERVED = 2,
    VANTA_MEMORY_ACPI_RECLAIMABLE = 3,
    VANTA_MEMORY_ACPI_NVS = 4,
    VANTA_MEMORY_BAD = 5,
    VANTA_MEMORY_BOOTLOADER_RECLAIMABLE = 6
} vanta_memory_region_type_t;

typedef struct vanta_memory_region
{
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t reserved;
} vanta_memory_region_t;

typedef struct vanta_framebuffer_info
{
    uint64_t address;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t bits_per_pixel;
    uint8_t type;
    uint8_t red_position;
    uint8_t red_mask_size;
    uint8_t green_position;
    uint8_t green_mask_size;
    uint8_t blue_position;
    uint8_t blue_mask_size;
} vanta_framebuffer_info_t;

typedef struct vanta_boot_info
{
    uint32_t magic;
    uint32_t struct_size;
    uint32_t version;
    uint32_t source;
    uint32_t flags;
    uint32_t memory_region_count;
    uint32_t legacy_mem_lower_kib;
    uint32_t legacy_mem_upper_kib;

    uint64_t kernel_image_start;
    uint64_t kernel_image_end;
    uint64_t acpi_rsdp_address;
    uint64_t loader_reclaimable_start;
    uint64_t loader_reclaimable_end;
    uint64_t legacy_info_address;

    vanta_framebuffer_info_t framebuffer;
    vanta_memory_region_t memory_regions[VANTA_BOOT_INFO_MAX_MEMORY_REGIONS];

    /* Optional legacy metadata ranges retained during the GRUB transition. */
    uint64_t legacy_info_length;
    uint64_t legacy_mmap_address;
    uint64_t legacy_mmap_length;

    /* EFI Hard Drive Media Device Path identity for the loaded application. */
    uint32_t boot_device_identity_scheme;
    uint32_t boot_device_partition_number;
    uint64_t boot_device_partition_start_lba;
    uint64_t boot_device_partition_size_lba;
    /* GPT: 16-byte unique partition GUID. MBR: first four bytes are disk ID. */
    uint8_t boot_device_signature[16];
} vanta_boot_info_t;

/*
 * Append a normalized memory-map region, merging only directly adjacent
 * regions with identical semantics. Firmware maps commonly split one usable
 * range into several descriptors; coalescing prevents harmless fragmentation
 * from exhausting the fixed handoff table. Input order is preserved.
 */
static inline int vanta_boot_info_append_memory_region(
    vanta_boot_info_t* info, uint64_t base, uint64_t length, uint32_t type)
{
    if (!info || length > UINT64_MAX - base ||
        info->memory_region_count > VANTA_BOOT_INFO_MAX_MEMORY_REGIONS)
        return 0;
    if (length == 0U)
        return 1;

    if (info->memory_region_count != 0U)
    {
        vanta_memory_region_t* previous =
            &info->memory_regions[info->memory_region_count - 1U];
        if (previous->type == type &&
            previous->length <= UINT64_MAX - previous->base &&
            previous->base + previous->length == base)
        {
            if (length > UINT64_MAX - previous->length)
                return 0;
            previous->length += length;
            return 1;
        }
    }

    if (info->memory_region_count == VANTA_BOOT_INFO_MAX_MEMORY_REGIONS)
        return 0;

    vanta_memory_region_t* region =
        &info->memory_regions[info->memory_region_count++];
    region->base = base;
    region->length = length;
    region->type = type;
    region->reserved = 0U;
    return 1;
}

/* Kernel-owned normalized handoff retained for the kernel lifetime. */
const vanta_boot_info_t* kernel_get_boot_info(void);

#endif
