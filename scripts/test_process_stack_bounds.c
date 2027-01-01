/*
 * Copyright (c) 2027 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "process_stack_bounds.h"

#include <assert.h>
#include <stdint.h>

int main(void)
{
    uint64_t storage[24] = {0};
    const uintptr_t base = (uintptr_t)&storage[0];

    /* A ring-0 scheduler frame needs exactly 19 qwords. */
    storage[17] = 0x08U;
    assert(process_stack_frame_bounds_valid(
        base, base, base + 19U * sizeof(uint64_t)));
    assert(!process_stack_frame_bounds_valid(
        base, base, base + 18U * sizeof(uint64_t)));
    assert(!process_stack_frame_bounds_valid(
        base + sizeof(uint64_t), base,
        base + 19U * sizeof(uint64_t)));
    assert(!process_stack_frame_bounds_valid(
        base - sizeof(uint64_t), base,
        base + 19U * sizeof(uint64_t)));

    /* A ring-3 frame includes the hardware-saved RSP and SS pair. */
    storage[17] = 0x23U;
    assert(process_stack_frame_bounds_valid(
        base, base, base + 21U * sizeof(uint64_t)));
    assert(!process_stack_frame_bounds_valid(
        base, base, base + 20U * sizeof(uint64_t)));

    /* Reject unknown privilege selectors and malformed stack ranges. */
    storage[17] = 0x10U;
    assert(!process_stack_frame_bounds_valid(
        base, base, base + 21U * sizeof(uint64_t)));
    assert(!process_stack_frame_bounds_valid(base, base, base));
    assert(!process_stack_frame_bounds_valid(base, base + 8U, base));
    assert(!process_stack_frame_bounds_valid(
        base + 1U, base, base + 21U * sizeof(uint64_t)));

    /* Near-UINTPTR_MAX arithmetic must fail without dereferencing the frame. */
    assert(!process_stack_frame_bounds_valid(
        UINTPTR_MAX - 7U, UINTPTR_MAX - 31U, UINTPTR_MAX));

    return 0;
}
