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
