/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef PROCESS_H
#define PROCESS_H

#include <stdint.h>
#include <stddef.h>
#include "paging.h"
#include "spinlock.h"

#define PROCESS_MAX 128
#define PROCESS_NAME_MAX 31
#define PROCESS_STACK_SIZE 16384U
#define PROCESS_USER_MAX_ARGS 16U
#define PROCESS_USER_ARG_BYTES_MAX 512U
#define PROCESS_USER_MAX_PAGES 64U
#define PROCESS_FD_BASE 3
#define PROCESS_FD_COUNT 8U
#define PROCESS_USER_PAGE_WRITE 0x01U
#define PROCESS_USER_PAGE_EXEC  0x02U
#define PROCESS_CPU_UNOWNED UINT32_MAX
#define PROCESS_CPU_ANY PROCESS_CPU_UNOWNED

#define PROCESS_PRIORITY_IDLE   0U
#define PROCESS_PRIORITY_LOW    1U
#define PROCESS_PRIORITY_NORMAL 2U
#define PROCESS_PRIORITY_HIGH   3U
#define PROCESS_PRIORITY_MAX    PROCESS_PRIORITY_HIGH

typedef void (*process_entry_t)(void);
typedef struct process_wait_queue process_wait_queue_t;

typedef enum
{
    PROCESS_UNUSED = 0,
    PROCESS_READY,
    PROCESS_RUNNING,
    PROCESS_SLEEPING,
    PROCESS_TERMINATED,
    PROCESS_ZOMBIE,
    PROCESS_REAPING
} process_state_t;

typedef struct process_context
{
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rsi, rdi, rbp, rdx, rcx, rbx, rax;
    uint64_t rsp, rip, rflags, cs, ss;
} process_context_t;

typedef struct process_user_page
{
    uintptr_t virtual_address;
    void* physical_frame;
    uint32_t flags;
} process_user_page_t;

typedef struct
{
    uint32_t pid;
    uint32_t parent_pid;
    /* PROCESS_CPU_UNOWNED unless this process is executing on a CPU. */
    uint32_t owner_cpu;
    uint32_t affinity_cpu;
    process_state_t state;
    /* Scheduling weight: larger values receive longer round-robin quanta. */
    uint32_t priority;
    /* Monotonic accounting, reset only when this PID slot is reused. */
    uint64_t runtime_ticks;
    uint64_t context_switches;
    /* Absolute PIT tick deadline; zero means not sleeping on a timer. */
    uint64_t sleep_deadline_ticks;
    process_wait_queue_t* wait_queue;
    int32_t exit_status;
    char name[PROCESS_NAME_MAX + 1];
    uint64_t stack_pointer;
    process_entry_t entry;
    void* kernel_stack;
    paging_address_space_t* address_space;
    process_context_t context;
    /* User-image ownership; frames are reclaimed only after leaving its CR3. */
    uint32_t is_user;
    uint32_t user_page_count;
    uintptr_t user_entry;
    uintptr_t user_stack_base;
    uintptr_t user_stack_top;
    uint64_t user_image_size;
    process_user_page_t user_pages[PROCESS_USER_MAX_PAGES];
    int32_t file_descriptors[PROCESS_FD_COUNT];
} process_t;

typedef struct process_wait_queue
{
    spinlock_t lock;
    /* One bit per PID; stale bits are validated against process.wait_queue. */
    uint32_t waiters[(PROCESS_MAX + 31U) / 32U];
    /* Intrusive MPSC deferred-wake node; pending prevents duplicate insertion. */
    struct process_wait_queue *deferred_next;
    volatile uint32_t deferred_pending;
} process_wait_queue_t;

void process_initialize(void);
int process_is_initialized(void);
int process_create_kernel(const char* name, uint32_t parent_pid, process_entry_t entry);
/* Copies a single-page flat x86-64 image into an isolated ring-3 process. */
int process_create_user(const char* name, uint32_t parent_pid,
                        const void* image, size_t image_size);
/* Extra user regions reserved before a flat image is published. */
typedef struct process_vm_region_spec
{
    uintptr_t start;
    size_t length;
    uint32_t prot;  /* VM_PROT_* */
    uint32_t type;  /* VM_REGION_ANON or VM_REGION_GUARD */
} process_vm_region_spec_t;
/* Flat image plus additional demand-zero (anon) or guard regions. */
int process_create_user_with_regions(const char* name, uint32_t parent_pid,
                                     const void* image, size_t image_size,
                                     const process_vm_region_spec_t* extra,
                                     uint32_t extra_count);
/* Load a validated static ELF64 executable into a private address space. */
int process_create_user_elf(const char* name, uint32_t parent_pid,
                            const void* image, size_t image_size);
int process_create_user_elf_args(const char* name, uint32_t parent_pid,
                                 const void* image, size_t image_size,
                                 uint32_t argc, const char* const argv[]);
/* Load a read-only ELF64 file from the VFS and publish it as a child. */
int process_spawn_user_elf_file(const char* path, uint32_t parent_pid,
                                uint32_t argc, const char* const argv[]);
int process_create_kernel_any(const char* name, uint32_t parent_pid,
                              process_entry_t entry);
int process_create_kernel_on_cpu(const char* name, uint32_t parent_pid,
                                  process_entry_t entry, uint32_t cpu_id);
