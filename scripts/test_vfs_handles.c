/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

/*
 * Host regression test for the VFS open-file table.
 *
 * Several threads (standing in for CPUs running different user processes)
 * open and close files concurrently. A handle must belong to exactly one
 * opener at a time; if two openers are ever handed the same handle the test
 * fails. Single-threaded checks cover handle exhaustion, double close, and
 * position tracking.
 */

#include "vfs.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define THREADS 4
#define ITERATIONS 50000
#define MAX_HANDLES 32

static fs_node_t test_node;

int filesystem_is_initialized(void) { return 1; }
int filesystem_lookup(const char* path) { (void)path; return 1; }
const fs_node_t* filesystem_get_node(uint32_t id)
{
    return id == test_node.id ? &test_node : NULL;
}
int filesystem_list(uint32_t d, uint32_t* ids, unsigned int c)
{ (void)d; (void)ids; (void)c; return 0; }
int filesystem_read(uint32_t id, char* b, unsigned int c)
{ (void)id; (void)b; (void)c; return 0; }
static void io_gate_block_if_armed(int operation);

enum
{
    IO_GATE_NONE = 0,
    IO_GATE_READ = 1,
    IO_GATE_WRITE = 2
};

static pthread_mutex_t io_gate_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t io_gate_condition = PTHREAD_COND_INITIALIZER;
static int io_gate_operation;
static int io_gate_entered;
static int io_gate_release;
static uint32_t read_offsets[8];
static uint32_t write_offsets[8];
static atomic_int read_call_count;
static atomic_int write_call_count;

static void io_gate_block_if_armed(int operation);

int filesystem_read_range(uint32_t id, uint32_t offset, char* buffer,
                          uint32_t length)
{
    (void)id;
    if (offset >= test_node.size)
        return 0;
    uint32_t available = test_node.size - offset;
    uint32_t count = length < available ? length : available;
    int call = atomic_fetch_add(&read_call_count, 1);
    if (call < (int)(sizeof(read_offsets) / sizeof(read_offsets[0])))
        read_offsets[call] = offset;
    io_gate_block_if_armed(IO_GATE_READ);
    memset(buffer, 'x', count);
    return (int)count;
}
int filesystem_write_file_range(const char* p, uint32_t o, const char* d,
                                uint32_t l)
{
    (void)p;
    (void)d;
    int call = atomic_fetch_add(&write_call_count, 1);
    if (call < (int)(sizeof(write_offsets) / sizeof(write_offsets[0])))
        write_offsets[call] = o;
    io_gate_block_if_armed(IO_GATE_WRITE);
    return (int)l;
}
int filesystem_create_directory(const char* p) { (void)p; return 0; }
int filesystem_delete_path(const char* p) { (void)p; return 0; }
int filesystem_rename_path(const char* a, const char* b)
{ (void)a; (void)b; return 0; }
int filesystem_create_file(const char* p) { (void)p; return 0; }
int filesystem_write_file(const char* p, const char* d)
{ (void)p; (void)d; return 0; }
int filesystem_file_exists(const char* p) { (void)p; return 1; }
int filesystem_ensure_directory(const char* p) { (void)p; return 0; }
uint32_t filesystem_root(void) { return 0; }

static atomic_int owner[MAX_HANDLES];
static atomic_int duplicate_handles;
static atomic_int unexpected_failures;



static void io_gate_arm(int operation)
{
    assert(pthread_mutex_lock(&io_gate_mutex) == 0);
    assert(io_gate_operation == IO_GATE_NONE);
    io_gate_operation = operation;
    io_gate_entered = 0;
    io_gate_release = 0;
    assert(pthread_mutex_unlock(&io_gate_mutex) == 0);
}

