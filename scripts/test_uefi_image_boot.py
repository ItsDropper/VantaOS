#!/usr/bin/env python3
"""Strict raw-image UEFI boot and USB-HID integration regression.

Boots the exact GPT image as USB mass storage through OVMF. Each profile gets
fresh firmware variables. The guest must reach the desktop, prove timer and
xHCI health, enumerate USB keyboard/mouse devices, and process injected input.
Kernel boot markers are emitted on the serial console; debugcon is reserved
for low-level diagnostics and is not the kernel marker stream.
"""
from __future__ import annotations

import json
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

IMAGE = Path("VantaOS-UEFI.img")
PROFILES = (
    ("single-core-512m", 1, "512M"),
    ("dual-core-1g", 2, "1G"),
    ("quad-core-2g", 4, "2G"),
    ("above-4g-ram", 2, "4608M"),
)
REQUIRED = (
    "VANTAOS_UEFI_LOADER_START",
    "VANTAOS_UEFI_BOOT_DEVICE_IDENTITY_READY",
    "VANTAOS_UEFI_ELF_LOADED",
    "VANTAOS_UEFI_STORAGE_POLICY_READ_ONLY",
    "VANTAOS_UEFI_EXIT_BOOT_SERVICES_OK",
    "VANTAOS_UEFI_KERNEL_HANDOFF",
    "VANTAOS_UEFI_KERNEL_ENTRY",
    "VANTAOS_UEFI_BOOT_INFO_READY",
    "VANTAOS_XHCI_CONTROLLER_ONLINE",
    "VANTAOS_XHCI_RESET_QUIET_PERIOD_COMPLETE",
    "VANTAOS_XHCI_HID_COMPLETION_MATCHED",
    "VANTAOS_XHCI_HID_REPORT_RECEIVED",
    "VANTAOS_USB_HID_KEYBOARD_ONLINE",
    "VANTAOS_USB_HID_MOUSE_ONLINE",
    "VANTAOS_DESKTOP_INPUT_LOOP_ONLINE",
    "VANTAOS_BOOT_OK",
    "VANTAOS_IRQ_TIMER_OK",
    "VANTAOS_DEVICE_IO_WORKER_READY",
    "VANTAOS_DESKTOP_WATCHDOG_REGISTERED",
    "VANTAOS_USB_HID_KEYBOARD_INPUT_OK",
    "VANTAOS_USB_HID_MOUSE_INPUT_OK",
)
FORBIDDEN = (
    "VANTAOS_UEFI_LOADER_FAIL",
    "VANTAOS_UEFI_BOOT_INFO_FAIL",
    "VANTAOS_BOOT_INFO_NORMALIZATION_FAIL",
    "VANTAOS_SMP_INIT_FATAL_FAIL",
    "VANTAOS_SMP_SCHEDULER_INIT_FATAL_FAIL",
    "VANTAOS_PROCESS_INIT_FATAL_FAIL",
    "VANTAOS_PROCESS_BOOT_ATTACH_FATAL_FAIL",
    "VANTAOS_DEVICE_IO_WORKER_CREATE_FAILED",
    "VANTAOS_DEVICE_IO_WORKER_PARENT_INVALID",
    "VANTAOS_XHCI_CONTROLLER_INIT_FAILED",
    "VANTAOS_XHCI_CONTROLLER_NOT_FOUND",
    "VANTAOS_XHCI_BIOS_OWNERSHIP_TIMEOUT",
    "VANTAOS_IRQ_TIMER_SILENT",
    "VANTAOS_IRQ_TIMER_DEAD_POLLING_MODE",
    "VANTAOS_DESKTOP_WATCHDOG_EXPIRED",
    "VANTAOS_DESKTOP_WATCHDOG_CREATE_FAILED",
    "VANTAOS_DESKTOP_WATCHDOG_REGISTER_FAILED",
)
ORDERED = (
    "VANTAOS_UEFI_LOADER_START",
    "VANTAOS_UEFI_BOOT_DEVICE_IDENTITY_READY",
    "VANTAOS_UEFI_ELF_RELOCATIONS_APPLIED",
    "VANTAOS_UEFI_ELF_LOADED",
    "VANTAOS_UEFI_EXIT_BOOT_SERVICES_OK",
    "VANTAOS_UEFI_KERNEL_HANDOFF",
    "VANTAOS_UEFI_KERNEL_ENTRY",
    "VANTAOS_UEFI_BOOT_INFO_READY",
    "VANTAOS_XHCI_CONTROLLER_ONLINE",
    "VANTAOS_USB_HID_KEYBOARD_ONLINE",
    "VANTAOS_USB_HID_MOUSE_ONLINE",
    "VANTAOS_BOOT_OK",
    "VANTAOS_IRQ_TIMER_OK",
    "VANTAOS_DESKTOP_INPUT_LOOP_ONLINE",
    "VANTAOS_DEVICE_IO_WORKER_READY",
    "VANTAOS_USB_HID_KEYBOARD_INPUT_OK",
    "VANTAOS_USB_HID_MOUSE_INPUT_OK",
)


