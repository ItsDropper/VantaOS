/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#ifndef VANTA_NVME_COMPLETION_H
#define VANTA_NVME_COMPLETION_H

#include <stddef.h>
#include <stdint.h>

/*
 * Snapshot of the fields needed to associate a CQE with an outstanding I/O.
 * The caller owns synchronization and updates completed after consuming a CQE.
 */
typedef struct {
    uint16_t command_id;
    uint8_t active;
    uint8_t completed;
} nvme_completion_slot_state_t;

/*
 * Return the unique outstanding slot for command_id.
 *
 * A missing or ambiguous ID is corruption, not a completion to discard. The
 * caller must fail the queue rather than accidentally completing another I/O.
 * Already-completed slots are excluded so duplicate CQEs are rejected.
 */
static inline ptrdiff_t nvme_completion_find_slot(
    const nvme_completion_slot_state_t *slots, size_t count,
    uint16_t command_id)
{
    if (!slots || count > (size_t)PTRDIFF_MAX)
        return -1;

    ptrdiff_t found = -1;
    for (size_t i = 0U; i < count; ++i) {
        if (!slots[i].active || slots[i].completed ||
            slots[i].command_id != command_id)
            continue;
        if (found >= 0)
            return -1;
        found = (ptrdiff_t)i;
    }
    return found;
}

/*
 * Keep one submission-queue entry empty to distinguish full from empty.
 * The driver may have fewer software slots than the hardware ring allows.
 */
static inline size_t nvme_submission_batch_limit(uint16_t queue_depth,
                                                 size_t slot_count)
{
    if (queue_depth < 2U || slot_count == 0U)
        return 0U;
    size_t ring_capacity = (size_t)queue_depth - 1U;
    return slot_count < ring_capacity ? slot_count : ring_capacity;
}

/* Validate a queue cursor before using it as an array index. */
static inline int nvme_completion_cursor_valid(uint16_t head, uint8_t phase,
                                               uint16_t depth)
{
    return depth >= 2U && head < depth && phase <= 1U;
}

/* Completion phase is bit zero of the CQE status/phase field. */
static inline int nvme_completion_phase_ready(uint16_t status_phase,
                                               uint8_t expected_phase)
{
    return (status_phase & 1U) == (expected_phase & 1U);
}

/* Advance a consumed CQ slot and toggle phase exactly on ring wrap. */
static inline int nvme_completion_advance(uint16_t *head, uint8_t *phase,
                                          uint16_t depth)
{
    if (!head || !phase || depth < 2U || *head >= depth || *phase > 1U)
        return 0;
    ++(*head);
    if (*head == depth) {
        *head = 0U;
        *phase ^= 1U;
    }
    return 1;
}

#endif
