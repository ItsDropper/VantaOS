/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "process.h"

#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdint.h>

#define QUEUE_COUNT 24U
#define PRODUCER_COUNT 4U
#define PRODUCER_ITERATIONS 12000U
#define EXPECTED_DRAIN_BUDGET 16U

static volatile uint32_t current_cpu;
static volatile uint32_t wake_calls;
static process_wait_queue_t stress_queues[QUEUE_COUNT];

uint32_t process_current_cpu_id(void)
{
    return __atomic_load_n(&current_cpu, __ATOMIC_ACQUIRE);
}

uint32_t process_wait_queue_wake_one(process_wait_queue_t *queue)
{
    uint32_t woke = 0U;
    pthread_mutex_lock(&queue->lock);
    __atomic_add_fetch(&wake_calls, 1U, __ATOMIC_RELAXED);
    if (queue->waiters != 0U)
    {
        queue->waiters = 0U;
        queue->wake_count++;
        woke = 1U;
    }
    pthread_mutex_unlock(&queue->lock);
    return woke;
}

static void queue_init(process_wait_queue_t *queue)
{
    assert(pthread_mutex_init(&queue->lock, NULL) == 0);
    queue->waiters = 0U;
    queue->wake_count = 0U;
    queue->deferred_next = NULL;
    queue->deferred_pending = 0U;
}

typedef struct registration_race
{
    process_wait_queue_t *queue;
    volatile uint32_t predicate;
    volatile uint32_t checked;
    volatile uint32_t published;
} registration_race_t;

static void *registration_waiter(void *opaque)
{
    registration_race_t *race = opaque;
    pthread_mutex_lock(&race->queue->lock);
    if (__atomic_load_n(&race->predicate, __ATOMIC_ACQUIRE) == 0U)
    {
        __atomic_store_n(&race->checked, 1U, __ATOMIC_RELEASE);
        while (__atomic_load_n(&race->published, __ATOMIC_ACQUIRE) == 0U)
            sched_yield();
        race->queue->waiters = 1U;
    }
    pthread_mutex_unlock(&race->queue->lock);
    return NULL;
}

static void *registration_producer(void *opaque)
{
    registration_race_t *race = opaque;
    while (__atomic_load_n(&race->checked, __ATOMIC_ACQUIRE) == 0U)
        sched_yield();
    __atomic_store_n(&race->predicate, 1U, __ATOMIC_RELEASE);
    assert(process_wait_queue_wake_one_deferred(race->queue));
    __atomic_store_n(&race->published, 1U, __ATOMIC_RELEASE);
    return NULL;
}

static void *registration_consumer(void *opaque)
{
    registration_race_t *race = opaque;
    while (__atomic_load_n(&race->published, __ATOMIC_ACQUIRE) == 0U)
        sched_yield();
    process_wait_queue_drain_deferred();
    return NULL;
}

typedef struct producer_context
{
    process_wait_queue_t *queues;
    uint32_t producer_id;
    volatile uint32_t *done;
} producer_context_t;

static void *stress_producer(void *opaque)
{
    producer_context_t *context = opaque;
    for (uint32_t i = 0U; i < PRODUCER_ITERATIONS; i++)
    {
        uint32_t index = (i * 7U + context->producer_id) % QUEUE_COUNT;
        while (!process_wait_queue_wake_one_deferred(
                   &context->queues[index]))
            sched_yield();
    }
    __atomic_add_fetch(context->done, 1U, __ATOMIC_RELEASE);
    return NULL;
}

static int stress_has_pending(void)
{
    for (uint32_t i = 0U; i < QUEUE_COUNT; i++)
        if (__atomic_load_n(&stress_queues[i].deferred_pending,
                            __ATOMIC_ACQUIRE) != 0U)
            return 1;
    return 0;
}

static void *stress_consumer(void *opaque)
{
    volatile uint32_t *done = opaque;
    for (;;)
    {
        uint32_t before = __atomic_load_n(&wake_calls, __ATOMIC_RELAXED);
        process_wait_queue_drain_deferred();
        uint32_t after = __atomic_load_n(&wake_calls, __ATOMIC_RELAXED);
        assert(after - before <= EXPECTED_DRAIN_BUDGET);
        if (__atomic_load_n(done, __ATOMIC_ACQUIRE) == PRODUCER_COUNT &&
            !stress_has_pending())
            break;
        sched_yield();
    }
    return NULL;
}

static void test_bounded_batch(void)
{
    process_wait_queue_t queues[QUEUE_COUNT];
    for (uint32_t i = 0U; i < QUEUE_COUNT; i++)
    {
        queue_init(&queues[i]);
        assert(process_wait_queue_wake_one_deferred(&queues[i]));
    }

    uint32_t before = wake_calls;
    process_wait_queue_drain_deferred();
    assert(wake_calls - before == EXPECTED_DRAIN_BUDGET);
    uint32_t pending = 0U;
    for (uint32_t i = 0U; i < QUEUE_COUNT; i++)
        pending += queues[i].deferred_pending != 0U;
    assert(pending == QUEUE_COUNT - EXPECTED_DRAIN_BUDGET);

    before = wake_calls;
    process_wait_queue_drain_deferred();
    assert(wake_calls - before == QUEUE_COUNT - EXPECTED_DRAIN_BUDGET);
    for (uint32_t i = 0U; i < QUEUE_COUNT; i++)
    {
        assert(queues[i].deferred_pending == 0U);
        pthread_mutex_destroy(&queues[i].lock);
    }
}

