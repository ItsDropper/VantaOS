/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

/*
 * Test-only kernel regression probes. This translation unit is empty in
 * ordinary builds; VANTAOS_SELF_TEST enables the test implementation.
 */
#include "desktop_process.h"
#include "filesystem.h"
#include "fat32.h"
#include "heap.h"
#include "graphics.h"
#include "gui_server.h"
#include "keyboard.h"
#include "mouse.h"
#include "process.h"
#include "cpu_local.h"
#include "smp.h"
#include "panic.h"
#include "spinlock.h"
#include "pmm.h"
#include "serial.h"
#include "scheduler.h"
#include "shell.h"
#include "terminal.h"
#include "terminal_process.h"
#include "timer.h"
#include "vfs.h"

#ifdef VANTAOS_SELF_TEST
#include "selftest.h"

static uint32_t scheduler_probe_pid;

static void scheduler_probe_entry(void)
{
    serial_write("VANTAOS_SCHEDULER_PROBE_OK\n");
}

static void scheduler_reap_observer_entry(void)
{
    for (uint32_t attempt = 0; attempt < 1000U; attempt++)
    {
        process_t snapshot;
        if (!process_snapshot(scheduler_probe_pid, &snapshot))
        {
            serial_write("VANTAOS_SCHEDULER_REAP_OK\n");
            return;
        }

        __asm__ volatile ("hlt");
    }

    serial_write("VANTAOS_SCHEDULER_REAP_FAIL\n");
}

static void process_runtime_accounting_probe(void)
{
    uint32_t pid = process_current_pid();
    uint64_t before = 0U;
    uint64_t after = 0U;
    uint64_t interrupt_flags;
    __asm__ volatile ("pushfq; popq %0; cli" : "=r"(interrupt_flags) : : "memory");

    int ok = pid != 0U &&
             process_get_runtime_stats(pid, &before, NULL);
    for (uint32_t i = 0U; i < 32U && ok; i++)
        process_account_runtime_tick(pid);
    if (ok)
        ok = process_get_runtime_stats(pid, &after, NULL);

    if ((interrupt_flags & (1ULL << 9)) != 0U)
        __asm__ volatile ("sti" ::: "memory");

    if (ok && after >= before && after - before >= 32U)
        serial_write("VANTAOS_PROCESS_RUNTIME_ACCOUNTING_OK\n");
    else
        serial_write("VANTAOS_PROCESS_RUNTIME_ACCOUNTING_FAIL\n");
}

static void process_state_transition_probe(void)
{
    int pid = process_create_kernel(
        "state-transition-probe",
        process_current_pid(),
        scheduler_probe_entry
    );

    if (pid < 0)
    {
        serial_write("VANTAOS_PROCESS_STATE_TRANSITIONS_FAIL\n");
        return;
    }

    int ok = 1;
    process_t process;
    ok = process_snapshot((uint32_t)pid, &process) &&
         process.state == PROCESS_READY;

    if (ok)
        ok = process_set_running((uint32_t)pid);
    if (ok)
        ok = process_snapshot((uint32_t)pid, &process) &&
             process.state == PROCESS_RUNNING;

    if (ok)
        ok = process_mark_ready((uint32_t)pid);
    if (ok)
        ok = process_snapshot((uint32_t)pid, &process) &&
             process.state == PROCESS_READY;

    if (ok)
        ok = process_set_running((uint32_t)pid);
    if (ok)
        ok = process_mark_ready((uint32_t)pid);
    if (ok)
    {
        ok = process_snapshot((uint32_t)pid, &process) &&
             process.state == PROCESS_READY &&
             process.owner_cpu != PROCESS_CPU_UNOWNED;
        if (ok)
            ok = !process_claim_for_cpu(
                (uint32_t)pid, process_current_pid(),
                process.owner_cpu + 1U);
    }
    if (ok)
        ok = process_set_running((uint32_t)pid);
    if (ok)
    {
        process_block_current();
        ok = process_snapshot((uint32_t)pid, &process) &&
             process.state == PROCESS_SLEEPING &&
             process.owner_cpu != PROCESS_CPU_UNOWNED;
    }

    if (ok)
        ok = process_wake((uint32_t)pid);
    if (ok)
        ok = process_snapshot((uint32_t)pid, &process) &&
             process.state == PROCESS_READY;

    /* Restore the boot/desktop process before reaping the probe. */
    if (process_current_pid() != 1U)
        ok = process_switch_to(1U) && ok;

    if (process_snapshot((uint32_t)pid, &process))
        ok = process_terminate((uint32_t)pid) && ok;

    if (!ok || process_snapshot((uint32_t)pid, &process))
    {
        serial_write("VANTAOS_PROCESS_STATE_TRANSITIONS_FAIL\n");
        return;
    }

    serial_write("VANTAOS_PROCESS_STATE_TRANSITIONS_OK\n");
}



