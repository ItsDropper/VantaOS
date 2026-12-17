/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#ifndef APIC_IRQ_FLAGS_H
#define APIC_IRQ_FLAGS_H

#include <stdint.h>

typedef struct
{
    uint8_t active_low;
    uint8_t level_triggered;
} apic_irq_flags_t;

/*
 * Decode the ACPI MADT interrupt-source-override flags. Conforming defaults
 * are active-high and edge-triggered. Reserved encodings and reserved bits
 * are rejected so malformed firmware cannot silently alter IRQ routing.
 */
int apic_irq_flags_decode(uint16_t flags, apic_irq_flags_t* decoded);

#endif