int main(void)
{
    __atomic_store_n(&current_cpu, 0U, __ATOMIC_RELEASE);
    process_wait_queue_t queue;
    queue_init(&queue);
    assert(!process_wait_queue_wake_one_deferred(NULL));

    /* Non-BSP callers never drain; CPU 0 eventually consumes the request. */
    __atomic_store_n(&current_cpu, 1U, __ATOMIC_RELEASE);
    assert(process_wait_queue_wake_one_deferred(&queue));
    process_wait_queue_drain_deferred();
    assert(queue.deferred_pending == 1U);
    assert(wake_calls == 0U);
    __atomic_store_n(&current_cpu, 0U, __ATOMIC_RELEASE);
    process_wait_queue_drain_deferred();
    assert(queue.deferred_pending == 0U);
    assert(wake_calls == 1U);

    /* A producer must not coalesce a reservation that is not linked yet. */
    process_wait_queue_t reserved_queue;
    queue_init(&reserved_queue);
    reserved_queue.deferred_pending = 1U;
    assert(!process_wait_queue_wake_one_deferred(&reserved_queue));
    reserved_queue.deferred_pending = 0U;

    /* Repeated completions coalesce into one pending queue entry. */
    uint32_t before = wake_calls;
    for (uint32_t i = 0U; i < 128U; i++)
        assert(process_wait_queue_wake_one_deferred(&queue));
    assert(queue.deferred_pending == 1U);
    process_wait_queue_drain_deferred();
    assert(wake_calls - before == 1U);
    assert(queue.deferred_pending == 0U);

    /* Publication racing registration is serialized by the wait-queue lock. */
    process_wait_queue_t race_queue;
    queue_init(&race_queue);
    registration_race_t race = { &race_queue, 0U, 0U, 0U };
    pthread_t waiter, producer, consumer;
    assert(pthread_create(&waiter, NULL, registration_waiter, &race) == 0);
    assert(pthread_create(&producer, NULL, registration_producer, &race) == 0);
    assert(pthread_create(&consumer, NULL, registration_consumer, &race) == 0);
    assert(pthread_join(waiter, NULL) == 0);
    assert(pthread_join(producer, NULL) == 0);
    assert(pthread_join(consumer, NULL) == 0);
    assert(race_queue.wake_count == 1U);
    assert(race_queue.waiters == 0U);

    /* A consumer that drains first cannot lose the published predicate. */
    process_wait_queue_t early_queue;
    queue_init(&early_queue);
    volatile uint32_t early_predicate = 0U;
    __atomic_store_n(&early_predicate, 1U, __ATOMIC_RELEASE);
    assert(process_wait_queue_wake_one_deferred(&early_queue));
    process_wait_queue_drain_deferred();
    pthread_mutex_lock(&early_queue.lock);
    int should_sleep = __atomic_load_n(&early_predicate, __ATOMIC_ACQUIRE) == 0U;
    if (should_sleep)
        early_queue.waiters = 1U;
    pthread_mutex_unlock(&early_queue.lock);
    assert(!should_sleep);
    assert(early_queue.waiters == 0U);

    /* Concurrent producers and a bounded consumer exercise re-enqueue races. */
    for (uint32_t i = 0U; i < QUEUE_COUNT; i++)
        queue_init(&stress_queues[i]);
    volatile uint32_t done = 0U;
    pthread_t producers[PRODUCER_COUNT];
    producer_context_t contexts[PRODUCER_COUNT];
    for (uint32_t i = 0U; i < PRODUCER_COUNT; i++)
    {
        contexts[i].queues = stress_queues;
        contexts[i].producer_id = i;
        contexts[i].done = &done;
        assert(pthread_create(&producers[i], NULL, stress_producer,
                              &contexts[i]) == 0);
    }
    pthread_t drain_thread;
    assert(pthread_create(&drain_thread, NULL, stress_consumer,
                          (void*)&done) == 0);
    for (uint32_t i = 0U; i < PRODUCER_COUNT; i++)
        assert(pthread_join(producers[i], NULL) == 0);
    assert(pthread_join(drain_thread, NULL) == 0);
    for (uint32_t i = 0U; i < QUEUE_COUNT; i++)
    {
        assert(stress_queues[i].deferred_pending == 0U);
        pthread_mutex_destroy(&stress_queues[i].lock);
    }

    test_bounded_batch();
    pthread_mutex_destroy(&queue.lock);
    pthread_mutex_destroy(&reserved_queue.lock);
    pthread_mutex_destroy(&race_queue.lock);
    pthread_mutex_destroy(&early_queue.lock);
    puts("VANTAOS_DEFERRED_WAKE_OK");
    return 0;
}
