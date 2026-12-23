/*
 * Copyright (c) 2026 ItsDropper
 *
 * This file is part of VantaOS and is licensed under the MIT License.
 * See the LICENSE file in the project root for the full license text.
 */

#include "panic.h"
#include "ktrace.h"
#include "panic_format.h"
#include "cpu_local.h"

#include "graphics.h"
#include "interrupts.h"
#include "terminal.h"
#include "process.h"
#include "paging.h"
#include "vm_fault.h"
#include "fault_trace.h"
#include "apic.h"
#include "serial.h"
#include "selftest/user_mode_selftest.h"

static volatile uint32_t panic_broadcast_active;

static int panic_broadcast_begin(void)
{
    return __atomic_exchange_n(&panic_broadcast_active, 1U,
                               __ATOMIC_ACQ_REL) == 0U;
}

/*
 * Stop peers only after the local panic report is complete. Freezing a peer
 * while it owns a console/serial/graphics lock could deadlock panic reporting.
 */
static void panic_broadcast_stop_peers(void)
{
    /*
     * Do not log after broadcasting: a peer may have been stopped while
     * holding a serial lock, and logging here could deadlock the panic CPU.
     */
    if (apic_is_enabled())
        (void)apic_send_nmi_all();
}

static const char* panic_exception_name(unsigned int number)
{
    return panic_format_exception_name(number);
}

static __attribute__((noreturn)) void panic_halt(void)
{
    __asm__ volatile ("cli");
    for (;;)
        __asm__ volatile ("hlt");
}

_Noreturn void kernel_panic_halt_all(void)
{
    __asm__ volatile ("cli" ::: "memory");
    if (panic_broadcast_begin())
    {
        ktrace_emit(KTRACE_EVENT_PANIC, KTRACE_CPU_UNKNOWN, 0U, 0U);
        ktrace_dump_serial(8U);
        serial_write("VANTAOS_SMP_FATAL_HALT\n");
        panic_broadcast_stop_peers();
    }
    panic_halt();
}

static void panic_serial_hex(uint64_t value)
{
    char buffer[19];
    panic_format_hex64(buffer, value);
    serial_write(buffer);
}

static void panic_serial_report(const char* reason, unsigned int number,
                                const struct exception_frame* frame,
                                uintptr_t fault_address, int has_fault_address)
{
    serial_write("VANTAOS_KERNEL_PANIC_BEGIN\n");
    serial_write("VANTAOS ENCOUNTERED A FATAL ERROR\nReason: ");
    serial_write(reason ? reason : "Unknown kernel failure");
    serial_write("\nCPU/APIC ID: ");
    const cpu_local_t* cpu = cpu_local_current();
    if (cpu && cpu->self == cpu) panic_serial_hex(cpu->apic_id);
    else serial_write("unavailable");
    serial_write("\nException: ");
    serial_write(number == 0xFFFFFFFFU ? "Kernel panic" : panic_exception_name(number));
    serial_write("\n");
    if (frame)
    {
        serial_write("RIP="); panic_serial_hex(frame->rip);
        serial_write(" RSP="); panic_serial_hex(exception_frame_interrupted_rsp(frame));
        serial_write(" RBP="); panic_serial_hex(frame->rbp);
        serial_write(" ERROR="); panic_serial_hex(frame->error_code);
        serial_write(" CS="); panic_serial_hex(frame->cs);
        serial_write(" RFLAGS="); panic_serial_hex(frame->rflags);
        serial_write("\nRAX="); panic_serial_hex(frame->rax);
        serial_write(" RBX="); panic_serial_hex(frame->rbx);
        serial_write(" RCX="); panic_serial_hex(frame->rcx);
        serial_write(" RDX="); panic_serial_hex(frame->rdx);
        serial_write("\n");
    }
    if (has_fault_address)
    {
        serial_write("FAULT_ADDRESS=");
        panic_serial_hex(fault_address);
        serial_write("\n");
    }
    serial_write("VANTAOS_KERNEL_PANIC_END\n");
}

