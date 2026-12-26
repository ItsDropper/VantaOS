/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include <vanta/syscall.h>
#include <vanta/gui.h>

static const char success[] = "VANTAOS_USER_CHILD_PROGRAM_OK\n";
static const char list_success[] = "VANTAOS_USER_DIRECTORY_LIST_OK\n";
static const char failure[] = "VANTAOS_USER_CHILD_PROGRAM_FAIL\n";

static int run_ipc_syscall_test(void)
{
    long endpoint = vanta_ipc_endpoint_create();
    if (endpoint <= 0)
        return 0;
    char buffer[VANTA_IPC_MESSAGE_MAX];
    if (vanta_ipc_receive((uint64_t)endpoint, buffer, sizeof(buffer)) !=
            -VANTA_EAGAIN ||
        vanta_ipc_send((uint64_t)endpoint,
                       (const void *)(uintptr_t)0x7ffffffff000ULL, 1U) !=
            -VANTA_EFAULT ||
        vanta_ipc_send((uint64_t)endpoint, "x",
                       VANTA_IPC_MESSAGE_MAX + 1U) != -VANTA_EINVAL)
        return 0;

    if (vanta_ipc_send((uint64_t)endpoint, "ab", 2U) != 0 ||
        vanta_ipc_send((uint64_t)endpoint, "b", 1U) != 0 ||
        vanta_ipc_receive((uint64_t)endpoint, buffer, 1U) !=
            -VANTA_EMSGSIZE ||
        vanta_ipc_receive((uint64_t)endpoint, buffer, sizeof(buffer)) != 2L ||
        buffer[0] != 'a' || buffer[1] != 'b' ||
        vanta_ipc_receive((uint64_t)endpoint, buffer, sizeof(buffer)) != 1L ||
        buffer[0] != 'b')
        return 0;

    for (unsigned int i = 0; i < 8U; ++i)
        if (vanta_ipc_send((uint64_t)endpoint, "q", 1U) != 0)
            return 0;
    if (vanta_ipc_send((uint64_t)endpoint, "overflow", 8U) !=
        -VANTA_EAGAIN)
        return 0;
    for (unsigned int i = 0; i < 8U; ++i)
        if (vanta_ipc_receive((uint64_t)endpoint, buffer, sizeof(buffer)) != 1L ||
            buffer[0] != 'q')
            return 0;
    if (vanta_ipc_close((uint64_t)endpoint) != 0 ||
        vanta_ipc_send((uint64_t)endpoint, "stale", 5U) != -VANTA_EBADF ||
        vanta_ipc_close((uint64_t)endpoint) != -VANTA_EBADF)
        return 0;
    return 1;
}

static int string_contains(const char* text, const char* needle)
{
    if (!text || !needle || !needle[0])
        return 0;
    for (size_t i = 0; text[i]; i++)
    {
        size_t j = 0U;
        while (needle[j] && text[i + j] == needle[j])
            j++;
        if (!needle[j])
            return 1;
    }
    return 0;
}

static int string_equals(const char* left, const char* right)
{
    if (!left || !right)
        return 0;
    while (*left && *right)
    {
        if (*left != *right)
            return 0;
        ++left;
        ++right;
    }
    return *left == *right;
}

static int parse_endpoint(const char *text, uint64_t *out)
{
    uint64_t value = 0U;
    if (!text || !text[0] || !out)
        return 0;
    for (size_t i = 0; text[i]; ++i)
    {
        if (text[i] < '0' || text[i] > '9')
            return 0;
        uint64_t digit = (uint64_t)(text[i] - '0');
        if (value > (UINT64_MAX - digit) / 10U)
            return 0;
        value = value * 10U + digit;
    }
    if (!value || value > INT64_MAX)
        return 0;
    *out = value;
    return 1;
}

