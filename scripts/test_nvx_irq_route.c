/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "nvx_irq_route.h"
#include "ktrace.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

/* PCI_TEST exercises configuration logic without the kernel trace runtime. */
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
static uint32_t selected_address;
static unsigned eoi_count;
static unsigned callback_count;
static int map_fail;
static int unmap_fail;
static unsigned map_calls;
static unsigned unmap_calls;
static uint8_t callback_vector;
static void *callback_context;
static int apic_enabled = 1;
static uint32_t bsp_apic_id;
static void dummy_stub(void) {}
void (*device_irq_stub_table[DEVICE_IRQ_VECTOR_COUNT])(void);

int pci_test_ecam_read32(uint16_t segment, uint8_t bus, uint8_t slot,
                         uint8_t function, uint16_t offset,
                         uint32_t* value)
{
    (void)segment; (void)bus; (void)slot; (void)function; (void)offset;
    if (value) *value = 0xFFFFFFFFU;
    return 0;
}

int pci_test_ecam_write32(uint16_t segment, uint8_t bus, uint8_t slot,
                          uint8_t function, uint16_t offset,
                          uint32_t value)
{
    (void)segment;
    (void)bus;
    (void)slot;
    (void)function;
    if ((offset & 3U) != 0U || offset > 0xFCU)
        return 0;
    config_space[offset / 4U] = value;
    return 1;
}

void pci_test_outl(uint16_t port, uint32_t value)
{
    if (port == CONFIG_ADDRESS_PORT) { selected_address = value; return; }
    assert(port == CONFIG_DATA_PORT);
    config_space[(selected_address & 0xFCU) / 4U] = value;
}
uint32_t pci_test_inl(uint16_t port)
{
    assert(port == CONFIG_DATA_PORT);
    return config_space[(selected_address & 0xFCU) / 4U];
}
void idt_set_gate(int n, uint64_t b, uint16_t s, uint8_t f)
{
    assert(n >= 0 && b != 0U && s == 0x08U && f == 0x8EU);
}
int apic_is_enabled(void) { return apic_enabled; }
void apic_send_eoi(void) { ++eoi_count; }
uint32_t apic_get_bsp_id(void) { return bsp_apic_id; }
static uint32_t msix_table[8U * 4U];
void *mmio_map_region(uint64_t address, size_t length)
{
    assert(address == 0x80001000ULL);
    assert(length == sizeof(msix_table));
    ++map_calls;
    if (map_fail)
        return 0;
    memset(msix_table, 0, sizeof(msix_table));
    return msix_table;
}
int mmio_unmap_region(void *address, size_t length)
{
    assert(address == msix_table && length == sizeof(msix_table));
    ++unmap_calls;
    return !unmap_fail;
}

static void set_byte(uint8_t offset, uint8_t value)
{
    unsigned i = offset / 4U, shift = (offset & 3U) * 8U;
    config_space[i] = (config_space[i] & ~(0xFFU << shift)) |
                      ((uint32_t)value << shift);
}
static void set_word(uint8_t offset, uint16_t value)
{
    set_byte(offset, (uint8_t)value);
    set_byte((uint8_t)(offset + 1U), (uint8_t)(value >> 8U));
}
static void set_dword(uint8_t offset, uint32_t value)
{
    config_space[offset / 4U] = value;
}
static void prepare_pci(void)
{
    memset(config_space, 0, sizeof(config_space));
    config_space[1] = 0x00100000U;
    set_byte(0x34U, 0x50U);
    set_byte(0x50U, 0x05U);
    set_byte(0x51U, 0x60U);
    set_word(0x52U, (uint16_t)(1U << 7U)); /* 64-bit MSI */
    set_byte(0x60U, 0x11U);
    set_word(0x62U, 7U); /* Eight MSI-X vectors, disabled */
    set_dword(0x64U, 0x1000U);
    set_dword(0x68U, 0x2000U);
}
static void handler(uint8_t vector, void *context)
{
    ++callback_count;
    callback_vector = vector;
    callback_context = context;
}

