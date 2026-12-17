/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "apic_irq_flags.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void expect(uint16_t flags, int active_low, int level)
{
    apic_irq_flags_t decoded = { 0xFFU, 0xFFU };
    assert(apic_irq_flags_decode(flags, &decoded));
    assert(decoded.active_low == (uint8_t)active_low);
    assert(decoded.level_triggered == (uint8_t)level);
}

static void reject(uint16_t flags)
{
    apic_irq_flags_t decoded = { 0xFFU, 0xFFU };
    assert(!apic_irq_flags_decode(flags, &decoded));
    assert(decoded.active_low == 0U);
    assert(decoded.level_triggered == 0U);
}

int main(void)
{
    /* ACPI conforming defaults and explicit high/edge. */
    expect(0x0000U, 0, 0);
    expect(0x0005U, 0, 0);

    /* Active-low and/or level-triggered routes. */
    expect(0x0003U, 1, 0);
    expect(0x000CU, 0, 1);
    expect(0x000FU, 1, 1);

    /* Reserved polarity/trigger encodings and reserved upper bits. */
    reject(0x0002U);
    reject(0x0008U);
    reject(0x0010U);
    reject(0x8000U);
    assert(!apic_irq_flags_decode(0U, 0));

    puts("VANTAOS_APIC_IRQ_FLAGS_TEST_OK");
    return 0;
}