void kernel_panic(
    const char* reason,
    unsigned int exception_number,
    struct exception_frame* frame,
    uintptr_t fault_address,
    int has_fault_address
)
{
    __asm__ volatile ("cli");
    if (!panic_broadcast_begin())
        panic_halt();

    ktrace_emit(KTRACE_EVENT_PANIC, KTRACE_CPU_UNKNOWN,
                exception_number, has_fault_address ? fault_address : 0U);
    panic_serial_report(reason, exception_number, frame, fault_address, has_fault_address);
    ktrace_dump_serial(12U);

    if (!graphics_is_initialized())
    {
        terminal_reset();
        terminal_write("\nVANTAOS ENCOUNTERED A FATAL ERROR\n\n");
        terminal_write("The kernel stopped because a fatal error was detected.\n");
        terminal_write("Reason: ");
        terminal_write(reason ? reason : "Unknown kernel failure");
        terminal_write("\n");

        if (exception_number != 0xFFFFFFFFU)
        {
            terminal_write("Exception: ");
            terminal_write(panic_exception_name(exception_number));
            terminal_write("\n");
        }

        terminal_write("Current PID: ");
        terminal_write_hex(process_current_pid());
        terminal_write("\n");

        if (frame)
        {
            terminal_write("Error Code: ");
            terminal_write_hex(frame->error_code);
            terminal_write("\nEIP: ");
            terminal_write_hex(frame->eip);
            terminal_write("\nCS: ");
            terminal_write_hex(frame->cs);
            terminal_write("\nEFLAGS: ");
            terminal_write_hex(frame->eflags);
            terminal_write("\n");
        }

        terminal_write("\nSYSTEM HALTED\n");
        panic_broadcast_stop_peers();
        panic_halt();
    }

    int width = (int)graphics_get_width();
    int height = (int)graphics_get_height();

    if (!graphics_panic_prepare())
    {
        panic_broadcast_stop_peers();
        panic_halt();
    }

    graphics_clear(0x008A1018);

    int x = width >= 900 ? 64 : 28;
    int y = height >= 600 ? 42 : 24;

    graphics_draw_text(
        x, y,
        "VANTAOS ENCOUNTERED A FATAL ERROR",
        0x00F2F5F8, 2
    );

    graphics_draw_text(
        x, y + 28,
        "The kernel stopped because a fatal error was detected.",
        0x00C7CFD7, 1
    );

    graphics_fill_rect(
        x, y + 48,
        width - x * 2,
        1,
        0x00384048
    );

    graphics_draw_text(
        x, y + 68,
        "WHAT HAPPENED",
        0x00F2F5F8, 1
    );

    graphics_draw_text(
        x, y + 84,
        reason ? reason : "Unknown kernel failure",
        0x00C7CFD7, 1
    );

    graphics_draw_text(x, y + 100, "CPU / APIC ID", 0x00FFB4A2, 1);
    const cpu_local_t* panic_cpu = cpu_local_current();
    if (panic_cpu && panic_cpu->self == panic_cpu)
    {
        char cpu_text[19];
        panic_format_hex64(cpu_text, panic_cpu->apic_id);
        graphics_draw_text(x + 104, y + 100, cpu_text, 0x00FFFFFF, 1);
    }
    else
        graphics_draw_text(x + 104, y + 100, "unavailable", 0x00FFFFFF, 1);

    fault_trace_draw(
        x,
        y + 120,
        width - x * 2,
        exception_number,
        frame,
        fault_address,
        has_fault_address
    );

    graphics_draw_text(
        x,
        height - 54,
        "THE SYSTEM CANNOT SAFELY CONTINUE",
        0x00F2F5F8, 1
    );

    graphics_draw_text(
        x,
        height - 38,
        "Restart VantaOS. Diagnostic output is also available on serial.",
        0x008E9AA5, 1
    );

    panic_broadcast_stop_peers();
    panic_halt();
}

/*
 * Returns 1 when a user page fault was resolved and the faulting instruction
 * must be restarted directly (no reschedule); 0 for every other outcome.
 */