/*
 * State-machine regression for the scheduler's deferred ownership release.
 * The runtime IRQ/assembly path is separately exercised by QEMU scheduling
 * and reap-observer probes; this probe checks the table transition itself.
 */
static void process_deferred_switch_probe(void)
{
    uint32_t cpu_id = process_current_cpu_id();
    int outgoing_pid = process_create_kernel(
        "deferred-outgoing-probe", process_current_pid(), scheduler_probe_entry);
    int incoming_pid = process_create_kernel(
        "deferred-incoming-probe", process_current_pid(), scheduler_probe_entry);
    int ok = outgoing_pid > 0 && incoming_pid > 0;
    uint32_t failure_stage = ok ? 0U : 1U;

    if (ok)
    {
        ok = process_set_running((uint32_t)outgoing_pid);
        if (!ok) failure_stage = 2U;
    }
    if (ok)
    {
        ok = process_terminate((uint32_t)outgoing_pid);
        if (!ok) failure_stage = 3U;
    }
    uint64_t incoming_stack = 0;
    paging_address_space_t* incoming_address_space = NULL;
    if (ok)
    {
        ok = process_prepare_context_switch((uint32_t)incoming_pid,
                                            (uint32_t)outgoing_pid, cpu_id,
                                            &incoming_stack,
                                            &incoming_address_space) &&
             incoming_stack != 0U && incoming_address_space != NULL;
        if (!ok) failure_stage = 4U;
    }

    process_t incoming;
    if (ok)
    {
        ok = process_snapshot((uint32_t)incoming_pid, &incoming) &&
             incoming.state == PROCESS_RUNNING &&
             incoming.owner_cpu == cpu_id &&
             incoming.stack_pointer == incoming_stack &&
             incoming.address_space == incoming_address_space;
        if (!ok) failure_stage = 12U;
    }

    process_t outgoing;
    if (ok)
    {
        ok = process_snapshot((uint32_t)outgoing_pid, &outgoing) &&
             outgoing.state == PROCESS_TERMINATED &&
             outgoing.owner_cpu == cpu_id;
        if (!ok) failure_stage = 5U;
    }

    if (ok)
    {
        ok = process_finish_context_switch((uint32_t)outgoing_pid, cpu_id);
        if (!ok) failure_stage = 6U;
    }
    if (ok)
    {
        ok = !process_snapshot((uint32_t)outgoing_pid, &outgoing);
        if (!ok) failure_stage = 7U;
    }

    /* Restore the boot context before cleaning up the incoming test slot. */
    if (process_current_pid() != 1U)
    {
        int restored = process_switch_to(1U);
        if (!restored)
            restored = process_set_running(1U);
        ok = restored && ok;
        if (!restored && failure_stage == 0U) failure_stage = 8U;
    }

    if (outgoing_pid > 0 && process_current_pid() != (uint32_t)outgoing_pid)
    {
        if (process_snapshot((uint32_t)outgoing_pid, &outgoing) &&
            outgoing.state == PROCESS_TERMINATED &&
            outgoing.owner_cpu == cpu_id)
        {
            int finished = process_finish_context_switch(
                (uint32_t)outgoing_pid, cpu_id);
            ok = finished && ok;
            if (!finished && failure_stage == 0U) failure_stage = 9U;
        }
    }

    if (incoming_pid > 0)
    {
        process_t incoming;
        if (process_snapshot((uint32_t)incoming_pid, &incoming))
        {
            if (incoming.state != PROCESS_TERMINATED)
            {
                int terminated = process_terminate((uint32_t)incoming_pid);
                ok = terminated && ok;
                if (!terminated && failure_stage == 0U) failure_stage = 10U;
            }

            /*
             * process_terminate reaps immediately when the slot is unowned.
             * A missing record after that call is therefore the expected
             * successful cleanup path, not a failed snapshot.
             */
            if (process_snapshot((uint32_t)incoming_pid, &incoming))
            {
                int reaped = incoming.state == PROCESS_TERMINATED &&
                             incoming.owner_cpu == PROCESS_CPU_UNOWNED &&
                             process_reap((uint32_t)incoming_pid);
                ok = reaped && ok;
                if (!reaped && failure_stage == 0U) failure_stage = 11U;
            }
        }
    }

    if (!ok)
    {
        switch (failure_stage)
        {
            case 1U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_CREATE\n"); break;
            case 2U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_SET_RUNNING\n"); break;
            case 3U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_TERMINATE\n"); break;
            case 4U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_PREPARE\n"); break;
            case 5U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_OWNER_CHECK\n"); break;
            case 6U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_FINISH\n"); break;
            case 7U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_REAP_CHECK\n"); break;
            case 8U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_RESTORE\n"); break;
            case 9U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_CLEAN_OUTGOING\n"); break;
            case 10U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_TERMINATE_INCOMING\n"); break;
            case 11U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_REAP_INCOMING\n"); break;
            case 12U: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_INCOMING_OWNER\n"); break;
            default: serial_write("VANTAOS_PROCESS_DEFERRED_FAIL_UNKNOWN\n"); break;
        }
    }

    serial_write(ok ?
        "VANTAOS_PROCESS_DEFERRED_SWITCH_OK\n" :
        "VANTAOS_PROCESS_DEFERRED_SWITCH_FAIL\n");
}


