/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef VANTA_UEFI_OPTIONS_H
#define VANTA_UEFI_OPTIONS_H

#include <stdint.h>

/*
 * UEFI passes LoadOptions as a bounded UTF-16 buffer, not necessarily as a
 * NUL-terminated string. Only accept a complete, whitespace-delimited token.
 * The cap prevents a malformed firmware option buffer from causing an
 * unexpectedly long scan during early boot.
 */
#define VANTA_UEFI_LOAD_OPTIONS_MAX_BYTES 4096U

static inline int vanta_uefi_recovery_requested(
    const uint16_t* options, uint32_t options_size)
{
    static const uint16_t token[] = {
        'r', 'e', 'c', 'o', 'v', 'e', 'r', 'y', '=', '1'
    };

    if (!options)
        return 0;

    uint32_t units = options_size / (uint32_t)sizeof(uint16_t);
    const uint32_t max_units =
        VANTA_UEFI_LOAD_OPTIONS_MAX_BYTES / (uint32_t)sizeof(uint16_t);
    if (units > max_units)
        units = max_units;

    uint32_t cursor = 0U;
    while (cursor < units)
    {
        while (cursor < units &&
               (options[cursor] == (uint16_t)' ' ||
                options[cursor] == (uint16_t)'\t' ||
                options[cursor] == (uint16_t)'\r' ||
                options[cursor] == (uint16_t)'\n'))
            ++cursor;

        if (cursor == units || options[cursor] == 0U)
            break;

        const uint32_t start = cursor;
        while (cursor < units && options[cursor] != 0U &&
               options[cursor] != (uint16_t)' ' &&
               options[cursor] != (uint16_t)'\t' &&
               options[cursor] != (uint16_t)'\r' &&
               options[cursor] != (uint16_t)'\n')
            ++cursor;

        if (cursor - start == (uint32_t)(sizeof(token) / sizeof(token[0])))
        {
            uint32_t index = 0U;
            while (index < (uint32_t)(sizeof(token) / sizeof(token[0])) &&
                   options[start + index] == token[index])
                ++index;
            if (index == (uint32_t)(sizeof(token) / sizeof(token[0])))
                return 1;
        }

        if (cursor < units && options[cursor] == 0U)
            break;
    }

    return 0;
}

#endif
