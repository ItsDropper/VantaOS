/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "nvme_completion.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

int main(void)
{
    nvme_completion_slot_state_t slots[8] = {
        { 101U, 1U, 0U }, { 102U, 1U, 0U },
        { 103U, 1U, 0U }, { 104U, 1U, 0U },
        { 105U, 1U, 0U }, { 106U, 1U, 0U },
        { 107U, 1U, 0U }, { 108U, 1U, 0U }
    };

    /* Device completion order is independent of submission/slot order. */
    const uint16_t completion_order[] = { 106U, 103U, 108U, 101U,
                                          105U, 102U, 107U, 104U };
    for (size_t i = 0U; i < sizeof(completion_order) /
                                  sizeof(completion_order[0]); ++i) {
        ptrdiff_t slot = nvme_completion_find_slot(
            slots, 8U, completion_order[i]);
        assert(slot >= 0);
        assert(slots[(size_t)slot].command_id == completion_order[i]);
        assert(!slots[(size_t)slot].completed);
        slots[(size_t)slot].completed = 1U;
    }

    /* A duplicate CQE cannot complete an already-retired slot a second time. */
    assert(nvme_completion_find_slot(slots, 8U, 106U) == -1);

    /* Inactive and unknown IDs are stale/corrupt, not valid completions. */
    slots[2].active = 0U;
    assert(nvme_completion_find_slot(slots, 8U, 103U) == -1);
    assert(nvme_completion_find_slot(slots, 8U, 0xFFFFU) == -1);

    /* Duplicate active command IDs are ambiguous and must fail closed. */
    slots[0] = (nvme_completion_slot_state_t){ 0x2222U, 1U, 0U };
    slots[1] = (nvme_completion_slot_state_t){ 0x2222U, 1U, 0U };
    assert(nvme_completion_find_slot(slots, 8U, 0x2222U) == -1);

    /* A single matching slot among inactive/completed entries remains valid. */
    slots[1].active = 0U;
    slots[0].completed = 0U;
    assert(nvme_completion_find_slot(slots, 8U, 0x2222U) == 0);

    assert(nvme_completion_find_slot(NULL, 8U, 1U) == -1);
    assert(nvme_completion_find_slot(slots, 0U, 1U) == -1);
    /* Submission batches must leave one SQ entry unused at every depth. */
    assert(nvme_submission_batch_limit(0U, 8U) == 0U);
    assert(nvme_submission_batch_limit(1U, 8U) == 0U);
    assert(nvme_submission_batch_limit(2U, 8U) == 1U);
    assert(nvme_submission_batch_limit(3U, 8U) == 2U);
    assert(nvme_submission_batch_limit(8U, 8U) == 7U);
    assert(nvme_submission_batch_limit(9U, 8U) == 8U);
    assert(nvme_submission_batch_limit(64U, 8U) == 8U);
    assert(nvme_submission_batch_limit(64U, 0U) == 0U);

    /* Phase is carried in bit zero and only matches the expected ring epoch. */
    assert(nvme_completion_phase_ready(0x0001U, 1U));
    assert(!nvme_completion_phase_ready(0x0001U, 0U));
    assert(nvme_completion_phase_ready(0x0002U, 0U));
    assert(!nvme_completion_phase_ready(0x0002U, 1U));

    /* A spurious phase observation must not consume or mutate a CQE. */
    nvme_completion_slot_state_t drain_slots[3] = {
        { 201U, 1U, 0U }, { 202U, 1U, 0U }, { 203U, 1U, 0U }
    };
    uint16_t drain_head = 2U;
    uint8_t drain_phase = 1U;
    ptrdiff_t drained_slot = -1;
    uint16_t drained_status = 0xFFFFU;
    assert(nvme_completion_consume(0U, 203U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_EMPTY);
    assert(drain_head == 2U && drain_phase == 1U);
    assert(!drain_slots[2].completed);

    /* Out-of-order CQEs consume their matching slots and wrap the phase. */
    assert(nvme_completion_consume(1U, 203U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_CONSUMED);
    assert(drained_slot == 2 && drained_status == 0U);
    assert(drain_head == 0U && drain_phase == 0U);
    assert(drain_slots[2].completed);

    /* Status is returned without hiding a completed command's error. */
    assert(nvme_completion_consume(2U, 201U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_CONSUMED);
    assert(drained_slot == 0 && drained_status == 1U);
    assert(drain_head == 1U && drain_phase == 0U);

    assert(nvme_completion_consume(0U, 202U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_CONSUMED);
    assert(drained_slot == 1 && drained_status == 0U);
    assert(drain_head == 2U && drain_phase == 0U);

    /* Duplicate and stale CQEs are corruption and leave the cursor untouched. */
    assert(nvme_completion_consume(0U, 203U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_INVALID);
    assert(nvme_completion_consume(0U, 999U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_INVALID);
    assert(drain_head == 2U && drain_phase == 0U);

    /* Malformed cursors and missing output storage fail before mutation. */
    drain_head = 3U;
    assert(nvme_completion_consume(0U, 202U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   &drained_slot, &drained_status) ==
           NVME_COMPLETION_DRAIN_INVALID);
    assert(drain_head == 3U && drain_phase == 0U);
    drain_head = 0U;
    assert(nvme_completion_consume(0U, 202U, drain_slots, 3U,
                                   &drain_head, &drain_phase, 3U,
                                   NULL, &drained_status) ==
           NVME_COMPLETION_DRAIN_INVALID);
    assert(drain_head == 0U && drain_phase == 0U);

    /* Consume an entire four-entry CQ twice, toggling phase at each wrap. */
    uint16_t head = 0U;
    uint8_t phase = 1U;
    for (unsigned epoch = 0U; epoch < 2U; ++epoch) {
        for (unsigned entry = 0U; entry < 4U; ++entry) {
            assert(head == entry);
            assert(phase == (uint8_t)(epoch == 0U ? 1U : 0U));
            assert(nvme_completion_advance(&head, &phase, 4U));
        }
        assert(head == 0U);
        assert(phase == (uint8_t)(epoch == 0U ? 0U : 1U));
    }
    assert(!nvme_completion_advance(NULL, &phase, 4U));
    assert(!nvme_completion_advance(&head, NULL, 4U));
    assert(!nvme_completion_advance(&head, &phase, 1U));
    head = 4U;
    assert(!nvme_completion_advance(&head, &phase, 4U));
    head = 0U;
    phase = 2U;
    assert(!nvme_completion_advance(&head, &phase, 4U));

    assert(nvme_completion_cursor_valid(0U, 1U, 2U));
    assert(nvme_completion_cursor_valid(63U, 0U, 64U));
    assert(!nvme_completion_cursor_valid(64U, 0U, 64U));
    assert(!nvme_completion_cursor_valid(0U, 2U, 64U));
    assert(!nvme_completion_cursor_valid(0U, 0U, 1U));

    return 0;
}