static void process_owned_terminated_reuse_probe(void)
{
    int pid = process_create_kernel(
        "owned-terminated-probe",
        process_current_pid(),
        scheduler_probe_entry
    );
    if (pid < 0)
    {
        serial_write("VANTAOS_PROCESS_OWNED_REUSE_FAIL\n");
        return;
    }

    int ok = process_set_running((uint32_t)pid);
    if (ok)
        ok = process_terminate((uint32_t)pid);

    process_t snapshot;
    if (ok)
        ok = process_snapshot((uint32_t)pid, &snapshot) &&
             snapshot.state == PROCESS_TERMINATED &&
             snapshot.owner_cpu != PROCESS_CPU_UNOWNED;

    int replacement = process_create_kernel(
        "process-slot-reuse-probe",
        process_current_pid(),
        scheduler_probe_entry
    );
    if (replacement < 0 || replacement == pid)
        ok = 0;

    /*
     * Restore the boot process before cleaning up either slot. The fallback
     * is only for a failed regression: it avoids leaving the probe as the
     * logical current process and contaminating later tests.
     */
    if (process_current_pid() != 1U)
    {
        int restored = process_switch_to(1U);
        if (!restored)
            restored = process_set_running(1U);
        ok = restored && ok;
    }

    if (process_snapshot((uint32_t)pid, &snapshot))
    {
        if (snapshot.state == PROCESS_TERMINATED)
            ok = process_reap((uint32_t)pid) && ok;
        else
            ok = process_terminate((uint32_t)pid) && ok;
    }

    if (replacement >= 0 && replacement != pid &&
        process_snapshot((uint32_t)replacement, &snapshot))
    {
        if (snapshot.state == PROCESS_TERMINATED)
            ok = process_reap((uint32_t)replacement) && ok;
        else
            ok = process_terminate((uint32_t)replacement) && ok;
    }

    serial_write(ok ?
        "VANTAOS_PROCESS_OWNED_REUSE_OK\n" :
        "VANTAOS_PROCESS_OWNED_REUSE_FAIL\n");
}