def fail(message: str, *logs: Path) -> None:
    print(f"UEFI STRICT TEST FAILURE: {message}", file=sys.stderr)
    for path in logs:
        if path.exists():
            print(f"\n===== {path} =====", file=sys.stderr)
            print(path.read_text(errors="replace")[-30000:], file=sys.stderr)
    raise SystemExit(1)


def wait_for_text(path: Path, needle: str, process: subprocess.Popen,
                  timeout: float, logs: tuple[Path, ...]) -> str:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = path.read_text(errors="replace") if path.exists() else ""
        if needle in text:
            return text
        if process.poll() is not None:
            fail(f"QEMU exited ({process.returncode}) before {needle}", *logs)
        time.sleep(0.05)
    fail(f"timed out waiting for {needle}", *logs)
    raise AssertionError("unreachable")


def qmp_command(stream, command: str, arguments: dict | None = None,
                ident: int = 1) -> dict:
    request = {"execute": command, "id": ident}
    if arguments is not None:
        request["arguments"] = arguments
    stream.write((json.dumps(request) + "\r\n").encode())
    while True:
        line = stream.readline()
        if not line:
            raise RuntimeError(f"QMP closed while executing {command}")
        message = json.loads(line)
        if message.get("id") == ident:
            if "error" in message:
                raise RuntimeError(f"QMP {command} failed: {message['error']}")
            return message


def inject_input(qmp_path: Path) -> None:
    deadline = time.monotonic() + 10
    connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    while True:
        try:
            connection.connect(str(qmp_path))
            break
        except (FileNotFoundError, ConnectionRefusedError):
            if time.monotonic() >= deadline:
                raise RuntimeError("QEMU QMP socket did not become available")
            time.sleep(0.05)
    connection.settimeout(5)
    stream = connection.makefile("rwb", buffering=0)
    greeting = json.loads(stream.readline())
    if "QMP" not in greeting:
        raise RuntimeError(f"invalid QMP greeting: {greeting}")
    qmp_command(stream, "qmp_capabilities", ident=1)
    qmp_command(stream, "input-send-event", {
        "events": [
            {"type": "key", "data": {"key": {"type": "qcode", "data": "a"}, "down": True}},
            {"type": "key", "data": {"key": {"type": "qcode", "data": "a"}, "down": False}},
            {"type": "rel", "data": {"axis": "x", "value": 48}},
            {"type": "rel", "data": {"axis": "y", "value": 24}},
            {"type": "btn", "data": {"button": "left", "down": True}},
            {"type": "btn", "data": {"button": "left", "down": False}},
        ]
    }, ident=2)
    stream.close()
    connection.close()


