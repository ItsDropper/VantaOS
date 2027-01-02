# Kernel process wait queues

`process_wait_queue_t` provides a process-level blocking primitive for event-driven kernel waits. It stores one waiter bit per PID and validates each bit against the process table before waking it. The queue lock serializes the predicate check with waiter registration; process state transitions remain protected by the process-table lock.

## Initialization

Initialize a queue once, before publishing it to producers or consumers. The queue must remain allocated and initialized while any process can be waiting on it.

```c
static process_wait_queue_t event_waiters;

void subsystem_initialize(void)
{
    process_wait_queue_init(&event_waiters);
}
```

## Consumer pattern

The predicate must be atomic. Check it once before taking the queue lock to avoid unnecessary locking, then check it again while holding the queue lock. If it is still false, the locked sleep operation registers the current process and releases the queue lock before blocking.

```c
static volatile uint32_t event_ready;

void wait_for_event(void)
{
    while (__atomic_load_n(&event_ready, __ATOMIC_ACQUIRE) == 0U)
    {
        uint64_t flags = process_wait_queue_lock(&event_waiters);

        if (__atomic_load_n(&event_ready, __ATOMIC_ACQUIRE) != 0U)
        {
            process_wait_queue_unlock(&event_waiters, flags);
            break;
        }

        (void)process_wait_queue_sleep_locked(&event_waiters, flags);
    }
}
```

## Producer pattern

Publish the condition before waking. The release/acquire pair makes the event state visible to a consumer that observes it. Waking is safe whether the consumer has not yet queued, is currently registering, or is already asleep.

```c
void signal_event(void)
{
    __atomic_store_n(&event_ready, 1U, __ATOMIC_RELEASE);
    (void)process_wait_queue_wake_all(&event_waiters);
}
```

Use `process_wait_queue_wake_one()` when one waiter is sufficient. Use `process_wait_queue_wake_all()` for broadcast conditions. Both operations discard stale PID bits and issue reschedule requests after releasing the queue lock.

## Contract and limitations

- Ordinary wait-queue wake, semaphore, mutex, and event operations are process-context operations. They may take contended locks and perform scheduler/IPI work; do not call them from a device ISR.
- A device ISR may call `process_wait_queue_wake_one_deferred()` after publishing its atomic wait predicate with release ordering. This API performs one reservation compare/exchange plus at most eight stack-link compare/exchange attempts; it does not take a lock, scan CPU load, or send an IPI.
- A return value of one means the queue was linked or an already-linked request was coalesced. It does **not** mean a process has already been made runnable. Zero means no request was accepted (for example, another producer is still reserving the queue or bounded push contention was exhausted); the caller must retain a retry or polling fallback and must not drop the completion.
- CPU 0's scheduler-tick path drains at most 16 deferred queues per tick. The consumer then uses the ordinary queue-lock/process-table path to wake one waiter and perform CPU selection/IPI delivery.
- The wait-queue lock still serializes predicate checking with waiter registration. If the consumer reaches the queue before a waiter registers, that waiter must observe the already-published predicate while holding the same queue lock and must not sleep. If registration wins the race, the deferred consumer observes the registered waiter and wakes it.
- A queue submitted for deferred wake must remain allocated and initialized until the deferred consumer has drained it. Do not destroy or reinitialize a queue with `deferred_pending` set.
- `process_wait_queue_sleep_locked()` consumes the queue lock and its saved interrupt flags on every return path. Do not unlock the queue again afterward.
- The saved flags must indicate that maskable interrupts were enabled when the queue was locked; otherwise sleeping is rejected.
- The current process must be a normal running process, not the per-CPU idle task.
- Always loop and recheck the predicate after waking. Wakeups may be spurious or another consumer may win the event.
- The predicate must be atomic, and producers must publish it before calling a wake operation.
- A queue must not be destroyed or reinitialized while waiters may still reference it.
- This is a process wait primitive, not yet a general-purpose mutex, semaphore, or condition-variable implementation.

## Per-window GUI event waits

The GUI server keeps a stable process_wait_queue_t for each window slot outside
the reusable window records. A slot's wait queue is never cleared when its
window closes or is reused. Closing a window wakes its waiters so they can
revalidate the window ID and return -ENOENT.

The consumer uses a two-phase predicate check:

1. Poll the window event queue without holding the wait-queue lock.
2. Acquire that window's wait-queue lock.
3. Poll again while holding the wait-queue lock.
4. If still empty, call process_wait_queue_sleep_locked (or its timed form),
   which registers the process and releases the queue lock before blocking.

Event producers enqueue under the GUI lock, release that lock, and only then
wake the affected window's wait queue. This ordering avoids the GUI-lock /
wait-queue-lock inversion. The poll helper uses a raw GUI-lock release because
it can be called while the consumer holds the wait-queue lock.

Keyboard input is buffered outside the GUI event ring. The keyboard driver
increments an input generation when a character or special key is published;
the desktop input loop observes generation changes and wakes the focused
user window's wait queue. The waiting process then drains the keyboard buffer
through the normal GUI poll path.

The GUI ABI uses timeout zero for an indefinite wait. Finite timeouts use the
same monotonic timer tick domain as process timed waits and return zero when
the deadline expires. A successful event returns one; invalid or closed
windows return a negative errno.