static void io_gate_wait_until_entered(void)
{
    struct timespec deadline;
    assert(timespec_get(&deadline, TIME_UTC) == TIME_UTC);
    deadline.tv_sec += 5;

    assert(pthread_mutex_lock(&io_gate_mutex) == 0);
    while (!io_gate_entered)
    {
        int result = pthread_cond_timedwait(&io_gate_condition,
                                            &io_gate_mutex, &deadline);
        assert(result == 0);
    }
    assert(pthread_mutex_unlock(&io_gate_mutex) == 0);
}

static void io_gate_release_and_wait(void)
{
    assert(pthread_mutex_lock(&io_gate_mutex) == 0);
    io_gate_release = 1;
    assert(pthread_cond_broadcast(&io_gate_condition) == 0);
    while (io_gate_operation != IO_GATE_NONE)
        assert(pthread_cond_wait(&io_gate_condition, &io_gate_mutex) == 0);
    assert(pthread_mutex_unlock(&io_gate_mutex) == 0);
}

static void io_gate_block_if_armed(int operation)
{
    assert(pthread_mutex_lock(&io_gate_mutex) == 0);
    if (io_gate_operation == operation && !io_gate_entered)
    {
        io_gate_entered = 1;
        assert(pthread_cond_broadcast(&io_gate_condition) == 0);
        while (!io_gate_release)
            assert(pthread_cond_wait(&io_gate_condition,
                                    &io_gate_mutex) == 0);
        io_gate_operation = IO_GATE_NONE;
        assert(pthread_cond_broadcast(&io_gate_condition) == 0);
    }
    assert(pthread_mutex_unlock(&io_gate_mutex) == 0);
}

typedef struct
{
    int handle;
    int result;
    char buffer[4];
} io_thread_args_t;

static void* blocked_reader(void* opaque)
{
    io_thread_args_t* args = (io_thread_args_t*)opaque;
    args->result = vfs_read(args->handle, args->buffer, 1U);
    return NULL;
}

static void* blocked_writer(void* opaque)
{
    io_thread_args_t* args = (io_thread_args_t*)opaque;
    args->result = vfs_write(args->handle, "w", 1U);
    return NULL;
}

static void* opener(void* argument)
{
    const int id = (int)(intptr_t)argument + 1;

    for (int i = 0; i < ITERATIONS; i++)
    {
        int handle = vfs_open("/f", VFS_OPEN_READ);
        if (handle < 0)
        {
            /* At most THREADS handles are held; the table has 32 slots. */
            atomic_fetch_add(&unexpected_failures, 1);
            continue;
        }
        assert(handle < MAX_HANDLES);

        int expected = 0;
        if (!atomic_compare_exchange_strong(&owner[handle], &expected, id))
            atomic_fetch_add(&duplicate_handles, 1);

        /* Release our claim first so a legitimate reuse is never flagged. */
        if (expected == 0)
            atomic_store(&owner[handle], 0);
        assert(vfs_close(handle) == 0);
    }
    return NULL;
}

