/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "vanta_uefi_options.h"

#include <stdio.h>
#include <string.h>

static int expect_ascii(const char* text, int expected)
{
    uint16_t options[128];
    size_t length = strlen(text);
    if (length > sizeof(options) / sizeof(options[0]))
        return 0;

    for (size_t i = 0; i < length; ++i)
        options[i] = (uint16_t)(unsigned char)text[i];

    int actual = vanta_uefi_recovery_requested(
        options, (uint32_t)(length * sizeof(options[0])));
    return actual == expected;
}

int main(void)
{
    static const uint16_t exact[] = {
        'r', 'e', 'c', 'o', 'v', 'e', 'r', 'y', '=', '1'
    };

    if (vanta_uefi_recovery_requested(NULL, sizeof(exact)) ||
        vanta_uefi_recovery_requested(exact, 0U) ||
        !vanta_uefi_recovery_requested(exact, sizeof(exact)) ||
        !expect_ascii("quiet recovery=1 loglevel=3", 1) ||
        !expect_ascii("recovery=1 ", 1) ||
        !expect_ascii("\trecovery=1\r\n", 1) ||
        !expect_ascii("notrecovery=1", 0) ||
        !expect_ascii("recovery=10", 0) ||
        !expect_ascii("xrecovery=1", 0) ||
        !expect_ascii("recovery=1x", 0) ||
        !expect_ascii("RECOVERY=1", 0) ||
        !expect_ascii("foo=recovery=1", 0) ||
        !expect_ascii("quiet splash", 0))
    {
        fprintf(stderr, "UEFI load-option recovery parser regression\n");
        return 1;
    }

    /* A trailing odd byte must not be interpreted as another UTF-16 unit. */
    if (!vanta_uefi_recovery_requested(exact, sizeof(exact) + 1U))
    {
        fprintf(stderr, "UEFI load-option parser mishandled odd byte size\n");
        return 1;
    }

    puts("UEFI load-option recovery parser: PASS");
    return 0;
}
