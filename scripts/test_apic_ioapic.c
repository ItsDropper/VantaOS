/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "apic_ioapic.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct
{
    uint32_t registers[256];
    uint8_t writes[APIC_IOAPIC_MAX_REDIRECTION_INDEX + 1U];
    uint32_t write_count;
} fake_ioapic_t;

static uint32_t fake_read(void* context, uint8_t reg)
{
    fake_ioapic_t* fake = context;
    return fake->registers[reg];
}

static void fake_write(void* context, uint8_t reg, uint32_t value)
{
    fake_ioapic_t* fake = context;
    assert(fake->write_count < sizeof(fake->writes));
    fake->registers[reg] = value;
    fake->writes[fake->write_count++] = reg;
}

static void test_masks_all_and_preserves_configuration(void)
{
    fake_ioapic_t fake;
    memset(&fake, 0, sizeof(fake));

    for (uint32_t i = 0U; i <= 7U; ++i)
    {
        uint8_t low = (uint8_t)(APIC_IOAPIC_REG_REDIR + i * 2U);
        fake.registers[low] = 0xA500U | i;
        fake.registers[(uint8_t)(low + 1U)] = 0x5A000000U | i;
    }

    apic_ioapic_register_io_t io = {
        .context = &fake,
        .read = fake_read,
        .write = fake_write
    };
    assert(apic_ioapic_mask_all(&io, 7U));
    assert(fake.write_count == 8U);

    for (uint32_t i = 0U; i <= 7U; ++i)
    {
        uint8_t low = (uint8_t)(APIC_IOAPIC_REG_REDIR + i * 2U);
        assert(fake.registers[low] == (0xA500U | i | APIC_IOAPIC_REDIR_MASK));
        assert(fake.registers[(uint8_t)(low + 1U)] == (0x5A000000U | i));
        assert(fake.writes[i] == low);
    }
}

static void test_single_entry_and_full_register_range(void)
{
    fake_ioapic_t fake;
    memset(&fake, 0, sizeof(fake));
    apic_ioapic_register_io_t io = {
        .context = &fake,
        .read = fake_read,
        .write = fake_write
    };

    fake.registers[APIC_IOAPIC_REG_REDIR] = 0x1234U;
    assert(apic_ioapic_mask_all(&io, 0U));
    assert(fake.write_count == 1U);
    assert(fake.registers[APIC_IOAPIC_REG_REDIR] ==
           (0x1234U | APIC_IOAPIC_REDIR_MASK));

    memset(&fake, 0, sizeof(fake));
    assert(apic_ioapic_mask_all(&io, APIC_IOAPIC_MAX_REDIRECTION_INDEX));
    assert(fake.write_count == APIC_IOAPIC_MAX_REDIRECTION_INDEX + 1U);
    assert(fake.writes[0] == 0x10U);
    assert(fake.writes[fake.write_count - 1U] == 0xFEU);
}

static void test_decodes_version_register_bounds(void)
{
    uint32_t maximum = UINT32_MAX;
    assert(apic_ioapic_decode_max_redirection(119U << 16U, &maximum));
    assert(maximum == 119U);

    maximum = UINT32_MAX;
    assert(apic_ioapic_decode_max_redirection(0U, &maximum));
    assert(maximum == 0U);

    maximum = 42U;
    assert(!apic_ioapic_decode_max_redirection(120U << 16U, &maximum));
    assert(maximum == 42U);
    assert(!apic_ioapic_decode_max_redirection(255U << 16U, &maximum));
    assert(maximum == 42U);
    assert(!apic_ioapic_decode_max_redirection(0U, 0));
}

static void test_rejects_invalid_interfaces_and_indices_without_writes(void)
{
    fake_ioapic_t fake;
    memset(&fake, 0, sizeof(fake));
    apic_ioapic_register_io_t io = {
        .context = &fake,
        .read = fake_read,
        .write = fake_write
    };

    assert(!apic_ioapic_mask_all(0, 0U));
    assert(!apic_ioapic_mask_all(&io, 120U));
    io.read = 0;
    assert(!apic_ioapic_mask_all(&io, 0U));
    io.read = fake_read;
    io.write = 0;
    assert(!apic_ioapic_mask_all(&io, 0U));
    assert(fake.write_count == 0U);
}

int main(void)
{
    test_masks_all_and_preserves_configuration();
    test_single_entry_and_full_register_range();
    test_decodes_version_register_bounds();
    test_rejects_invalid_interfaces_and_indices_without_writes();
    puts("VANTAOS_APIC_IOAPIC_MASK_TEST_OK");
    return 0;
}