static void test_same_handle_io_and_close_lifetime(void)
{
    pthread_t thread;
    io_thread_args_t args;
    char buffer[4];

    atomic_store(&read_call_count, 0);
    memset(read_offsets, 0, sizeof(read_offsets));
    int read_handle = vfs_open("/f", VFS_OPEN_READ);
    assert(read_handle >= 0);
    args.handle = read_handle;
    args.result = -99;

    io_gate_arm(IO_GATE_READ);
    assert(pthread_create(&thread, NULL, blocked_reader, &args) == 0);
    io_gate_wait_until_entered();

    /*
     * A competing operation must not reuse the stale offset, and close must
     * not release the slot while the first read is still in the filesystem.
     */
    assert(vfs_read(read_handle, buffer, 1U) == -1);
    assert(vfs_close(read_handle) == -1);
    int other_handle = vfs_open("/f", VFS_OPEN_READ);
    assert(other_handle >= 0 && other_handle != read_handle);
    assert(vfs_close(other_handle) == 0);

    io_gate_release_and_wait();
    assert(pthread_join(thread, NULL) == 0);
    assert(args.result == 1);
    assert(read_offsets[0] == 0U);

    /* A sequential read observes the offset advanced by the first read. */
    assert(vfs_read(read_handle, buffer, 1U) == 1);
    assert(read_offsets[1] == 1U);
    assert(vfs_close(read_handle) == 0);

    /* Reusing the slot starts a new open-file description at offset zero. */
    int reopened = vfs_open("/f", VFS_OPEN_READ);
    assert(reopened == read_handle);
    assert(vfs_read(reopened, buffer, 1U) == 1);
    assert(read_offsets[2] == 0U);
    assert(vfs_close(reopened) == 0);

    atomic_store(&write_call_count, 0);
    memset(write_offsets, 0, sizeof(write_offsets));
    int write_handle = vfs_open("/f", VFS_OPEN_WRITE);
    assert(write_handle >= 0);
    args.handle = write_handle;
    args.result = -99;

    io_gate_arm(IO_GATE_WRITE);
    assert(pthread_create(&thread, NULL, blocked_writer, &args) == 0);
    io_gate_wait_until_entered();

    assert(vfs_write(write_handle, "x", 1U) == -1);
    assert(vfs_close(write_handle) == -1);
    other_handle = vfs_open("/f", VFS_OPEN_READ);
    assert(other_handle >= 0 && other_handle != write_handle);
    assert(vfs_close(other_handle) == 0);

    io_gate_release_and_wait();
    assert(pthread_join(thread, NULL) == 0);
    assert(args.result == 1);
    assert(write_offsets[0] == 0U);
    assert(vfs_write(write_handle, "y", 1U) == 1);
    assert(write_offsets[1] == 1U);
    assert(vfs_close(write_handle) == 0);
}

static void test_concurrent_open_close(void)
{
    pthread_t threads[THREADS];

    for (intptr_t i = 0; i < THREADS; i++)
        assert(pthread_create(&threads[i], NULL, opener, (void*)i) == 0);
    for (int i = 0; i < THREADS; i++)
        assert(pthread_join(threads[i], NULL) == 0);

    assert(atomic_load(&duplicate_handles) == 0);
    assert(atomic_load(&unexpected_failures) == 0);
}

static void test_single_threaded_semantics(void)
{
    int handles[MAX_HANDLES];
    char buffer[8];

    for (int i = 0; i < MAX_HANDLES; i++)
    {
        handles[i] = vfs_open("/f", VFS_OPEN_READ);
        assert(handles[i] >= 0);
        for (int j = 0; j < i; j++)
            assert(handles[j] != handles[i]);
    }
    assert(vfs_open("/f", VFS_OPEN_READ) == -1);

    assert(vfs_close(handles[3]) == 0);
    assert(vfs_close(handles[3]) == -1);
    assert(vfs_close(-1) == -1);
    assert(vfs_close(MAX_HANDLES) == -1);
    assert(vfs_open("/f", VFS_OPEN_READ) == handles[3]);

    /* Reads advance the position until end of file, then return 0. */
    test_node.size = 10U;
    assert(vfs_read(handles[0], buffer, 4U) == 4);
    assert(vfs_read(handles[0], buffer, 8U) == 6);
    assert(vfs_read(handles[0], buffer, 8U) == 0);
    /* A read-only handle cannot write and a closed handle cannot read. */
    assert(vfs_write(handles[0], "a", 1U) == -1);
    assert(vfs_close(handles[1]) == 0);
    assert(vfs_read(handles[1], buffer, 1U) == -1);

    for (int i = 0; i < MAX_HANDLES; i++)
        (void)vfs_close(handles[i]);
}

int main(void)
{
    test_node.id = 1U;
    test_node.parent = 0U;
    test_node.type = FS_NODE_FILE;
    memcpy(test_node.name, "f", sizeof("f"));
    test_node.size = 10U;

    vfs_initialize();
    assert(vfs_is_initialized());

    test_single_threaded_semantics();
    test_same_handle_io_and_close_lifetime();
    test_concurrent_open_close();

    puts("VFS_HANDLE_TABLE_OK");
    return 0;
}
