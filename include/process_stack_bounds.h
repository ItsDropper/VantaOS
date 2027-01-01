/*
 * Copyright (c) 2027 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef PROCESS_STACK_BOUNDS_H
#define PROCESS_STACK_BOUNDS_H

#include <stdint.h>

/*
 * Validate the saved scheduler-frame extent before the caller reads fields.
 * stack_end is exclusive. The frame begins with the scheduler's alignment
 * word, followed by 15 saved GPRs, then RIP, CS and RFLAGS. A CPL3 return
 * frame additionally contains RSP and SS.
 *
 * This validates an already-saved frame, not stack growth while code is
 * executing. It is not a guard page or a substitute for stack-overflow
 * detection at the point of fault.
 */
static inline int process_stack_frame_bounds_valid(uintptr_t frame,
                                                    uintptr_t stack_base,
                                                    uintptr_t stack_end)
{
    const uintptr_t kernel_frame_bytes = 19U * sizeof(uint64_t);
    const uintptr_t user_frame_bytes = 21U * sizeof(uint64_t);

    if (frame == 0U || stack_base == 0U || stack_end <= stack_base ||
        (frame & (sizeof(uint64_t) - 1U)) != 0U ||
        frame < stack_base || frame > stack_end)
        return 0;

    const uintptr_t available = stack_end - frame;
    if (available < kernel_frame_bytes)
        return 0;

    const uint64_t* words = (const uint64_t*)frame;
    const uint64_t code_selector = words[17];

    if (code_selector == 0x08U)
        return 1;

    if (code_selector == 0x23U)
        return available >= user_frame_bytes;

    return 0;
}

#endif