int process_set_affinity(uint32_t pid, uint32_t cpu_id);
int process_set_priority(uint32_t pid, uint32_t priority);
int process_get_priority(uint32_t pid, uint32_t* priority_out);
/* Read scheduler accounting from one lock-consistent process snapshot. */
int process_get_runtime_stats(uint32_t pid, uint64_t* runtime_ticks_out,
                              uint64_t* context_switches_out);
/* Account one timer tick for the currently executing process. */
void process_account_runtime_tick(uint32_t pid);
int process_create_idle_for_cpu(uint32_t cpu_id, const char* name,
                                process_entry_t entry);
int process_attach_current(const char* name, uint32_t parent_pid);
int process_set_running(uint32_t pid);
int process_mark_ready(uint32_t pid);
int process_wake(uint32_t pid);
/* Atomically blocks the current process until an absolute monotonic tick. */
int process_sleep_current_until(uint64_t deadline_ticks);
/* Called from the timer interrupt; wakes all expired timed sleepers. */
void process_wake_expired(uint64_t now_ticks);
/*
 * Lock the queue while checking an atomic wait predicate. The locked sleep
 * operation registers the current task and releases the queue before blocking.
 */
void process_wait_queue_init(process_wait_queue_t* queue);
uint64_t process_wait_queue_lock(process_wait_queue_t* queue);
void process_wait_queue_unlock(process_wait_queue_t* queue,
                               uint64_t interrupt_flags);
int process_wait_queue_sleep_locked(process_wait_queue_t* queue,
                                    uint64_t interrupt_flags);
/* Like sleep_locked, but expires at an absolute PIT tick deadline. */
int process_wait_queue_sleep_until_locked(process_wait_queue_t* queue,
                                          uint64_t interrupt_flags,
                                          uint64_t deadline_ticks);
uint32_t process_wait_queue_wake_one(process_wait_queue_t* queue);
uint32_t process_wait_queue_wake_all(process_wait_queue_t* queue);
/*
 * IRQ-safe publication only. Publish the atomic predicate first. One means
 * enqueued or coalesced, not delivered. Zero means no entry was accepted;
 * retain a polling/retry path rather than dropping the wake. The queue must
 * remain alive until the scheduler drains deferred wakes.
 */
int process_wait_queue_wake_one_deferred(process_wait_queue_t* queue);
/* CPU 0 scheduler-tick consumer; drains a bounded batch. */
void process_wait_queue_drain_deferred(void);
int process_terminate(uint32_t pid);
void process_block_current(void);
void process_terminate_current(void);
void process_terminate_current_with_status(int32_t exit_status);
/* Atomically validates and terminates the current user task from an exception. */
/* Blocking form for ring-3 faults (no kernel locks held by the caller). */
int process_terminate_current_user_with_status(
    paging_address_space_t* expected_address_space, int32_t exit_status);
int process_terminate_current_user_try_with_status(
    paging_address_space_t* expected_address_space, int32_t exit_status);
/* Non-blocking termination for exception paths; failure must fail closed. */
int process_terminate_current_try_with_status(int32_t exit_status);
/* Returns child PID when reaped, 0 when the parent was put to sleep, -1 if not a child. */
int process_wait_child(uint32_t parent_pid, uint32_t child_pid,
                       int32_t* exit_status_out);
void process_save_stack(uint32_t pid, uint64_t stack_pointer);
uint64_t process_get_stack(uint32_t pid);
int process_stack_is_valid(uint32_t pid);
int process_switch_to(uint32_t pid);
/* Atomically releases current_pid and claims a READY process for cpu_id. */
int process_claim_for_cpu(uint32_t next_pid, uint32_t current_pid,
                          uint32_t cpu_id);
/* Collect an ordered runnable snapshot under one process-table lock. */
size_t process_collect_ready(uint32_t cursor, uint32_t current_pid,
                             uint32_t cpu_id, uint32_t idle_pid,
                             uint32_t* candidates, size_t capacity);
/* Claims a process and returns its validated context under the same lock. */
int process_claim_for_cpu_context(uint32_t next_pid, uint32_t current_pid,
                                  uint32_t cpu_id, uint64_t* stack_pointer_out,
                                  paging_address_space_t** address_space_out);
/* Scheduler transition APIs; finish must run after switching off the old stack. */
int process_prepare_context_switch(uint32_t next_pid, uint32_t current_pid,
                                   uint32_t cpu_id, uint64_t* next_stack_out,
                                   paging_address_space_t** next_address_space_out);
int process_finish_context_switch(uint32_t outgoing_pid, uint32_t cpu_id);
int process_reap(uint32_t pid);
int process_fd_install(uint32_t pid, int vfs_handle);
int process_fd_get(uint32_t pid, int descriptor);
int process_fd_remove(uint32_t pid, int descriptor, int* vfs_handle_out);
uint64_t process_schedule(uint64_t current_stack);
/* Copies a process record while holding the process-table lock. */
int process_snapshot(uint32_t pid, process_t* snapshot);
/* Non-blocking snapshot for exception/fault paths that must not deadlock. */
int process_snapshot_try(uint32_t pid, process_t* snapshot);
unsigned int process_count(void);
uint32_t process_current_pid(void);
uint32_t process_current_cpu_id(void);

/* Block until the scheduler has selected this sleeping process again. */
void process_block_until_running(uint32_t pid);

#endif
