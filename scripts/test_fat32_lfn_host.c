/*
 * Copyright (c) 2026 ItsDropper
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "fat32_lfn.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const unsigned offsets[13] = {
    1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30
};

static void make_entry(uint8_t entry[32], uint8_t sequence,
                       uint8_t checksum, const uint16_t chars[13])
{
    memset(entry, 0xFF, 32);
    entry[0] = sequence;
    entry[11] = 0x0F;
    entry[12] = 0;
    entry[13] = checksum;
    entry[26] = entry[27] = 0;
    for (unsigned i = 0; i < 13; ++i) {
        entry[offsets[i]] = (uint8_t)chars[i];
        entry[offsets[i] + 1] = (uint8_t)(chars[i] >> 8);
    }
}

static void ascii_chars(uint16_t out[13], const char *text, unsigned start)
{
    const size_t length = strlen(text);
    for (unsigned i = 0; i < 13; ++i) {
        size_t index = (size_t)start + i;
        out[i] = index < length ? (uint8_t)text[index] :
                 (index == length ? 0U : 0xFFFFU);
    }
}

int main(void)
{
    uint8_t short_entry[32] = {0};
    memcpy(short_entry, "VANTAOS TXT", 11);
    const uint8_t checksum = fat32_lfn_checksum(short_entry);
    assert(checksum == 234U);

    fat32_lfn_state_t state;
    uint8_t entry[32];
    uint16_t chars[13];
    char decoded[256];

    ascii_chars(chars, "VantaOS", 0);
    make_entry(entry, 0x41U, checksum, chars);
    fat32_lfn_reset(&state);
    assert(fat32_lfn_consume(entry, &state) == 1);
    assert(fat32_lfn_is_complete(&state));
    assert(fat32_lfn_decode(&state, decoded) == 1);
    assert(strcmp(decoded, "VantaOS") == 0);

    const char *long_name = "VantaOS-Long-Name.txt";
    uint16_t high[13], low[13];
    ascii_chars(high, long_name, 13);
    ascii_chars(low, long_name, 0);
    make_entry(entry, 0x42U, checksum, high);
    fat32_lfn_reset(&state);
    assert(fat32_lfn_consume(entry, &state) == 1);
    make_entry(entry, 0x01U, checksum, low);
    assert(fat32_lfn_consume(entry, &state) == 1);
    assert(fat32_lfn_is_complete(&state));
    assert(fat32_lfn_decode(&state, decoded) == 1);
    assert(strcmp(decoded, long_name) == 0);

    fat32_lfn_reset(&state);
    make_entry(entry, 0x01U, checksum, low);
    assert(fat32_lfn_consume(entry, &state) == 0);
    assert(!fat32_lfn_is_complete(&state));

    fat32_lfn_reset(&state);
    make_entry(entry, 0x42U, checksum, high);
    assert(fat32_lfn_consume(entry, &state) == 1);
    make_entry(entry, 0x01U, checksum, low);
    assert(fat32_lfn_consume(entry, &state) == 1);
    assert(fat32_lfn_consume(entry, &state) == 0);
    assert(!fat32_lfn_is_complete(&state));

    fat32_lfn_reset(&state);
    make_entry(entry, 0x55U, checksum, high); /* ordinal 21 */
    assert(fat32_lfn_consume(entry, &state) == 0);

    /* Reserved sequence bits 5 and 7 must be rejected. */
    fat32_lfn_reset(&state);
    make_entry(entry, 0x61U, checksum, chars);
    assert(fat32_lfn_consume(entry, &state) == 0);
    make_entry(entry, 0xC1U, checksum, chars);
    assert(fat32_lfn_consume(entry, &state) == 0);

    fat32_lfn_reset(&state);
    make_entry(entry, 0x41U, (uint8_t)(checksum ^ 0x80U), chars);
    assert(fat32_lfn_consume(entry, &state) == 1);
    assert(fat32_lfn_decode(&state, decoded) == 1);
    assert(strcmp(decoded, "VantaOS") == 0);
    make_entry(entry, 0x01U, checksum, chars);
    assert(fat32_lfn_consume(entry, &state) == 0);
    assert(!fat32_lfn_is_complete(&state));

    fat32_lfn_reset(&state);
    state.active = 1;
    state.total = 1;
    state.seen = 1;
    state.chars[0] = 0xD800U;
    state.chars[1] = 'x';
    assert(fat32_lfn_decode(&state, decoded) == 0);
    state.chars[0] = 0xDC00U;
    assert(fat32_lfn_decode(&state, decoded) == 0);

    /* Reject externally-created LFNs that cannot fit the 256-byte path ABI. */
    fat32_lfn_reset(&state);
    for (unsigned int i = 0U; i < 86U; ++i)
        state.chars[i] = 0x4E00U;
    state.chars[86] = 0U;
    assert(fat32_lfn_decode(&state, decoded) == 0);

    /* UTF-8 input must round-trip through the on-disk UTF-16 representation. */
    const char* unicode_name = "Åland_日本_😀.txt";
    uint16_t encoded[FAT32_LFN_CHARS];
    unsigned int encoded_length = 0U;
    assert(fat32_lfn_encode_utf8(unicode_name, encoded, &encoded_length));
    assert(encoded_length == 15U);
    fat32_lfn_state_t encoded_state;
    fat32_lfn_reset(&encoded_state);
    memcpy(encoded_state.chars, encoded, sizeof(encoded));
    assert(fat32_lfn_decode(&encoded_state, decoded));
    assert(strcmp(decoded, unicode_name) == 0);

    char maximum_name[257];
    memset(maximum_name, 'a', 255U);
    maximum_name[255] = 0;
    assert(fat32_lfn_encode_utf8(maximum_name, encoded, &encoded_length));
    assert(encoded_length == 255U && encoded[255] == 0U);
    maximum_name[255] = 'a';
    maximum_name[256] = 0;
    assert(!fat32_lfn_encode_utf8(maximum_name, encoded, &encoded_length));

    char too_many_utf8_bytes[257];
    for (unsigned int i = 0U; i < 128U; ++i)
    {
        too_many_utf8_bytes[i * 2U] = (char)0xC3U;
        too_many_utf8_bytes[i * 2U + 1U] = (char)0xA9U;
    }
    too_many_utf8_bytes[256] = 0;
    assert(!fat32_lfn_encode_utf8(too_many_utf8_bytes, encoded, &encoded_length));

    const char overlong[] = {(char)0xC0, (char)0xAF, 0};
    const char truncated_three[] = {(char)0xE2, (char)0x82, 0};
    const char truncated_four[] = {(char)0xF0, (char)0x9F, (char)0x98, 0};
    const char stray_continuation[] = {(char)0x80, 0};
    const char surrogate_scalar[] = {(char)0xED, (char)0xA0, (char)0x80, 0};
    const char too_large_scalar[] = {(char)0xF4, (char)0x90, (char)0x80, (char)0x80, 0};
    assert(!fat32_lfn_encode_utf8(overlong, encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8(truncated_three, encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8(truncated_four, encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8(stray_continuation, encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8(surrogate_scalar, encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8(too_large_scalar, encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8("bad/name", encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8("bad\\name", encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8("bad|name", encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8("trailing.", encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8("trailing ", encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8(".", encoded, &encoded_length));
    assert(!fat32_lfn_encode_utf8("..", encoded, &encoded_length));

    puts("FAT32 LFN host tests passed");
    return 0;
}
