/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "process.h"

#include <stdint.h>

#define PROCESS_DEFERRED_WAKE_BUDGET 16U
#define PROCESS_DEFERRED_WAKE_RESERVED 1U
#define PROCESS_DEFERRED_WAKE_QUEUED   2U
#define PROCESS_DEFERRED_WAKE_PUSH_RETRIES 8U

/*
 * Device ISRs push stable wait-queue objects onto this MPSC stack. Only CPU 0
 * consumes it from scheduler_tick(), so the detached backlog is single-owner.
 */
static process_wait_queue_t *deferred_wake_head;
static process_wait_queue_t *deferred_wake_backlog;

int process_wait_queue_wake_one_deferred(process_wait_queue_t *queue)
{
    if (!queue)
        return 0;

    uint32_t expected = 0U;
    if (!__atomic_compare_exchange_n(&queue->deferred_pending, &expected,
                                     PROCESS_DEFERRED_WAKE_RESERVED, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
    {
        /* Only a fully linked entry may be coalesced. */
        return expected == PROCESS_DEFERRED_WAKE_QUEUED;
    }

    for (uint32_t attempt = 0U; attempt < PROCESS_DEFERRED_WAKE_PUSH_RETRIES;
         attempt++)
    {
        process_wait_queue_t *head = __atomic_load_n(
            &deferred_wake_head, __ATOMIC_RELAXED);
        __atomic_store_n(&queue->deferred_next, head, __ATOMIC_RELAXED);
        if (__atomic_compare_exchange_n(&deferred_wake_head, &head, queue, 0,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        {
            /*
             * The consumer may detach the node before this store. It leaves a
             * RESERVED node at the head of its private backlog until QUEUED
             * becomes visible, so it cannot consume a half-published entry.
             */
            __atomic_store_n(&queue->deferred_pending,
                             PROCESS_DEFERRED_WAKE_QUEUED, __ATOMIC_RELEASE);
            return 1;
        }
    }

    __atomic_store_n(&queue->deferred_next, (process_wait_queue_t*)0,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&queue->deferred_pending, 0U, __ATOMIC_RELEASE);
    return 0;
}

void process_wait_queue_drain_deferred(void)
{
    if (process_current_cpu_id() != 0U)
        return;

    for (uint32_t drained = 0U; drained < PROCESS_DEFERRED_WAKE_BUDGET;
         drained++)
    {
        if (!deferred_wake_backlog)
            deferred_wake_backlog = __atomic_exchange_n(
                &deferred_wake_head, (process_wait_queue_t*)0, __ATOMIC_ACQUIRE);
        if (!deferred_wake_backlog)
            return;

        process_wait_queue_t *queue = deferred_wake_backlog;
        uint32_t state = __atomic_load_n(&queue->deferred_pending,
                                         __ATOMIC_ACQUIRE);
        if (state == PROCESS_DEFERRED_WAKE_RESERVED)
            return;
        if (state != PROCESS_DEFERRED_WAKE_QUEUED)
            return;

        deferred_wake_backlog = __atomic_load_n(&queue->deferred_next,
                                                __ATOMIC_RELAXED);
        /*
         * Save the detached successor before reopening admission. A producer
         * may enqueue this same queue again after pending becomes zero, and
         * will then reuse deferred_next for the new stack entry.
         */
        __atomic_store_n(&queue->deferred_next, (process_wait_queue_t*)0,
                         __ATOMIC_RELAXED);
        __atomic_store_n(&queue->deferred_pending, 0U, __ATOMIC_RELEASE);
        (void)process_wait_queue_wake_one(queue);
    }
}