int exception_handler(
    unsigned int exception_number,
    struct exception_frame* frame
)
{
    /* Panic-broadcast NMIs must halt immediately, including when the peer was
       running CPL3. Do this before test recovery or user-process termination. */
    if (exception_number == 2U &&
        __atomic_load_n(&panic_broadcast_active, __ATOMIC_ACQUIRE) != 0U)
        panic_halt();

    /*
     * Capture CR2 before anything that could itself fault or be preempted by
     * another fault. Meaningful only for vector 14.
     */
    uintptr_t captured_cr2 = 0;
    if (exception_number == 14U)
        __asm__ volatile ("mov %%cr2, %0" : "=r"(captured_cr2));

    /*
     * NMI, double fault, and machine check are not recoverable application
     * exceptions. Their origin may be CPL3, but the condition is system-wide
     * and must never be hidden by the user-process fault-containment path.
     */
    const int fatal_machine_exception =
        exception_number == 8U || exception_number == 18U;

    if (!fatal_machine_exception &&
        user_mode_selftest_handle_exception(exception_number, frame))
        return 0;

    /*
     * A fault in CPL3 belongs to the process, not the kernel. The assembly
     * return path detects the user CS, schedules away, and reclaims this
     * address space only after switching CR3 and RSP. NMI is excluded because
     * it is asynchronous and must not be attributed to the interrupted task.
     */
    if (!fatal_machine_exception && exception_number != 2U &&
        frame && (frame->cs & 3U) == 3U)
    {
        paging_address_space_t* fault_address_space =
            paging_get_current_address_space();
        vm_fault_class_t fault_class = VM_FAULT_NO_REGION;
        int fault_oom = 0;

        if (exception_number == 14U)
        {
            /*
             * Demand paging: a valid, non-present access inside a reserved
             * region is satisfied here and the instruction is restarted.
             * Everything else (no region, guard, protection violation,
             * reserved bit) falls through to process termination.
             */
            vm_fault_result_t resolved = vm_handle_user_fault(
                fault_address_space, captured_cr2, frame->error_code,
                &fault_class);
            if (resolved == VM_FAULT_RESOLVED)
                return 1;
            fault_oom = (resolved == VM_FAULT_OUT_OF_MEMORY);
        }

        /*
         * A fault from ring 3 holds no kernel locks, so blocking on the
         * process-table lock is safe and cannot be starved into a panic.
         */
        int terminated = process_terminate_current_user_with_status(
            fault_address_space, fault_oom ? -12 : -1);
        if (terminated)
        {
            serial_write("VANTAOS_USER_PROCESS_FAULT_PID=");
            panic_serial_hex(process_current_pid());
            serial_write(" RIP=");
            panic_serial_hex(frame->rip);
            serial_write(" EXCEPTION=");
            panic_serial_hex(exception_number);
            if (exception_number == 14U)
            {
                serial_write(" CR2=");
                panic_serial_hex(captured_cr2);
                serial_write(" ERR=");
                panic_serial_hex(frame->error_code);
                serial_write(" CLASS=");
                serial_write(vm_fault_class_name(fault_class));
            }
            serial_write("\n");
            serial_write("VANTAOS_USER_PROCESS_FAULT\n");
            if (exception_number == 6U)
                serial_write("VANTAOS_USER_PROCESS_FAULT_UD\n");
            else if (exception_number == 14U)
            {
                if ((frame->error_code & 0x10U) != 0U)
                    serial_write("VANTAOS_USER_PROCESS_FAULT_NX\n");
                else if ((frame->error_code & 0x7U) == 0x7U)
                    serial_write("VANTAOS_USER_PROCESS_FAULT_WRITE_PROTECT\n");
                else if ((frame->error_code & 0x5U) == 0x4U)
                    serial_write("VANTAOS_USER_PROCESS_FAULT_UNMAPPED\n");

                if (fault_oom)
                    serial_write("VANTAOS_USER_PROCESS_FAULT_OOM\n");
                else if (fault_class == VM_FAULT_GUARD)
                    serial_write("VANTAOS_USER_PROCESS_FAULT_STACK_GUARD\n");
                else if (fault_class == VM_FAULT_NO_REGION &&
                         captured_cr2 < PAGING_USER_BASE)
                    serial_write("VANTAOS_USER_PROCESS_FAULT_KERNEL_ADDRESS\n");
            }
            return 0;
        }
    }

    uintptr_t fault_address = 0;
    int has_fault_address = 0;

    if (exception_number == 14)
    {
        __asm__ volatile (
            "mov %%cr2, %0"
            : "=r"(fault_address)
        );
        has_fault_address = 1;
    }

    kernel_panic(
        exception_number < 31 ?
            panic_format_exception_name(exception_number) :
            "Unknown CPU exception",
        exception_number,
        frame,
        fault_address,
        has_fault_address
    );

    __builtin_unreachable();
}
