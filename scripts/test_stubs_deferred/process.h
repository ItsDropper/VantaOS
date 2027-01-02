#ifndef VANTAOS_TEST_DEFERRED_PROCESS_H
#define VANTAOS_TEST_DEFERRED_PROCESS_H

#include <pthread.h>
#include <stdint.h>

typedef struct process_wait_queue
{
    pthread_mutex_t lock;
    uint32_t waiters;
    uint32_t wake_count;
    struct process_wait_queue *deferred_next;
    volatile uint32_t deferred_pending;
} process_wait_queue_t;

uint32_t process_current_cpu_id(void);
uint32_t process_wait_queue_wake_one(process_wait_queue_t *queue);
int process_wait_queue_wake_one_deferred(process_wait_queue_t *queue);
void process_wait_queue_drain_deferred(void);

#endif
