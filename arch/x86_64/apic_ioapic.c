/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "apic_ioapic.h"

int apic_ioapic_decode_max_redirection(uint32_t version_register,
                                         uint32_t* maximum_redirection)
{
    if (maximum_redirection == 0)
        return 0;

    uint32_t maximum = (version_register >> 16U) & 0xFFU;
    if (maximum > APIC_IOAPIC_MAX_REDIRECTION_INDEX)
        return 0;

    *maximum_redirection = maximum;
    return 1;
}

int apic_ioapic_mask_all(const apic_ioapic_register_io_t* io,
                         uint32_t maximum_redirection)
{
    if (io == 0 || io->read == 0 || io->write == 0 ||
        maximum_redirection > APIC_IOAPIC_MAX_REDIRECTION_INDEX)
        return 0;

    for (uint32_t index = 0U; index <= maximum_redirection; ++index)
    {
        uint8_t low_register =
            (uint8_t)(APIC_IOAPIC_REG_REDIR + index * 2U);
        uint32_t low = io->read(io->context, low_register);
        io->write(io->context, low_register,
                  low | APIC_IOAPIC_REDIR_MASK);

        /*
         * Do not treat a posted or ignored MMIO write as proof that the
         * interrupt source is quiesced. The caller may enable PIC fallback
         * only after every redirection entry is observed masked.
         */
        uint32_t verified = io->read(io->context, low_register);
        if ((verified & APIC_IOAPIC_REDIR_MASK) == 0U)
            return 0;
    }
    return 1;
}
