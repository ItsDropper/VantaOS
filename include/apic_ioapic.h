/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#ifndef APIC_IOAPIC_H
#define APIC_IOAPIC_H

#include <stdint.h>

#define APIC_IOAPIC_MAX_REDIRECTION_INDEX 119U
#define APIC_IOAPIC_REG_REDIR 0x10U
#define APIC_IOAPIC_REDIR_MASK (1U << 16U)

typedef struct
{
    void* context;
    uint32_t (*read)(void* context, uint8_t reg);
    void (*write)(void* context, uint8_t reg, uint32_t value);
} apic_ioapic_register_io_t;

int apic_ioapic_decode_max_redirection(uint32_t version_register,
                                         uint32_t* maximum_redirection);
int apic_ioapic_mask_all(const apic_ioapic_register_io_t* io,
                         uint32_t maximum_redirection);

#endif