int main(int argc, char** argv)
{
    uint64_t parent_endpoint = 0U;
    int ipc_enabled = argc == 3;
    if ((argc != 2 && argc != 3) ||
        !string_equals(argv[1], "spawned-child"))
    {
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 1;
    }
    if (ipc_enabled && !parse_endpoint(argv[2], &parent_endpoint))
    {
        static const char token_fail[] =
            "VANTAOS_USER_CHILD_PARENT_TOKEN_FAIL\n";
        (void)vanta_write(token_fail, sizeof(token_fail) - 1U);
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 1;
    }
    if (ipc_enabled)
    {
        static const char token_ok[] =
            "VANTAOS_USER_CHILD_PARENT_TOKEN_OK\n";
        (void)vanta_write(token_ok, sizeof(token_ok) - 1U);
    }

    long child_endpoint = 0;
    if (ipc_enabled)
    {
        if (!run_ipc_syscall_test())
        {
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 13;
        }
        static const char ipc_success[] =
            "VANTAOS_IPC_RING3_SYSCALL_OK\n";
        (void)vanta_write(ipc_success, sizeof(ipc_success) - 1U);

        child_endpoint = vanta_ipc_endpoint_create();
        if (child_endpoint <= 0)
        {
            static const char create_fail[] =
                "VANTAOS_USER_CHILD_ENDPOINT_CREATE_FAIL\n";
            (void)vanta_write(create_fail, sizeof(create_fail) - 1U);
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 14;
        }
        static const char endpoint_created[] =
            "VANTAOS_USER_CHILD_ENDPOINT_CREATED\n";
        (void)vanta_write(endpoint_created, sizeof(endpoint_created) - 1U);

        if (vanta_ipc_send(parent_endpoint, &child_endpoint,
                           sizeof(child_endpoint)) != 0)
        {
            static const char send_fail[] =
                "VANTAOS_USER_CHILD_ENDPOINT_SEND_FAIL\n";
            (void)vanta_write(send_fail, sizeof(send_fail) - 1U);
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 14;
        }
        static const char endpoint_sent[] =
            "VANTAOS_USER_CHILD_ENDPOINT_SENT\n";
        (void)vanta_write(endpoint_sent, sizeof(endpoint_sent) - 1U);

        /*
         * Complete the capability handshake before running unrelated GUI and
         * filesystem tests. This keeps the child endpoint alive while the
         * parent replies and makes premature process-exit cleanup observable.
         */
        char ipc_reply[8] = {0};
        long ipc_reply_length = -VANTA_EAGAIN;
        for (unsigned int retries = 0U;
             retries < 1000U && ipc_reply_length == -VANTA_EAGAIN; ++retries)
        {
            ipc_reply_length = vanta_ipc_receive((uint64_t)child_endpoint,
                                                 ipc_reply, sizeof(ipc_reply));
            if (ipc_reply_length == -VANTA_EAGAIN)
                (void)vanta_yield();
        }
        if (ipc_reply_length != 3L || ipc_reply[0] != 'a' ||
            ipc_reply[1] != 'c' || ipc_reply[2] != 'k')
        {
            static const char reply_fail[] =
                "VANTAOS_USER_CHILD_ENDPOINT_REPLY_FAIL\n";
            (void)vanta_write(reply_fail, sizeof(reply_fail) - 1U);
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 15;
        }
        static const char ack_received[] =
            "VANTAOS_USER_CHILD_ACK_RECEIVED\n";
        static const char ipc_cross_success[] =
            "VANTAOS_IPC_CROSS_PROCESS_OK\n";
        (void)vanta_write(ack_received, sizeof(ack_received) - 1U);
        (void)vanta_write(ipc_cross_success, sizeof(ipc_cross_success) - 1U);
    }

    char entries[1024];
    long listed = vanta_listdir("/", entries, sizeof(entries));
    if (listed < 0 || !string_contains(entries, "CHILD.ELF") ||
        !string_contains(entries, "USERDATA.TXT"))
    {
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 2;
    }

    vanta_gui_window_request_t request = {
        .width = 420U,
        .height = 280U,
        .title = "GUI ABI Test"
    };
    long window = vanta_gui_create_window(&request);
    if (window <= 0)
    {
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 3;
    }

    vanta_gui_draw_command_t commands[2] = {
        {
            .type = VANTA_GUI_DRAW_FILL_RECT,
            .x = 0,
            .y = 0,
            .width = 100,
            .height = 32,
            .color = 0x003B82F6U,
            .scale = 1U
        },
        {
            .type = VANTA_GUI_DRAW_TEXT,
            .x = 8,
            .y = 48,
            .color = 0x00FFFFFFU,
            .scale = 1U,
            .text = "Ring-3 GUI syscall works"
        }
    };

    if (vanta_gui_draw((uint32_t)window,
                       (const vanta_gui_draw_command_t*)(uintptr_t)0x7ffffffff000ULL,
                       1U) != -VANTA_EFAULT)
    {
        (void)vanta_gui_close_window((uint32_t)window);
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 4;
    }

    vanta_gui_draw_command_t invalid = {
        .type = VANTA_GUI_DRAW_FILL_RECT,
        .x = 0,
        .y = 0,
        .width = -1,
        .height = 20,
        .color = 0x00FFFFFFU
    };
    if (vanta_gui_draw((uint32_t)window, &invalid, 1U) != -VANTA_EINVAL ||
        vanta_gui_draw((uint32_t)window, commands, 2U) != 2L)
    {
        (void)vanta_gui_close_window((uint32_t)window);
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 5;
    }

    /* Give the desktop process a few ticks to present the retained commands. */
    for (unsigned int i = 0; i < 4U; i++)
        (void)vanta_yield();

    vanta_gui_event_t event;
    if (vanta_gui_poll_event((uint32_t)window,
                             (vanta_gui_event_t*)(uintptr_t)0x7ffffffff000ULL) !=
        -VANTA_EFAULT)
    {
        static const char marker[] = "VANTAOS_GUI_INVALID_POLL_CONTRACT_MISMATCH\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    {
        static const char marker[] = "VANTAOS_GUI_INVALID_POLL_OK\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
    }

    long focus_wait = vanta_gui_wait_event_timeout((uint32_t)window, &event, 30U);
    if (focus_wait != 1L)
    {
        static const char marker[] = "VANTAOS_GUI_FOCUS_WAIT_NO_EVENT\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    if (event.type != VANTA_GUI_EVENT_FOCUS_GAINED)
    {
        static const char marker[] = "VANTAOS_GUI_FOCUS_EVENT_WRONG_TYPE\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    /*
     * Other desktop processes may legitimately focus a different window while
     * this test is running. That can enqueue FOCUS_LOST (or a later focus
     * transition) after the initial FOCUS_GAINED event. Drain the bounded
     * per-window queue instead of assuming the desktop is otherwise idle.
     */
    int queue_drained = 0;
    for (unsigned int attempt = 0U; attempt <= 32U; ++attempt)
    {
        long poll_result = vanta_gui_poll_event((uint32_t)window, &event);
        if (poll_result == 0L)
        {
            queue_drained = 1;
            break;
        }
        if (poll_result != 1L)
            goto gui_event_test_fail;
    }
    if (!queue_drained)
        goto gui_event_test_fail;
    {
        static const char marker[] = "VANTAOS_GUI_EVENT_QUEUE_DRAIN_OK\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
    }
    if (vanta_gui_wait_event_timeout(
            (uint32_t)window,
            (vanta_gui_event_t*)(uintptr_t)0x7ffffffff000ULL, 1U) !=
        -VANTA_EFAULT)
    {
        static const char marker[] = "VANTAOS_GUI_INVALID_WAIT_CONTRACT_MISMATCH\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    if (vanta_gui_wait_event_timeout((uint32_t)window, &event,
                                     VANTA_GUI_WAIT_MAX_TIMEOUT_MS + 1U) !=
        -VANTA_EINVAL)
    {
        static const char marker[] = "VANTAOS_GUI_TIMEOUT_BOUND_MISMATCH\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    if (vanta_gui_wait_event_timeout((uint32_t)window, &event, 30U) != 0L)
    {
        static const char marker[] = "VANTAOS_GUI_TIMEOUT_DID_NOT_EXPIRE\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    if (vanta_gui_close_window(UINT32_MAX) != -VANTA_EBADF)
    {
        static const char marker[] = "VANTAOS_GUI_INVALID_CLOSE_MISMATCH\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    if (vanta_gui_close_window((uint32_t)window) != 0L)
    {
        static const char marker[] = "VANTAOS_GUI_VALID_CLOSE_MISMATCH\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    if (vanta_gui_close_window((uint32_t)window) != -VANTA_EBADF)
    {
        static const char marker[] = "VANTAOS_GUI_DOUBLE_CLOSE_MISMATCH\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
        goto gui_event_test_fail;
    }
    {
        static const char marker[] = "VANTAOS_GUI_EVENT_ABI_OK\\n";
        (void)vanta_write(marker, sizeof(marker) - 1U);
    }
    goto gui_event_test_done;

gui_event_test_fail:
    (void)vanta_gui_close_window((uint32_t)window);
    (void)vanta_write(failure, sizeof(failure) - 1U);
    return 6;

gui_event_test_done:

    static const char gui_success[] = "VANTAOS_USER_GUI_SYSCALL_OK\n";
    (void)vanta_write(gui_success, sizeof(gui_success) - 1U);
    /* Verify user-mode file syscalls stream beyond the old 511-byte cap. */
    static const char range_path[] = "/USERIO.BIN";
    char range_write[1024];
    char range_read[1024];
    for (unsigned int i = 0; i < sizeof(range_write); i++)
        range_write[i] = (char)((i * 29U + 7U) & 0xFFU);

    long write_fd = vanta_open(range_path,
                               VANTA_OPEN_WRITE | VANTA_OPEN_TRUNCATE);
    if (write_fd < 0)
    {
        if (vanta_create_file(range_path) < 0)
        {
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 7;
        }
        write_fd = vanta_open(range_path,
                              VANTA_OPEN_WRITE | VANTA_OPEN_TRUNCATE);
    }
    if (write_fd < 0 ||
        vanta_file_write((int)write_fd, range_write, sizeof(range_write)) !=
            (long)sizeof(range_write) ||
        vanta_close((int)write_fd) != 0)
    {
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 8;
    }

    long read_fd = vanta_open(range_path, VANTA_OPEN_READ);
    if (read_fd < 0 ||
        vanta_read((int)read_fd, range_read, sizeof(range_read)) !=
            (long)sizeof(range_read) ||
        vanta_close((int)read_fd) != 0)
    {
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 9;
    }
    for (unsigned int i = 0; i < sizeof(range_read); i++)
    {
        if (range_read[i] != range_write[i])
        {
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 10;
        }
    }
    static const char range_success[] = "VANTAOS_USER_FILE_RANGE_IO_OK\n";
    (void)vanta_write(range_success, sizeof(range_success) - 1U);
    const char* settings_args[] = { "/SYSTEM/SETTINGS.ELF", "--self-test" };
    long settings_pid = -12;
    /*
     * A just-exited process can still be in the scheduler's deferred cleanup
     * path. Retry only transient image-allocation failures, yielding between
     * attempts so completed processes can release their address spaces and
     * retained ELF backing before the Settings persistence probe is skipped.
     */
    static const char nested_begin[] =
        "VANTAOS_USER_NESTED_SPAWN_BEGIN\\n";
    (void)vanta_write(nested_begin, sizeof(nested_begin) - 1U);
    for (unsigned int attempt = 0U; attempt < 256U; ++attempt)
    {
        settings_pid = vanta_spawn(
            "/SYSTEM/SETTINGS.ELF", settings_args, 2U);
        if (attempt == 0U)
        {
            static const char first_return[] =
                "VANTAOS_USER_NESTED_SPAWN_FIRST_RETURN\\n";
            (void)vanta_write(first_return, sizeof(first_return) - 1U);
        }
        if (settings_pid != -12)
            break;
        (void)vanta_yield();
    }
    static const char nested_returned[] =
        "VANTAOS_USER_NESTED_SPAWN_LOOP_RETURNED\\n";
    (void)vanta_write(nested_returned, sizeof(nested_returned) - 1U);
    if (settings_pid == -12)
    {
        /*
         * A bounded low-memory boot may legitimately lack room for another
         * full ELF image after retries. Treat -ENOMEM as a handled resource
         * limit, not as a child-process crash; CI accepts this only at 256 MiB.
         */
        static const char spawn_oom_handled[] =
            "VANTAOS_USER_NESTED_SPAWN_OOM_HANDLED\n";
        (void)vanta_write(spawn_oom_handled, sizeof(spawn_oom_handled) - 1U);
    }
    else if (settings_pid > 0)
    {
        static const char nested_spawn_ok[] =
            "VANTAOS_USER_NESTED_SPAWN_OK\n";
        (void)vanta_write(nested_spawn_ok, sizeof(nested_spawn_ok) - 1U);

        int32_t settings_status = -1;
        long waited_settings = -VANTA_EAGAIN;
        for (unsigned int retries = 0U;
             retries < 1000U && waited_settings == -VANTA_EAGAIN; ++retries)
        {
            waited_settings = vanta_waitpid((int)settings_pid, &settings_status);
            if (waited_settings == -VANTA_EAGAIN)
                (void)vanta_yield();
        }
        if (waited_settings != settings_pid || settings_status != 0)
        {
            (void)vanta_write(failure, sizeof(failure) - 1U);
            return 12;
        }
        static const char nested_wait_ok[] =
            "VANTAOS_USER_NESTED_WAIT_OK\n";
        (void)vanta_write(nested_wait_ok, sizeof(nested_wait_ok) - 1U);
    }
    else
    {
        static const char spawn_not_found[] =
            "VANTAOS_USER_NESTED_SPAWN_NOT_FOUND\n";
        static const char spawn_rejected[] =
            "VANTAOS_USER_NESTED_SPAWN_REJECTED\n";
        if (settings_pid == -2)
            (void)vanta_write(spawn_not_found, sizeof(spawn_not_found) - 1U);
        else
            (void)vanta_write(spawn_rejected, sizeof(spawn_rejected) - 1U);
        (void)vanta_write(failure, sizeof(failure) - 1U);
        return 11;
    }

    (void)vanta_write(list_success, sizeof(list_success) - 1U);
    (void)vanta_write(success, sizeof(success) - 1U);
    return 23;
}