static int process_idle_lifecycle_probe(void)
{
    uint32_t checked = 0U;
    for (uint32_t cpu = 0; cpu < cpu_local_capacity(); cpu++)
    {
        const cpu_local_t* local = cpu_local_get(cpu);
        if (!local)
            continue;

        uint32_t idle_pid = __atomic_load_n(&local->idle_pid,
                                            __ATOMIC_ACQUIRE);
        if (idle_pid == 0U)
            continue;

        process_t before;
        process_t after;
        if (!process_snapshot(idle_pid, &before) ||
            process_terminate(idle_pid) ||
            process_reap(idle_pid) ||
            !process_snapshot(idle_pid, &after) ||
            after.pid != before.pid ||
            after.state != before.state ||
            after.owner_cpu != before.owner_cpu ||
            after.affinity_cpu != before.affinity_cpu ||
            after.stack_pointer != before.stack_pointer ||
            after.kernel_stack != before.kernel_stack ||
            after.address_space != before.address_space ||
            __atomic_load_n(&local->idle_pid, __ATOMIC_ACQUIRE) != idle_pid)
        {
            serial_write("VANTAOS_IDLE_PROCESS_LIFECYCLE_FAIL\n");
            return 0;
        }
        checked++;
    }

    if (checked == 0U)
    {
        serial_write("VANTAOS_IDLE_PROCESS_LIFECYCLE_FAIL\n");
        return 0;
    }

    serial_write("VANTAOS_IDLE_PROCESS_LIFECYCLE_OK\n");
    return 1;
}

static int gui_expect_event(uint32_t pid, uint32_t window_id,
                             uint32_t expected_type)
{
    vanta_gui_event_t event;
    return gui_server_poll_event(pid, window_id, &event) == 1 &&
           event.type == expected_type;
}

static void gui_focus_input_regression_probe(void)
{
    if (!graphics_is_initialized() ||
        graphics_get_width() < 400U || graphics_get_height() < 300U)
    {
        serial_write("VANTAOS_GUI_INPUT_REGRESSION_FAIL_GRAPHICS\n");
        return;
    }

    uint32_t pid = process_current_pid();
    vanta_gui_window_request_t first_request = {
        .width = 240U, .height = 160U, .title = "GUI Probe A"
    };
    vanta_gui_window_request_t second_request = {
        .width = 240U, .height = 160U, .title = "GUI Probe B"
    };
    int first = gui_server_create_window(pid, &first_request);
    if (first <= 0)
    {
        serial_write("VANTAOS_GUI_INPUT_REGRESSION_FAIL_FIRST_WINDOW\n");
        return;
    }

    int ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_FOCUS_GAINED);
    int second = gui_server_create_window(pid, &second_request);
    ok = second > 0 && ok;
    if (second > 0)
    {
        ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_FOCUS_LOST) && ok;
        ok = gui_expect_event(pid, (uint32_t)second,
                              VANTA_GUI_EVENT_FOCUS_GAINED) && ok;
        ok = gui_server_close_window(pid, (uint32_t)second) == 0 && ok;
        ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_FOCUS_GAINED) && ok;
    }

    const int32_t window_x =
        ((int32_t)graphics_get_width() - (int32_t)first_request.width) / 2;
    const int32_t window_y =
        ((int32_t)graphics_get_height() - (int32_t)first_request.height) / 2;
    if (ok)
    {
        ok = gui_server_mouse_click(window_x + 40, window_y + 80, 1) == 1;
        vanta_gui_event_t event;
        ok = gui_server_poll_event(pid, (uint32_t)first, &event) == 1 &&
             event.type == VANTA_GUI_EVENT_POINTER_DOWN &&
             event.x == 32 && event.y == 30 && event.value == 1U && ok;
        ok = gui_server_poll_event(pid, (uint32_t)first, NULL) == -14 && ok;
        ok = gui_server_mouse_click(window_x + 40, window_y + 80, 3) == 1 && ok;
        ok = gui_server_poll_event(pid, (uint32_t)first, &event) == 1 &&
             event.type == VANTA_GUI_EVENT_POINTER_DOWN &&
             event.value == 3U && ok;
    }

    if (ok)
    {
        for (int i = 0; i < 40; i++)
            gui_server_mouse_move(window_x + 20 + i, window_y + 70);

        vanta_gui_event_t event;
        int count = 0;
        while (gui_server_poll_event(pid, (uint32_t)first, &event) == 1)
        {
            /*
             * Pointer motion represents current state, not a history to
             * replay. Adjacent moves coalesce to the newest coordinates;
             * semantic click, focus, and close events remain distinct.
             */
            if (event.type != VANTA_GUI_EVENT_POINTER_MOVE ||
                event.x != 51 || event.y != 20)
                ok = 0;
            count++;
        }
        ok = count == 1 && ok;
    }

    if (ok)
    {
        ok = gui_server_set_owner_visible(pid, 0) == 1 && ok;
        ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_FOCUS_LOST) && ok;
        ok = gui_server_mouse_click(window_x + 40, window_y + 80, 1) == 0 && ok;
        ok = gui_server_set_owner_visible(pid, 1) == 1 && ok;
        ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_FOCUS_GAINED) && ok;
        gui_server_notify_theme_changed();
        ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_THEME_CHANGED) && ok;
    }

    if (ok)
    {
        ok = gui_server_mouse_click(
            window_x + (int32_t)first_request.width - 20,
            window_y + 20, 1) == 1;
        ok = gui_expect_event(pid, (uint32_t)first,
                              VANTA_GUI_EVENT_CLOSE_REQUEST) && ok;
    }

    if (second > 0)
        ok = gui_server_close_window(pid, (uint32_t)second) == -9 && ok;
    ok = gui_server_close_window(pid, (uint32_t)first) == 0 && ok;
    ok = gui_server_poll_event(pid, (uint32_t)first, &((vanta_gui_event_t){0})) == -9 && ok;

    serial_write(ok ?
        "VANTAOS_GUI_INPUT_REGRESSION_OK\n" :
        "VANTAOS_GUI_INPUT_REGRESSION_FAIL\n");
}

