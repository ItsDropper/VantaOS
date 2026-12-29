/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */
#include "device_irq.h"

#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#define TEST_DISPATCH_CLOSING 0x80000000U
#define TEST_DISPATCH_COUNT   0x7FFFFFFFU
#define BLOCKING_DISPATCHERS  4U

static unsigned gate_count;
static unsigned eoi_count;
static unsigned callback_count;
static uint8_t callback_vector;
static void *callback_context;
static int apic_enabled = 1;
static volatile uint32_t blocking_handler_entered;
static volatile uint32_t allow_blocking_handler_exit;
static volatile uint32_t release_done;
static void dummy_stub(void) {}
void (*device_irq_stub_table[DEVICE_IRQ_VECTOR_COUNT])(void);

extern uint32_t device_irq_test_dispatch_state(uint8_t vector);

void idt_set_gate(int number, uint64_t base, uint16_t selector, uint8_t flags)
{
    assert(number >= (int)DEVICE_IRQ_VECTOR_FIRST &&
           number <= (int)DEVICE_IRQ_VECTOR_LAST);
    assert(base != 0U && selector == 0x08U && flags == 0x8EU);
    ++gate_count;
}

int apic_is_enabled(void) { return apic_enabled; }
void apic_send_eoi(void) { __atomic_add_fetch(&eoi_count, 1U, __ATOMIC_RELAXED); }

static void test_handler(uint8_t vector, void *context)
{
    __atomic_add_fetch(&callback_count, 1U, __ATOMIC_RELAXED);
    callback_vector = vector;
    callback_context = context;
}

static void blocking_handler(uint8_t vector, void *context)
{
    (void)vector;
    (void)context;
    __atomic_add_fetch(&blocking_handler_entered, 1U, __ATOMIC_RELEASE);
    while (__atomic_load_n(&allow_blocking_handler_exit, __ATOMIC_ACQUIRE) == 0U)
        __asm__ volatile ("pause" ::: "memory");
}

static void *dispatch_thread(void *argument)
{
    device_irq_dispatch((uint64_t)(uintptr_t)argument);
    return 0;
}

static void *release_thread(void *argument)
{
    uint8_t vector = (uint8_t)(uintptr_t)argument;
    assert(device_irq_vector_release(vector));
    __atomic_store_n(&release_done, 1U, __ATOMIC_RELEASE);
    return 0;
}

int main(void)
{
    uint8_t vectors[DEVICE_IRQ_VECTOR_COUNT] = {0};
    size_t claimed = 0U;
    int context = 42;

    for (size_t i = 0; i < DEVICE_IRQ_VECTOR_COUNT; ++i)
        device_irq_stub_table[i] = dummy_stub;

    assert(!device_irq_vector_claim(&vectors[0]));
    assert(device_irq_initialize());
    assert(!device_irq_initialize());
    assert(gate_count == DEVICE_IRQ_VECTOR_COUNT - 1U);
    apic_enabled = 0;
    assert(!device_irq_vector_claim(&vectors[0]));
    apic_enabled = 1;

    assert(!device_irq_vector_register(0x40U, test_handler, &context));
    assert(!device_irq_vector_release(0x80U));

    while (claimed < DEVICE_IRQ_VECTOR_COUNT) {
        uint8_t vector = 0U;
        if (!device_irq_vector_claim(&vector))
            break;
        assert(vector >= DEVICE_IRQ_VECTOR_FIRST &&
               vector <= DEVICE_IRQ_VECTOR_LAST);
        assert(vector != DEVICE_IRQ_VECTOR_RESERVED);
        for (size_t i = 0; i < claimed; ++i)
            assert(vectors[i] != vector);
        vectors[claimed++] = vector;
    }
    assert(claimed == DEVICE_IRQ_VECTOR_COUNT - 1U);
    assert(!device_irq_vector_claim(&(uint8_t){0}));

    uint8_t test_vector = vectors[0];
    assert(device_irq_vector_register(test_vector, test_handler, &context));
    assert(!device_irq_vector_register(test_vector, test_handler, &context));
    device_irq_dispatch(test_vector);
    assert(callback_count == 1U && callback_vector == test_vector);
    assert(callback_context == &context && eoi_count == 1U);

    assert(device_irq_vector_release(test_vector));
    assert(!device_irq_vector_release(test_vector));
    device_irq_dispatch(test_vector);
    assert(callback_count == 1U && eoi_count == 2U);

    /*
     * Admit several callbacks concurrently, then close the vector while all
     * callbacks are still executing. Release must wait for every admitted
     * callback, not merely the first one, and must reject later deliveries.
     */
    assert(device_irq_vector_claim(&test_vector));
    assert(test_vector == vectors[0]);
    assert(device_irq_vector_register(test_vector, blocking_handler, 0));
    pthread_t dispatchers[BLOCKING_DISPATCHERS];
    pthread_t releaser;
    for (size_t i = 0U; i < BLOCKING_DISPATCHERS; ++i) {
        assert(pthread_create(&dispatchers[i], 0, dispatch_thread,
                              (void *)(uintptr_t)test_vector) == 0);
    }

    uint32_t spins = 0U;
    while (__atomic_load_n(&blocking_handler_entered, __ATOMIC_ACQUIRE) !=
               BLOCKING_DISPATCHERS &&
           spins++ < 100000000U)
        __asm__ volatile ("pause" ::: "memory");
    assert(__atomic_load_n(&blocking_handler_entered, __ATOMIC_ACQUIRE) ==
           BLOCKING_DISPATCHERS);

    assert(pthread_create(&releaser, 0, release_thread,
                          (void *)(uintptr_t)test_vector) == 0);
    uint32_t state = 0U;
    spins = 0U;
    while ((state & TEST_DISPATCH_CLOSING) == 0U &&
           spins++ < 100000000U) {
        state = device_irq_test_dispatch_state(test_vector);
        __asm__ volatile ("pause" ::: "memory");
    }
    assert((state & TEST_DISPATCH_CLOSING) != 0U);
    assert((state & TEST_DISPATCH_COUNT) == BLOCKING_DISPATCHERS);
    assert(__atomic_load_n(&release_done, __ATOMIC_ACQUIRE) == 0U);

    /* A delivery after closure must not enter the retiring handler. */
    device_irq_dispatch(test_vector);
    assert(callback_count == 1U && eoi_count == 3U);
    assert(__atomic_load_n(&blocking_handler_entered, __ATOMIC_ACQUIRE) ==
           BLOCKING_DISPATCHERS);

    __atomic_store_n(&allow_blocking_handler_exit, 1U, __ATOMIC_RELEASE);
    for (size_t i = 0U; i < BLOCKING_DISPATCHERS; ++i)
        assert(pthread_join(dispatchers[i], 0) == 0);
    assert(pthread_join(releaser, 0) == 0);
    assert(__atomic_load_n(&release_done, __ATOMIC_ACQUIRE) == 1U);
    assert(device_irq_test_dispatch_state(test_vector) == 0U);
    assert(eoi_count == 3U + BLOCKING_DISPATCHERS);

    device_irq_dispatch(test_vector);
    assert(callback_count == 1U &&
           eoi_count == 4U + BLOCKING_DISPATCHERS);

    for (size_t i = 1; i < claimed; ++i)
        assert(device_irq_vector_release(vectors[i]));
    assert(device_irq_vector_claim(&(uint8_t){0}));
    return 0;
}
