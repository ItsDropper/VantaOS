/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "pci.h"
#include "ktrace.h"

#include <assert.h>
#include <stdint.h>

/* PCI_TEST validates config-space parsing independently of kernel tracing. */
void ktrace_emit(uint32_t type, uint32_t cpu_id, uint64_t arg0, uint64_t arg1)
{
    (void)type;
    (void)cpu_id;
    (void)arg0;
    (void)arg1;
}

#define CONFIG_ADDRESS_PORT 0xCF8U
#define CONFIG_DATA_PORT 0xCFCU

static uint32_t config_space[64];
static uint32_t extended_config[1024];
static uint32_t segment_config[1024];
static uint32_t selected_address;

void pci_test_outl(uint16_t port, uint32_t value)
{
    if (port == CONFIG_ADDRESS_PORT) {
        selected_address = value;
        return;
    }
    assert(port == CONFIG_DATA_PORT);
    config_space[(selected_address & 0xFCU) / 4U] = value;
}

uint32_t pci_test_inl(uint16_t port)
{
    assert(port == CONFIG_DATA_PORT);
    return config_space[(selected_address & 0xFCU) / 4U];
}

int pci_test_ecam_read32(uint16_t segment, uint8_t bus, uint8_t slot,
                         uint8_t function, uint16_t offset,
                         uint32_t* value)
{
    (void)bus; (void)slot; (void)function;
    if (!value || offset > 0xFFCU || (offset & 3U))
        return 0;
    if (segment != 0U) {
        *value = segment_config[offset / 4U];
        return 1;
    }
    if (offset < 0x100U)
        return 0;
    *value = extended_config[offset / 4U];
    return 1;
}

int pci_test_ecam_write32(uint16_t segment, uint8_t bus, uint8_t slot,
                          uint8_t function, uint16_t offset, uint32_t value)
{
    (void)bus; (void)slot; (void)function;
    if (segment == 0U || offset > 0xFFCU || (offset & 3U))
        return 0;
    segment_config[offset / 4U] = value;
    return 1;
}

static void reset_config(void)
{
    for (unsigned i = 0; i < 64U; ++i)
        config_space[i] = 0U;
    for (unsigned i = 0; i < 1024U; ++i) {
        extended_config[i] = 0U;
        segment_config[i] = 0U;
    }
    selected_address = 0U;
    config_space[3] = 0U; /* Type-0 header. */
    config_space[1] = 0x00100000U; /* Status.capabilities-list bit. */
}

static void set_byte(uint8_t offset, uint8_t value)
{
    unsigned index = offset / 4U;
    unsigned shift = (unsigned)(offset & 3U) * 8U;
    config_space[index] = (config_space[index] & ~(0xFFU << shift)) |
                          ((uint32_t)value << shift);
}

static void set_word(uint8_t offset, uint16_t value)
{
    set_byte(offset, (uint8_t)value);
    set_byte((uint8_t)(offset + 1U), (uint8_t)(value >> 8U));
}