static volatile uint32_t gui_wait_probe_window;
static volatile uint32_t gui_wait_probe_coordinator_pid;
static volatile uint32_t gui_wait_probe_coordinator_done;
static volatile uint32_t gui_wait_probe_phase;
static volatile uint32_t gui_wait_probe_event_injected;
static volatile uint32_t gui_wait_probe_injection_attempts;
static volatile uint32_t gui_wait_probe_injection_failed;

/* Private event identity: real desktop input cannot satisfy this predicate. */
#define GUI_WAIT_PROBE_EVENT_TYPE 0xFFFFFFFEU
#define GUI_WAIT_PROBE_EVENT_VALUE 0x47554957U

static void gui_wait_probe_write_hex32(uint32_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    char buffer[8];
    for (uint32_t i = 0U; i < 8U; ++i)
    {
        buffer[7U - i] = digits[value & 0xFU];
        value >>= 4U;
    }
    serial_write_bytes(buffer, sizeof(buffer));
}

static void gui_wait_probe_coordinator_entry(void)
{
    __asm__ volatile ("sti" ::: "memory");
    uint32_t pid = process_current_pid();
    uint32_t window = 0U;
    int event_ok = 0;
    int timeout_ok = 0;

    if (graphics_is_initialized() &&
        graphics_get_width() >= 400U && graphics_get_height() >= 300U)
    {
        vanta_gui_window_request_t request = {
            .width = 240U, .height = 160U, .title = "GUI Wait Probe"
        };
        int created = gui_server_create_window(pid, &request);
        if (created <= 0)
        {
            serial_write("VANTAOS_GUI_WAIT_PROBE_WINDOW_CREATE=");
            serial_write(created == 0 ? "0\n" : "-ERR\n");
        }
        if (created > 0)
        {
            window = (uint32_t)created;
            __atomic_store_n(&gui_wait_probe_window, window,
                             __ATOMIC_RELEASE);
            __atomic_store_n(&gui_wait_probe_event_injected, 0U,
                             __ATOMIC_RELEASE);
            __atomic_store_n(&gui_wait_probe_injection_attempts, 0U,
                             __ATOMIC_RELEASE);
            __atomic_store_n(&gui_wait_probe_injection_failed, 0U,
                             __ATOMIC_RELEASE);
            vanta_gui_event_t event;
            while (gui_server_poll_event(pid, window, &event) == 1)
                ;

            /*
             * The desktop loop observes this phase and injects one event only
             * after this process is actually sleeping on the window queue.
             */
            __atomic_store_n(&gui_wait_probe_phase, 1U, __ATOMIC_RELEASE);
            int event_received = 0;
            uint32_t last_event_type = 0U;
            uint32_t last_event_value = 0U;
            for (uint32_t attempt = 0U; attempt < 8U; ++attempt)
            {
                long event_result =
                    gui_server_wait_event(pid, window, &event, 250U);
                if (event_result == 1L)
                {
                    last_event_type = event.type;
                    last_event_value = event.value;
                    if (event.type == GUI_WAIT_PROBE_EVENT_TYPE &&
                        event.value == GUI_WAIT_PROBE_EVENT_VALUE)
                    {
                        event_received = 1;
                        break;
                    }
                    /* Ignore ordinary desktop input while awaiting our probe. */
                    continue;
                }
                if (event_result == 0L)
                    continue;
                serial_write("VANTAOS_GUI_WAIT_PROBE_EVENT_RESULT=");
                serial_write(event_result == -11L ? "SLEEP_REJECTED\n" :
                             (event_result == -9L ? "WINDOW_GONE\n" :
                              "OTHER_ERROR\n"));
                break;
            }
            uint32_t injected = __atomic_load_n(
                &gui_wait_probe_event_injected, __ATOMIC_ACQUIRE);
            uint32_t injection_failed = __atomic_load_n(
                &gui_wait_probe_injection_failed, __ATOMIC_ACQUIRE);
            event_ok = event_received && injected == 2U &&
                       injection_failed == 0U;
            if (!event_ok)
            {
                serial_write("VANTAOS_GUI_WAIT_PROBE_LAST_EVENT_TYPE=0x");
                gui_wait_probe_write_hex32(last_event_type);
                serial_write(" VALUE=0x");
                gui_wait_probe_write_hex32(last_event_value);
                serial_write(" INJECTED=0x");
                gui_wait_probe_write_hex32(injected);
                serial_write(" INJECTION_FAILED=0x");
                gui_wait_probe_write_hex32(injection_failed);
                serial_write("\n");
            }

            __atomic_store_n(&gui_wait_probe_phase, 2U, __ATOMIC_RELEASE);
            long timeout_result =
                gui_server_wait_event(pid, window, &event, 50U);
            if (timeout_result != 0L)
            {
                serial_write("VANTAOS_GUI_WAIT_PROBE_TIMEOUT_RESULT=");
                serial_write(timeout_result == -11L ? "SLEEP_REJECTED\n" :
                             (timeout_result == -9L ? "WINDOW_GONE\n" :
                              "OTHER_ERROR\n"));
            }
            timeout_ok = timeout_result == 0L;
            (void)gui_server_close_window(pid, window);
        }
    }

    serial_write(event_ok ? "VANTAOS_GUI_EVENT_WAKE_OK\n" :
                             "VANTAOS_GUI_EVENT_WAKE_FAIL\n");
    serial_write(timeout_ok ? "VANTAOS_GUI_TIMEOUT_OK\n" :
                               "VANTAOS_GUI_TIMEOUT_FAIL\n");
    serial_write(event_ok && timeout_ok ?
        "VANTAOS_GUI_BLOCKING_WAIT_OK\n" :
        "VANTAOS_GUI_BLOCKING_WAIT_FAIL\n");

    __atomic_store_n(&gui_wait_probe_phase, 3U, __ATOMIC_RELEASE);
    __atomic_store_n(&gui_wait_probe_coordinator_done, 1U,
                     __ATOMIC_RELEASE);
    process_terminate_current_with_status(event_ok && timeout_ok ? 0 : 1);
    for (;;)
        __asm__ volatile ("sti; hlt" ::: "memory");
}

