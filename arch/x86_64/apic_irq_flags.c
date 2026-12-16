/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "apic_irq_flags.h"

int apic_irq_flags_decode(uint16_t flags, apic_irq_flags_t* decoded)
{
    if (decoded == 0)
        return 0;

    decoded->active_low = 0U;
    decoded->level_triggered = 0U;

    /* Bits 4-15 are reserved by the MADT interrupt-source-override format. */
    if ((flags & 0xFFF0U) != 0U)
        return 0;

    uint16_t polarity = flags & 3U;
    uint16_t trigger = (flags >> 2U) & 3U;

    /* Encoding 2 is reserved for both polarity and trigger mode. */
    if (polarity == 2U || trigger == 2U)
        return 0;

    /* 0 is conforming (ISA: high/edge); 1 is explicit high/edge. */
    decoded->active_low = polarity == 3U;
    decoded->level_triggered = trigger == 3U;
    return 1;
}