int main(void)
{
    const struct pci_device device = {
        .bus = 0U, .slot = 2U, .function = 0U,
        .vendor_id = 0x10DEU, .device_id = 0x2503U
    };
    uint8_t offset = 0xAAU;

    reset_config();
    set_byte(0x34U, 0x50U);
    set_byte(0x50U, 0x01U); /* Power management. */
    set_byte(0x51U, 0x60U);
    set_byte(0x60U, 0x05U); /* MSI. */
    set_byte(0x61U, 0x70U);
    set_byte(0x70U, 0x11U); /* MSI-X. */
    set_byte(0x71U, 0x00U);
    assert(pci_find_capability(&device, 0x05U, &offset));
    assert(offset == 0x60U);
    assert(pci_find_capability(&device, 0x11U, &offset));
    assert(offset == 0x70U);
    assert(!pci_find_capability(&device, 0x10U, &offset));
    assert(offset == 0U);

    /* No capability-list status bit means the pointer must not be followed. */
    config_space[1] &= ~0x00100000U;
    offset = 0xAAU;
    assert(!pci_find_capability(&device, 0x05U, &offset));
    assert(offset == 0U);

    reset_config();
    set_byte(0x34U, 0x51U); /* Misaligned pointer. */
    assert(!pci_find_capability(&device, 0x05U, &offset));
    reset_config();
    set_byte(0x34U, 0x40U);
    set_byte(0x40U, 0x01U);
    set_byte(0x41U, 0x40U); /* Self-cycle. */
    assert(!pci_find_capability(&device, 0x05U, &offset));
    reset_config();
    set_byte(0x34U, 0xFCU);
    set_byte(0xFCU, 0x01U);
    set_byte(0xFDU, 0x40U); /* Cycle at final valid dword. */
    assert(!pci_find_capability(&device, 0x05U, &offset));

    reset_config();
    config_space[3] = 0x00020000U; /* CardBus header is not supported here. */
    set_byte(0x34U, 0x50U);
    assert(!pci_find_capability(&device, 0x05U, &offset));

    assert(!pci_find_capability(0, 0x05U, &offset));
    /* PCIe extended capabilities use the 12-bit next pointer. */
    struct pci_device pcie_device = device;
    uint16_t extended_offset = 0xAAAAU;
    extended_config[0x100U / 4U] = (0x180U << 20U) | (1U << 16U) | 0x0001U;
    extended_config[0x180U / 4U] = (2U << 16U) | 0x000DU; /* AER */
    assert(pci_find_extended_capability(&pcie_device, 0x000DU,
                                        &extended_offset));
    assert(extended_offset == 0x180U);
    assert(!pci_find_extended_capability(&pcie_device, 0x000EU,
                                         &extended_offset));
    assert(extended_offset == 0U);

    /* Malformed pointers and loops must fail closed. */
    extended_config[0x100U / 4U] = (0x181U << 20U) | 0x0001U;
    assert(!pci_find_extended_capability(&pcie_device, 0x000DU,
                                         &extended_offset));
    extended_config[0x100U / 4U] = (0x100U << 20U) | 0x0001U;
    assert(!pci_find_extended_capability(&pcie_device, 0x000DU,
                                         &extended_offset));
    assert(!pci_find_extended_capability(&pcie_device, 0U,
                                         &extended_offset));
    assert(!pci_find_extended_capability(&pcie_device, 0xFFFFU,
                                         &extended_offset));

    /* Nonzero PCI segments must use ECAM for ordinary configuration space. */
    struct pci_device secondary_segment = {
        .bus = 3U, .slot = 4U, .function = 1U, .segment_group = 2U
    };
    segment_config[0x04U / 4U] = 0xAABBCCDDU;
    assert(pci_read_config32(&secondary_segment, 0x04U) == 0xAABBCCDDU);
    assert(pci_read_config16(&secondary_segment, 0x04U) == 0xCCDDU);
    assert(pci_write_config16(&secondary_segment, 0x04U, 0x1234U));
    assert(segment_config[0x04U / 4U] == 0xAABB1234U);
    assert(pci_write_config32(&secondary_segment, 0x10U, 0xDEADBEEFU));
    assert(pci_read_config32(&secondary_segment, 0x10U) == 0xDEADBEEFU);
    assert(!pci_find_extended_capability(&pcie_device, 0x000DU, 0));
    assert(!pci_read_config_extended32(&pcie_device, 0x0FCU,
                                       (uint32_t*)&selected_address));
    assert(!pci_read_config_extended32(&pcie_device, 0x100U, 0));

    assert(!pci_find_capability(&device, 0U, &offset));
    assert(!pci_find_capability(&device, 0xFFU, &offset));
    assert(!pci_find_capability(&device, 0x05U, 0));

    /*
     * PCI command updates must preserve unrelated command bits and the
     * adjacent status word, which has write-one-to-clear semantics.
     */
    reset_config();
    config_space[1] = 0xA5A50008U;
    assert(pci_enable_io_space(&device));
    assert((config_space[1] & 0xFFFFU) == 0x0009U);
    assert((config_space[1] >> 16U) == 0xA5A5U);
    assert(pci_enable_memory_space(&device));
    assert((config_space[1] & 0xFFFFU) == 0x000BU);
    assert((config_space[1] >> 16U) == 0xA5A5U);
    assert(pci_enable_bus_mastering(&device));
    assert((config_space[1] & 0xFFFFU) == 0x000FU);
    assert((config_space[1] >> 16U) == 0xA5A5U);
    assert(pci_disable_bus_mastering(&device));
    assert((config_space[1] & 0xFFFFU) == 0x000BU);
    assert((config_space[1] >> 16U) == 0xA5A5U);
    assert(!pci_disable_bus_mastering(NULL));

    /*
     * MSI programming must use the right 32/64-bit capability layout, keep
     * only message zero unmasked, and leave the device disabled on conflicts.
     */
    reset_config();
    set_byte(0x34U, 0x50U);
    set_byte(0x50U, 0x05U);
    set_byte(0x51U, 0x70U);
    set_word(0x52U, 0x0187U); /* MSI enabled, 64-bit, per-vector masking. */
    set_byte(0x70U, 0x11U);
    set_byte(0x71U, 0x00U); /* MSI-X disabled. */
    assert(pci_enable_msi(&device, 0x51U, 7U));
    assert(pci_read_config32(&device, 0x54U) == 0xFEE07000U);
    assert(pci_read_config32(&device, 0x58U) == 0U);
    assert(pci_read_config16(&device, 0x5CU) == 0x4051U);
    assert(pci_read_config32(&device, 0x60U) == 0U);
    assert((pci_read_config16(&device, 0x52U) & 0x0071U) == 0x0001U);
    assert(pci_disable_msi(&device));
    assert((pci_read_config16(&device, 0x52U) & 0x0001U) == 0U);
    assert(pci_disable_msi(&device)); /* Idempotent. */

    reset_config();
    set_byte(0x34U, 0x50U);
    set_byte(0x50U, 0x05U);
    set_byte(0x51U, 0x00U);
    set_word(0x52U, 0x0100U); /* 32-bit, per-vector mask. */
    assert(pci_enable_msi(&device, 0x62U, 2U));
    assert(pci_read_config32(&device, 0x54U) == 0xFEE02000U);
    assert(pci_read_config16(&device, 0x58U) == 0x4062U);
    assert(pci_read_config32(&device, 0x5CU) == 0U);

    reset_config();
    set_byte(0x34U, 0x50U);
    set_byte(0x50U, 0x05U);
    set_byte(0x51U, 0x00U);
    set_word(0x52U, 0x0000U); /* 32-bit, no per-vector mask. */
    assert(pci_enable_msi(&device, 0x60U, 0xFEU));
    assert(pci_read_config32(&device, 0x54U) == 0xFEEFE000U);
    assert(pci_read_config16(&device, 0x58U) == 0x4060U);
    assert((pci_read_config16(&device, 0x52U) & 1U) != 0U);

    reset_config();
    set_byte(0x34U, 0x50U);
    set_byte(0x50U, 0x05U);
    set_byte(0x51U, 0x70U);
    set_word(0x52U, 0x0080U); /* 64-bit, no mask. */
    set_byte(0x70U, 0x11U);
    set_byte(0x71U, 0x00U);
    set_word(0x72U, 0x8000U); /* MSI-X enabled: do not disturb either mode. */
    assert(!pci_enable_msi(&device, 0x61U, 1U));
    assert(pci_read_config16(&device, 0x52U) == 0x0080U);

    assert(!pci_enable_msi(&device, 0x61U, 255U));
    assert(!pci_enable_msi(&device, 0x61U, 256U));
    assert(!pci_enable_msi(&device, 0x3FU, 1U));
    assert(!pci_enable_msi(&device, 0x80U, 1U));
    assert(!pci_enable_msi(&device, 0xE0U, 1U));
    assert(!pci_enable_msi(&device, 0xFFU, 1U));
    assert(!pci_enable_msi(NULL, 0x61U, 1U));
    assert(!pci_disable_msi(NULL));

    /* A 64-bit MSI capability near the end of conventional config space
     * cannot fit its address/data fields and must not be partially enabled. */
    reset_config();
    set_byte(0x34U, 0xF4U);
    set_byte(0xF4U, 0x05U);
    set_byte(0xF5U, 0x00U);
    set_word(0xF6U, 0x0080U);
    assert(!pci_enable_msi(&device, 0x62U, 1U));
    assert(pci_read_config16(&device, 0xF6U) == 0x0080U);

    return 0;
}