def run_profile(name: str, cpus: int, memory: str,
                code: Path, vars_template: Path) -> None:
    root = Path("uefi-test-logs") / name
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True)
    vars_file = root / "OVMF_VARS.fd"
    shutil.copyfile(vars_template, vars_file)
    serial_log = root / "serial.log"
    debug_log = root / "debugcon.log"
    ovmf_log = root / "ovmf.log"
    qemu_log = root / "qemu.log"
    qmp_socket = root / "qmp.sock"
    command = [
        "qemu-system-x86_64",
        "-machine", "q35,accel=tcg",
        "-cpu", "max",
        "-m", memory,
        "-smp", str(cpus),
        "-drive", f"if=pflash,format=raw,readonly=on,file={code}",
        "-drive", f"if=pflash,format=raw,file={vars_file}",
        "-drive", f"if=none,id=vantadisk,format=raw,file={IMAGE.resolve()}",
        "-device", "qemu-xhci,id=xhci",
        "-device", "usb-storage,bus=xhci.0,drive=vantadisk,bootindex=1",
        "-device", "usb-kbd,bus=xhci.0",
        "-device", "usb-mouse,bus=xhci.0",
        "-boot", "menu=on,strict=on",
        "-display", "none",
        "-serial", f"file:{serial_log}",
        "-chardev", f"file,id=ovmfdebug,path={ovmf_log}",
        "-device", "isa-debugcon,iobase=0x402,chardev=ovmfdebug",
        "-chardev", f"file,id=vantadebug,path={debug_log}",
        "-device", "isa-debugcon,iobase=0xe9,chardev=vantadebug",
        "-qmp", f"unix:{qmp_socket},server=on,wait=off",
        "-monitor", "none",
        "-no-reboot",
        "-no-shutdown",
        "-d", "guest_errors,cpu_reset",
        "-D", str(qemu_log),
    ]
    print(f"[{name}] starting exact raw image ({cpus} CPU, {memory}, TCG)")
    with open(root / "qemu.stdout", "wb") as output:
        process = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT)
        logs = (debug_log, serial_log, ovmf_log, qemu_log, root / "qemu.stdout")
        try:
            wait_for_text(serial_log, "VANTAOS_BOOT_OK", process, 150, logs)
            wait_for_text(serial_log, "VANTAOS_IRQ_TIMER_OK", process, 5, logs)
            wait_for_text(serial_log, "VANTAOS_DEVICE_IO_WORKER_READY", process, 10, logs)
            wait_for_text(serial_log, "VANTAOS_USB_HID_KEYBOARD_ONLINE", process, 10, logs)
            wait_for_text(serial_log, "VANTAOS_USB_HID_MOUSE_ONLINE", process, 10, logs)
            inject_input(qmp_socket)
            wait_for_text(serial_log, "VANTAOS_USB_HID_KEYBOARD_INPUT_OK", process, 8, logs)
            wait_for_text(serial_log, "VANTAOS_USB_HID_MOUSE_INPUT_OK", process, 8, logs)
            time.sleep(1)
            output_text = serial_log.read_text(errors="replace")
            output_lines = [line.strip() for line in output_text.splitlines()]
            paging_modes = [
                marker for marker in (
                    "VANTAOS_PAGING_4LEVEL_ENABLED",
                    "VANTAOS_PAGING_LA57_ENABLED",
                ) if marker in output_lines
            ]
            if len(paging_modes) != 1:
                fail(f"expected exactly one paging mode marker, got {paging_modes}", *logs)
            if not (
                "VANTAOS_UEFI_GRAPHICS_READY" in output_lines or
                "VANTAOS_UEFI_GRAPHICS_UNAVAILABLE_OPTIONAL" in output_lines
            ):
                fail("UEFI GOP availability was not reported", *logs)
            for marker in REQUIRED:
                if marker not in output_lines:
                    fail(f"missing required standalone marker {marker}", *logs)
            import re
            load_base_match = re.search(
                r"^VANTAOS_UEFI_ELF_LOAD_BASE=([0-9A-Fa-f]{16})$",
                output_text, re.MULTILINE
            )
            relocation_match = re.search(
                r"^VANTAOS_UEFI_ELF_RELOCATIONS_APPLIED=([0-9A-Fa-f]{16})$",
                output_text, re.MULTILINE
            )
            if not load_base_match or not relocation_match:
                fail("missing PIE load-base or relocation-application diagnostics", *logs)
            load_base = int(load_base_match.group(1), 16)
            relocation_count = int(relocation_match.group(1), 16)
            if load_base == 0x04000000 or load_base >= 0x40000000:
                fail(f"kernel was not loaded at a relocatable below-1-GiB address: {load_base:#x}", *logs)
            if relocation_count == 0:
                fail("UEFI kernel did not exercise any ELF relative relocations", *logs)
            if name == "above-4g-ram" and "VANTAOS_UEFI_USABLE_MEMORY_ABOVE_4G" not in output_lines:
                fail("UEFI firmware did not expose a memory descriptor above 4 GiB", *logs)
            if name == "above-4g-ram" and "VANTAOS_PMM_HIGH_MEMORY_OK" not in output_lines:
                fail("PMM could not allocate, access, and free RAM above 4 GiB", *logs)
            usb_devices = [line for line in output_lines if line.startswith("VANTAOS_HW_USB_DEVICE ")]
            if len(usb_devices) < 3:
                fail(f"expected USB mass-storage, keyboard and mouse enumeration; saw {len(usb_devices)} USB devices", *logs)
            if output_lines.count("VANTAOS_XHCI_HID_COMPLETION_MATCHED") < 2:
                fail("keyboard and mouse HID transfer completions were not both observed", *logs)
            if output_lines.count("VANTAOS_XHCI_HID_REPORT_RECEIVED") < 2:
                fail("keyboard and mouse HID reports were not both received", *logs)
            for marker in FORBIDDEN:
                if marker in output_text:
                    fail(f"forbidden failure marker observed: {marker}", *logs)
            import re
            failure_markers = re.findall(
                r"^VANTAOS_[A-Z0-9_]*(?:_FAIL|_FAILED|_TIMEOUT)(?:\b|$)",
                output_text, re.MULTILINE
            )
            if failure_markers:
                fail(f"failure diagnostics observed: {failure_markers}", *logs)
            ownership_ok = (
                "VANTAOS_XHCI_OS_OWNERSHIP_ACQUIRED" in output_text or
                "VANTAOS_XHCI_LEGACY_CAP_ABSENT" in output_text
            )
            if not ownership_ok:
                fail("xHCI firmware ownership was neither acquired nor proven unnecessary", *logs)
            def marker_position(marker: str) -> int:
                for index, line in enumerate(output_lines):
                    if line == marker or line.startswith(marker + "="):
                        return index
                fail(f"missing ordered boot milestone {marker}", *logs)
                raise AssertionError("unreachable")

            positions = [marker_position(marker) for marker in ORDERED]
            if positions != sorted(positions):
                fail("boot milestones appeared out of order", *logs)
            if output_lines.count("VANTAOS_BOOT_OK") != 1:
                fail("boot completion marker was not emitted exactly once", *logs)
            if output_lines.count("VANTAOS_USB_HID_KEYBOARD_INPUT_OK") != 1:
                fail("keyboard input proof was not exactly once", *logs)
            if output_lines.count("VANTAOS_USB_HID_MOUSE_INPUT_OK") != 1:
                fail("mouse input proof was not exactly once", *logs)
            if process.poll() is not None:
                fail(f"QEMU exited after boot ({process.returncode})", *logs)
            print(f"[{name}] PASS: boot, timer, xHCI, USB HID enumeration and injected keyboard/mouse input; logs: {root}")
        except Exception as error:
            fail(str(error), *logs)
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)


def main() -> None:
    if not IMAGE.is_file() or IMAGE.stat().st_size == 0:
        fail(f"missing image {IMAGE}")
    code = Path(sys.argv[1]).resolve()
    vars_template = Path(sys.argv[2]).resolve()
    if not code.is_file() or not vars_template.is_file():
        fail("OVMF code or variable template is missing")
    for profile in PROFILES:
        run_profile(*profile, code, vars_template)
    print("ALL STRICT RAW-IMAGE UEFI PROFILES PASSED")


if __name__ == "__main__":
    main()
