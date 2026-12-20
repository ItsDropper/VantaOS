/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#ifndef VFS_H
#define VFS_H

#include <stdint.h>
#include "filesystem.h"

#define VFS_OPEN_READ    0x01U
#define VFS_OPEN_WRITE   0x02U
#define VFS_OPEN_TRUNCATE 0x04U

typedef struct
{
    uint32_t node_id;
    uint32_t position;
    uint32_t flags;
    int used;
} vfs_file_t;

void vfs_initialize(void);
int vfs_is_initialized(void);

int vfs_lookup(const char* path);
const fs_node_t* vfs_get_node(uint32_t node_id);

int vfs_list(
    uint32_t directory_id,
    uint32_t* ids,
    unsigned int capacity
);

int vfs_open(
    const char* path,
    uint32_t flags
);

/*
 * A handle permits one in-flight read or write at a time. A competing
 * operation returns -1 and may be retried after the active operation ends.
 */
int vfs_read(
    int handle,
    char* buffer,
    unsigned int length
);

int vfs_write(
    int handle,
    const char* data,
    unsigned int length
);

/*
 * Close returns -1 while an operation is using the handle; retry after that
 * operation completes. A busy handle is never released or reused.
 */
int vfs_close(int handle);

int vfs_create_file(const char* path);
int vfs_delete_path(const char* path);
int vfs_rename_path(const char* old_path, const char* new_path);
int vfs_create_directory(const char* path);

#endif
