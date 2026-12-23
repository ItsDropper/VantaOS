/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "interrupts.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

int main(void)
{
    struct exception_frame frame = {0};

    /* The C layout must remain identical to SAVE_ALL plus the CPU frame. */
    assert(offsetof(struct exception_frame, rax) == 0U);
    assert(offsetof(struct exception_frame, r15) == 112U);
    assert(offsetof(struct exception_frame, error_code) == 120U);
    assert(offsetof(struct exception_frame, rip) == 128U);
    assert(offsetof(struct exception_frame, cs) == 136U);
    assert(offsetof(struct exception_frame, rflags) == 144U);
    assert(offsetof(struct exception_frame, rsp) == 152U);
    assert(sizeof(frame) == 160U);

    /* CPL0 and CPL1/2 entries do not have a hardware-saved old RSP. */
    frame.cs = 0x08U;
    frame.rsp = 0xDEADBEEFU;
    assert(exception_frame_interrupted_rsp(&frame) ==
           (uintptr_t)&frame.rsp);

    frame.cs = 0x12U;
    assert(exception_frame_interrupted_rsp(&frame) ==
           (uintptr_t)&frame.rsp);

    /* A privilege transition does push the previous stack pointer. */
    frame.cs = 0x1BU;
    frame.rsp = 0x00007FFFFFFFE000ULL;
    assert(exception_frame_interrupted_rsp(&frame) ==
           (uintptr_t)0x00007FFFFFFFE000ULL);

    assert(exception_frame_interrupted_rsp(NULL) == 0U);
    return 0;
}