void os_selftest_pump_gui_wait_probe(void)
{
    if (__atomic_load_n(&gui_wait_probe_phase, __ATOMIC_ACQUIRE) != 1U ||
        __atomic_load_n(&gui_wait_probe_event_injected,
                        __ATOMIC_ACQUIRE) != 0U)
        return;

    uint32_t pid = __atomic_load_n(&gui_wait_probe_coordinator_pid,
                                   __ATOMIC_ACQUIRE);
    uint32_t window = __atomic_load_n(&gui_wait_probe_window,
                                      __ATOMIC_ACQUIRE);
    if (pid == 0U || window == 0U)
        return;

    process_t snapshot;
    if (!process_snapshot(pid, &snapshot) ||
        snapshot.state != PROCESS_SLEEPING || snapshot.wait_queue == NULL)
        return;

    uint32_t attempts = __atomic_add_fetch(
        &gui_wait_probe_injection_attempts, 1U, __ATOMIC_ACQ_REL);
    uint32_t expected = 0U;
    if (!__atomic_compare_exchange_n(&gui_wait_probe_event_injected,
                                     &expected, 1U, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;

    const vanta_gui_event_t event = {
        GUI_WAIT_PROBE_EVENT_TYPE, 0, 0, GUI_WAIT_PROBE_EVENT_VALUE, 0U
    };
    int queued = gui_server_test_queue_event(pid, window, &event);
    if (queued == 1)
    {
        /* State 2 is the success publication: it is visible only after the
           event is in the queue, while the pending wake is processed later. */
        __atomic_store_n(&gui_wait_probe_event_injected, 2U,
                         __ATOMIC_RELEASE);
        if (gui_server_test_wake_event(pid, window) != 1)
            __atomic_store_n(&gui_wait_probe_injection_failed, 1U,
                             __ATOMIC_RELEASE);
        return;
    }

    /* State 1 was only a reservation, never evidence of successful enqueue. */
    __atomic_store_n(&gui_wait_probe_event_injected, 0U,
                     __ATOMIC_RELEASE);
    if (queued < 0 || attempts >= 64U)
        __atomic_store_n(&gui_wait_probe_injection_failed, 1U,
                         __ATOMIC_RELEASE);
}

static void gui_dead_owner_cleanup_probe(void)
{
    int pid = process_create_kernel(
        "gui-cleanup-probe", process_current_pid(), scheduler_probe_entry);
    if (pid <= 0)
    {
        serial_write("VANTAOS_GUI_DEAD_OWNER_CLEANUP_FAIL_CREATE\n");
        return;
    }

    vanta_gui_window_request_t request = {
        .width = 240U,
        .height = 160U,
        .title = "Cleanup Probe"
    };
    int window = gui_server_create_window((uint32_t)pid, &request);
    if (window <= 0)
    {
        (void)process_terminate((uint32_t)pid);
        serial_write("VANTAOS_GUI_DEAD_OWNER_CLEANUP_FAIL_WINDOW\n");
        return;
    }

    if (!process_terminate((uint32_t)pid))
    {
        (void)gui_server_close_window((uint32_t)pid, (uint32_t)window);
        serial_write("VANTAOS_GUI_DEAD_OWNER_CLEANUP_FAIL_TERMINATE\n");
        return;
    }

    gui_server_cleanup_dead_windows();
    vanta_gui_event_t event;
    if (gui_server_poll_event((uint32_t)pid, (uint32_t)window, &event) != -9)
    {
        (void)gui_server_close_window((uint32_t)pid, (uint32_t)window);
        serial_write("VANTAOS_GUI_DEAD_OWNER_CLEANUP_FAIL_RETAINED\n");
        return;
    }

    serial_write("VANTAOS_GUI_DEAD_OWNER_CLEANUP_OK\n");
}

static void scheduler_reschedule_request_probe(void)
{
    cpu_local_t* local = cpu_local_current();
    if (!local || local->self != local || local->online == 0U)
    {
        serial_write("VANTAOS_SCHEDULER_RESCHEDULE_REQUEST_FAIL_CPU\n");
        return;
    }

    uint32_t previous = __atomic_exchange_n(
        &local->reschedule_pending, 0U, __ATOMIC_ACQ_REL);
    scheduler_request_reschedule();
    int requested = __atomic_load_n(
        &local->reschedule_pending, __ATOMIC_ACQUIRE) == 1U;
    __atomic_store_n(&local->reschedule_pending, previous, __ATOMIC_RELEASE);

    serial_write(requested ?
        "VANTAOS_SCHEDULER_RESCHEDULE_REQUEST_OK\n" :
        "VANTAOS_SCHEDULER_RESCHEDULE_REQUEST_FAIL\n");
}

void os_selftest_initialize(void)
{
    if (!process_idle_lifecycle_probe())
        return;
    memory_selftest_initialize();
    filesystem_selftest_initialize();
    process_runtime_accounting_probe();
    process_state_transition_probe();
    process_deferred_switch_probe();
    scheduler_reschedule_request_probe();
    process_owned_terminated_reuse_probe();
    gui_focus_input_regression_probe();
    gui_dead_owner_cleanup_probe();

    if (process_create_kernel(NULL, process_current_pid(),
                              scheduler_probe_entry) != -1 ||
        process_create_kernel("invalid-entry", process_current_pid(),
                              NULL) != -1 ||
        process_create_kernel_on_cpu("invalid-cpu", process_current_pid(),
                                     scheduler_probe_entry,
                                     CPU_LOCAL_MAX) != -1 ||
        process_switch_to(0) != 0 ||
        process_switch_to(PROCESS_MAX) != 0 ||
        process_set_running(PROCESS_MAX) != 0 ||
        process_mark_ready(0) != 0 ||
        process_terminate(0) != 0 ||
        process_wake(PROCESS_MAX) != 0)
    {
        serial_write("VANTAOS_PROCESS_API_GUARDS_FAIL\n");
        return;
    }

    serial_write("VANTAOS_PROCESS_API_GUARDS_OK\n");

    int probe_pid = process_create_kernel(
        "scheduler-probe-name-that-exceeds-the-process-name-limit",
        process_current_pid(),
        scheduler_probe_entry
    );

    if (probe_pid < 0)
    {
        serial_write("VANTAOS_SCHEDULER_PROBE_CREATE_FAIL\n");
        return;
    }

    scheduler_probe_pid = (uint32_t)probe_pid;
    process_t probe;
    if (!process_snapshot(scheduler_probe_pid, &probe) ||
        probe.name[PROCESS_NAME_MAX] != '\0')
    {
        serial_write("VANTAOS_PROCESS_NAME_FAIL\n");
        return;
    }

    serial_write("VANTAOS_PROCESS_NAME_OK\n");

    if (process_create_kernel(
            "sched-reap-check",
            process_current_pid(),
            scheduler_reap_observer_entry
        ) < 0)
    {
        serial_write("VANTAOS_SCHEDULER_OBSERVER_CREATE_FAIL\n");
    }
}

int os_selftest_start_gui_wait_probe(void)
{
    /*
     * Initialize shared probe state before publishing a runnable coordinator.
     * On a single CPU, a timer interrupt may schedule the new process before
     * process_create_kernel() returns; resetting phase afterward can erase its
     * transition to the sleeping state and lose the desktop's wake injection.
     */
    __atomic_store_n(&gui_wait_probe_coordinator_done, 0U,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&gui_wait_probe_phase, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gui_wait_probe_window, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gui_wait_probe_event_injected, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gui_wait_probe_injection_failed, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&gui_wait_probe_coordinator_pid, 0U,
                     __ATOMIC_RELEASE);

    int pid = process_create_kernel("gui-wait-coordinator",
                                    process_current_pid(),
                                    gui_wait_probe_coordinator_entry);
    if (pid <= 0)
        return 0;
    __atomic_store_n(&gui_wait_probe_coordinator_pid, (uint32_t)pid,
                     __ATOMIC_RELEASE);
    return 1;
}

void os_selftest_reap_gui_wait_probe(void)
{
    if (__atomic_load_n(&gui_wait_probe_coordinator_done,
                        __ATOMIC_ACQUIRE) == 0U)
        return;
    uint32_t pid = __atomic_load_n(&gui_wait_probe_coordinator_pid,
                                   __ATOMIC_ACQUIRE);
    if (pid == 0U)
        return;

    process_t snapshot;
    if (!process_snapshot(pid, &snapshot))
    {
        __atomic_store_n(&gui_wait_probe_coordinator_pid, 0U,
                         __ATOMIC_RELEASE);
        return;
    }
    if (snapshot.state == PROCESS_TERMINATED &&
        snapshot.owner_cpu == PROCESS_CPU_UNOWNED &&
        process_reap(pid))
        __atomic_store_n(&gui_wait_probe_coordinator_pid, 0U,
                         __ATOMIC_RELEASE);
}

#endif