int main(void)
{
    const struct pci_device device = {
        .bus = 0U, .slot = 1U, .function = 0U,
        .vendor_id = 0x10DEU, .device_id = 0x2503U
    };
    nvx_bar_resource_t bars[6] = {{0}};
    nvx_irq_route_t route = {0};
    int context = 7;

    for (size_t i = 0; i < DEVICE_IRQ_VECTOR_COUNT; ++i)
        device_irq_stub_table[i] = dummy_stub;
    assert(device_irq_initialize());
    bars[0].base = 0x80000000ULL;
    bars[0].size = 0x10000U;
    bars[0].size_known = 1U;
    prepare_pci();

    assert(nvx_irq_route_prepare(&device, bars, handler, &context, &route) ==
           NVX_IRQ_ROUTE_OK);
    assert(route.prepared && route.mode == NVX_IRQ_ROUTE_MSIX);
    assert(route.capabilities.msix.present && route.vector != 0x80U);
    assert(nvx_irq_route_prepare(&device, bars, handler, &context, &route) ==
           NVX_IRQ_ROUTE_INVALID_ARGUMENT);
    config_space[0x60U / 4U] |= (1U << 31U);
    assert(nvx_irq_route_enable(&route) ==
           NVX_IRQ_ROUTE_DEVICE_ALREADY_ENABLED);
    config_space[0x60U / 4U] &= ~(1U << 31U);

    /* The legacy MSI message address carries only an 8-bit APIC ID. */
    bsp_apic_id = 0x100U;
    assert(nvx_irq_route_enable(&route) ==
           NVX_IRQ_ROUTE_DESTINATION_UNSUPPORTED);
    assert(map_calls == 0U && route.table_mapping == 0U && !route.enabled);
    assert((config_space[0x62U / 4U] & 0xC0000000U) == 0U);
    bsp_apic_id = 255U; /* The largest representable destination is valid. */

    map_fail = 1;
    assert(nvx_irq_route_enable(&route) == NVX_IRQ_ROUTE_MAPPING_FAILED);
    assert(!route.enabled && route.table_mapping == 0);
    assert((config_space[0x60U / 4U] & 0xC0000000U) == 0U);
    map_fail = 0;

    assert(nvx_irq_route_enable(&route) == NVX_IRQ_ROUTE_OK);
    assert(route.enabled && msix_table[0] == 0xFEEFF000U);
    assert(msix_table[1] == 0U && msix_table[2] == route.vector);
    assert(msix_table[3] == 0U);
    assert((config_space[0x62U / 4U] & 0xC0000000U) == 0x80000000U);
    assert(nvx_irq_route_enable(&route) == NVX_IRQ_ROUTE_INVALID_ARGUMENT);
    device_irq_dispatch(route.vector);
    assert(callback_count == 1U && callback_vector == route.vector);
    assert(callback_context == &context && eoi_count == 1U);

    unmap_fail = 1;
    assert(nvx_irq_route_disable(&route) == NVX_IRQ_ROUTE_MAPPING_FAILED);
    assert(route.enabled && route.table_mapping != 0);
    unmap_fail = 0;
    assert(nvx_irq_route_disable(&route) == NVX_IRQ_ROUTE_OK);
    assert(!route.enabled && route.table_mapping == 0);
    assert((config_space[0x60U / 4U] & 0xC0000000U) == 0x40000000U);
    assert(map_calls == 2U && unmap_calls == 2U);
    assert(nvx_irq_route_release(&route) == NVX_IRQ_ROUTE_OK);
    assert(!route.prepared && route.mode == NVX_IRQ_ROUTE_NONE);
    assert(nvx_irq_route_release(&route) == NVX_IRQ_ROUTE_NOT_PREPARED);

    /* A device with no conventional MSI/MSI-X capability is not routed. */
    memset(config_space, 0, sizeof(config_space));
    assert(nvx_irq_route_prepare(&device, bars, handler, &context, &route) ==
           NVX_IRQ_ROUTE_UNSUPPORTED);
    assert(!route.prepared);

    /* MSI-only devices use a 64-bit address field and a single message. */
    prepare_pci();
    set_byte(0x34U, 0x50U);
    set_byte(0x51U, 0U);
    set_byte(0x60U, 0U);
    assert(nvx_irq_route_prepare(&device, bars, handler, &context, &route) ==
           NVX_IRQ_ROUTE_OK);
    assert(route.mode == NVX_IRQ_ROUTE_MSI);
    bsp_apic_id = 0x100U;
    assert(nvx_irq_route_enable(&route) ==
           NVX_IRQ_ROUTE_DESTINATION_UNSUPPORTED);
    assert((config_space[0x52U / 4U] & (1U << 16U)) == 0U);
    bsp_apic_id = 255U;
    assert(nvx_irq_route_enable(&route) == NVX_IRQ_ROUTE_OK);
    assert(config_space[0x54U / 4U] == 0xFEEFF000U);
    assert((config_space[0x50U / 4U] & (1U << 16U)) != 0U);
    assert(nvx_irq_route_disable(&route) == NVX_IRQ_ROUTE_OK);
    assert((config_space[0x50U / 4U] & (1U << 16U)) == 0U);
    assert(nvx_irq_route_release(&route) == NVX_IRQ_ROUTE_OK);

    bsp_apic_id = 0U;
    apic_enabled = 0;
    prepare_pci();
    assert(nvx_irq_route_prepare(&device, bars, handler, &context, &route) ==
           NVX_IRQ_ROUTE_VECTOR_UNAVAILABLE);
    assert(!route.prepared);
    return 0;
}
