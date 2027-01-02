# Testing and verification

This document distinguishes what automation actually checks from what is still untested. A green CI run means the listed assertions passed; it does not prove every code path or every hardware configuration works.

## I/O APIC redirection masking (host-side)

`scripts/test_apic_ioapic.c` compiles the production redirection-mask helper
against a register-I/O fixture. In addition to selector bounds and preservation
of the other low-word configuration bits, it verifies that each mask write is
read back before the helper reports success. A fixture that silently drops a
write must cause the operation to fail immediately without proceeding to later
entries.

This proves the helper's fail-closed readback contract only. It does not emulate
MMIO ordering, an actual I/O APIC, interrupt delivery, local-APIC EOI handling,
or spurious interrupts. The dedicated QEMU routing/EOI matrix remains open.

## Interrupt vector registry lifecycle

`scripts/test_device_irq.c` compiles the production vector registry with `DEVICE_IRQ_TEST` and exercises vector exhaustion, registration, callback dispatch, release, and concurrent callback/release ordering. Its threaded regression holds a callback in flight while another thread closes the vector; it requires release to observe the closing state and wait until the callback exits before making the vector reusable. This validates the registry's software admission/drain protocol on the host. It does not emulate APIC delivery, prove device-side interrupt masking, or prove that a controller has drained posted MSI/MSI-X messages; each driver must establish those hardware conditions before calling release.

## Storage integration coverage

The workflow tests ATA-backed filesystem operations in the standard QEMU regression matrix and separately boots a disposable FAT32 image with only an NVMe data device attached. The NVMe-only test requires an explicit FAT32 NVMe backend marker, runs filesystem-level file write/readback, multi-cluster I/O, directory/file mutation tests, reboots using the same image, and checks the persisted probe with mcopy. This proves the filesystem operations used NVMe rather than the ATA device; the driver-only scratch test is separate. Additional disposable-image scenarios verify no-media fallback, rejection of an MBR partition that extends past device capacity, and refusal to mount when both ATA and NVMe contain valid FAT32 volumes.

FAT32 currently accepts only writable 512-byte-sector devices. Device selection mounts only when exactly one eligible device contains a valid FAT32 volume; multiple valid candidates intentionally result in no persistent mount. The no-device path must retain the in-memory namespace.

## FAT32 file-chain corruption coverage

The staged-replacement host fixture corrupts both FAT mirrors and verifies that full-file and ranged reads fail closed for invalid links, self-loops, and multi-cluster cycles. The read paths use constant-space Floyd cycle detection so a corrupt chain cannot satisfy a size-bounded read by returning the same cluster contents repeatedly. The test restores the original chain and verifies the file remains readable afterward.

## Terminal quoted path arguments

The ring-3 terminal path parser accepts one or two path operands with whitespace
preserved inside single or double quotes. Backslash escapes the following byte
in either quoted or unquoted operands. The host regression covers spaces,
tabs, UTF-8 bytes, escaped whitespace and quotes, missing operands, empty
quotes, unterminated quotes, dangling escapes, and unexpected extra operands.
This is argument parsing only; path existence and filesystem permissions are
still checked by the normal VFS calls.

## Terminal path resolution

The host regression test compiles the same `userspace/include/vanta/path.h` helper used by Terminal. It covers absolute and relative paths, repeated separators, `.` and `..` normalization, attempts to walk above root, invalid arguments, and output-buffer limits. It tests lexical normalization only; it does not prove that a path exists or that the filesystem grants access.

## ACPI root-table discovery coverage

The host regression compiles the production ACPI discovery code against a
synthetic physical-memory map. It covers the legacy 20-byte RSDP checksum,
ACPI 2.0+ extended RSDP checksums and variable lengths, valid RSDT/XSDT
selection, and fallback to a valid RSDT when the extended checksum, length,
XSDT physical pointer, XSDT signature/checksum, or XSDT entry alignment is
invalid. It also verifies discovery fails closed when neither root table is
valid. The same fixture exercises MADT/FADT/DSDT/SSDT discovery and high
physical-address firmware aliases.

This is host-side parser and mapping-contract evidence only. It does not prove
that physical firmware tables are valid on any particular machine or that
different UEFI implementations behave identically.

## Continuous integration

Workflow: [`.github/workflows/build.yml`](../../.github/workflows/build.yml)

Before compiling, CI runs `scripts/check_architecture.py` and `scripts/check_syscall_abi.py`. The latter compares public userspace syscall-number definitions with the kernel constants and dispatch cases; it is a source-contract check, not a runtime security test.

The architecture boundary check verifies that kernel entry does not depend on concrete driver headers,
that platform initialization hands off through the driver coordinator, that
network/USB/storage initialization remains owned by each subsystem, and that
all coordinator sources are registered in their corresponding Makefiles. This
check validates source ownership and ordering declarations, not runtime device
support; QEMU/OVMF and targeted hardware-driver tests remain separate evidence.

On pushes to `master`, pull requests targeting the repository, and manual workflow runs, GitHub Actions:

1. Checks out the repository on a clean Ubuntu runner.
2. Installs GCC/build tools, NASM, GRUB utilities, FAT tools, and QEMU.
3. Builds the freestanding kernel, bootable ISO, and FAT32 development image with `VANTAOS_SELF_TEST=1`.
4. Asserts that `kernel.bin`, `VantaOS.iso`, and `vantaos.img` exist and are non-empty.
5. Boots the ISO in headless QEMU with serial output captured to a log.
6. Requires all success markers, rejects any `VANTAOS_*_FAIL` marker, and requires QEMU to remain running until the smoke-test timeout.
7. Runs the GRUB/Multiboot ISO regression in three configurations: 256 MiB RAM with 1 vCPU, 512 MiB with 2 vCPUs, and 512 MiB with 4 vCPUs. Multi-vCPU runs additionally require scheduler-stress, remote-wakeup, and process-migration markers. CI waits briefly after QEMU exits so the serial log is flushed before assertions run.
8. Builds the separate UEFI system image and boots it with OVMF, requiring loader, `ExitBootServices`, kernel-handoff, and selected kernel/SMP markers.
9. Compiles the static ring-3 Terminal, Settings, and File Explorer applications with `-Werror`, installs them in the FAT32 image, and captures a graphical boot screenshot artifact. A push to `master` refreshes tracked `media/desktop.png` from that screenshot.

### VFS open-file table (host-side, multi-threaded)

`scripts/test_vfs_handles.c` links the real `fs/vfs.c` against filesystem stubs and a ticket-lock shim (`scripts/test_stubs_smp/spinlock.h`). Four host threads open and close handles concurrently and the test fails if two openers are ever given the same handle, then checks handle exhaustion, double close, and read-position tracking single-threaded. It guards the `open_files_lock` that serializes the global handle table; before that lock existed, the same test failed on every run. This validates the table's locking contract on a host; it does not exercise kernel interrupt state or the QEMU SMP scheduler.

## Notes editor save safety

Notes writes the full document to a sibling `.VANTA-TMP` file and checks all writes and close status before publishing it. When replacing an existing regular file, it first moves the original to `.VANTA-BAK`, publishes the completed temporary file, and restores the original if publication fails. Existing temporary/backup paths cause the save to stop rather than overwrite a possible recovery copy. This protects against ordinary write and rename failures; it is not a power-loss durability guarantee because the filesystem does not currently expose an fsync-style persistence contract. Save paths must stay below `/HOME/USER` and reject empty, `.`, and `..` path components.

## HTTP download regression coverage

CI compiles the same URL parser, response-header parser, and body-framing state machine used by the terminal downloader into host-side tests. The URL tests cover the downloader's expanded 383-byte request-path bound; response tests reject ambiguous or malformed framing, unsupported transfer encodings, and oversized lengths; body tests cover exact-length completion without EOF, EOF-delimited bodies, declared-length mismatches, the 8 MiB policy boundary, and 32-bit byte-counter overflow. These tests are deterministic parser/state-machine coverage, not a live network download test. The kernel download path still requires an end-to-end test against a controlled HTTP peer.

## Exception-frame layout and interrupted stack pointer

The host-only `scripts/test_exception_frame.c` regression checks the C exception-frame offsets against the x86-64 entry contract and exercises both privilege cases. With the current IDT's IST index set to zero, a same-privilege exception does not have a hardware-saved old RSP; the interrupted RSP is the address immediately after the saved RIP/CS/RFLAGS frame. A ring-3 exception changes privilege stacks, so the CPU saves the old RSP in the frame. Panic serial output and the graphical fault trace use the same helper, preventing the unused ring-0 slot from being misreported and ensuring ring-3 traces show the actual user RSP.

This is a layout/decoder regression, not a guard-page or kernel-stack-overflow test. Enabling IST on an exception gate requires revisiting this contract because IST stack switches also save the previous RSP/SS.

## Runtime assertions

| Marker | What it establishes |
| --- | --- |
| `VANTAOS_BOOT_OK` | Initialization reached the OS run path and emitted its boot marker. |
| `VANTAOS_BOOT_INFO_READY` | The live GRUB/Multiboot handoff was normalized into the versioned boot-info structure. |
| `VANTAOS_BOOT_INFO_ADAPTER_OK` | The contract magic/version/size are correct; synthetic memory ranges and framebuffer fields normalize correctly; malformed entry sizes, overflowing region ranges, and null arguments are rejected. |
| `VANTAOS_PMM_BOOT_INFO_OK` | The physical allocator consumes the normalized contract, rejects invalid boot-info pointers, preserves reserved-region precedence over overlapping usable memory, and reserves kernel and legacy metadata pages. |
| `VANTAOS_PMM_ALLOCATOR_OK` | The physical allocator is initialized; two distinct aligned frames are allocated; invalid and duplicate frees are rejected; and free/used accounting returns to baseline. |
| `VANTAOS_HEAP_ALLOCATOR_OK` | The heap is initialized; aligned allocations preserve test data; invalid and duplicate frees are rejected; and usage accounting returns to baseline. |
| `VANTAOS_PROCESS_API_GUARDS_OK` | Selected invalid process API arguments are rejected. |
| `VANTAOS_PROCESS_NAME_OK` | An overlong process name remains null-terminated at the maximum name index. |
| `VANTAOS_PROCESS_STATE_TRANSITIONS_OK` | A test process transitions through ready, running, sleeping, wake-up, and termination/reaping paths. |
| `VANTAOS_FILESYSTEM_MUTATION_OK` | The disposable FAT32 image supports creating a directory and long-named file, renaming it with a changed extension, resolving the new name, and deleting both file and empty directory. |
| `VANTAOS_FILESYSTEM_RENAME_NO_OVERWRITE_OK` | A rename to an occupied destination is rejected, preserving both the destination and staged source names and their distinct byte contents; this guards download publication against replacing an existing file. |
| `VANTAOS_FILESYSTEM_NAMESPACE_OK` | The filesystem/VFS initializes, root and standard directories can be resolved, a missing path stays missing, and root listing returns without error. |
| `VANTAOS_FAT32_NAME_GUARDS_OK` | FAT32 filename mutation rejects the invalid names covered by the focused name-guard regression. |
| `VANTAOS_USER_FILE_IO_OK` / `VANTAOS_USER_FILE_WRITE_OK` | The ring-3 smoke path validates file-descriptor read/write and bounded regular-file creation/write behavior for the test fixture. |
| `VANTAOS_USER_FILE_RANGE_IO_OK` / `VANTAOS_FAT32_MULTICLUSTER_IO_OK` | User-mode range I/O and multi-cluster FAT32 reads/writes pass the targeted smoke assertions. |
| `VANTAOS_FAT32_WRITE_READBACK_OK` / `VANTAOS_FAT32_REBOOT_PERSIST_OK` | The disposable FAT32 image passes write/readback and a second-boot persistence assertion. |
| `VANTAOS_NOTES_FILE_LOAD_OK` | Explorer launches a separately compiled ring-3 Notes test binary with the fixture file as `argv[1]`; Notes reads the file through the real VFS and verifies the complete expected contents before exiting. |
| `VANTAOS_NOTES_SAVE_ATOMIC_OK` | The Notes ring-3 E2E binary verifies home-path traversal rejection, replaces an existing file through staged write/backup/rename, reads back the exact new bytes, and checks that temporary and backup files are cleaned up. |
| `VANTAOS_EXPLORER_E2E_OK` | A separately compiled ring-3 build of the actual Explorer source exercises its dialog/key input handlers, directory listing and case-insensitive search, recursive copy, cut/move, rename and selection retention, context-menu Open hit-testing and Open With confirmation, Properties/Compress/Extract/Delete dispatch, archive round-trip, Notes-child invocation, and filesystem readback. The disposable `/EXPLORER-E2E` fixture is removed on success. |
| `VANTAOS_USER_GUI_SYSCALL_OK` | The ring-3 GUI smoke test passes its window/draw/event ABI checks, including malformed commands and invalid pointers. |
| `VANTAOS_GUI_BLOCKING_WAIT_OK` | A kernel QEMU regression blocks a real scheduled process on a window event, wakes it with a pointer event, and verifies timed wait expiration; the ring-3 GUI syscall test separately checks timeout, invalid-pointer, and timeout-bound validation. |
| `VANTAOS_SETTINGS_STORAGE_OK` | The ring-3 Settings self-test writes its expected configuration, closes it, reopens it, and verifies the readback. |
| `VANTAOS_SETTINGS_PERSIST_OK` | The Settings self-test found the expected configuration already present before rewriting it on the later boot, demonstrating the tested cross-boot persistence path. |
| `VANTAOS_DESKTOP_THEME_CONFIG_OK` | The kernel loaded the versioned desktop theme configuration from the persistent filesystem. |
| `VANTAOS_GUI_INPUT_REGRESSION_OK` | GUI selftests cover focus transitions, pointer click coordinates, queue overflow, invalid event output buffers, close requests, owner hide/restore, and theme-change notifications. |
| `VANTAOS_GUI_DEAD_OWNER_CLEANUP_OK` | A window owned by a terminated probe process is removed and its stale ID is rejected. |
| `VANTAOS_VFS_HANDLE_GUARDS_OK` | Invalid VFS read/write/close handles are rejected. |
| `VANTAOS_ARGV_STACK_OK` | The ring-3 smoke executable sees the expected argument count and validates `argv[1] = alpha` and `argv[2] = two words` from its initial stack. |
| `VANTAOS_USER_ADDRESS_SPACE_ISOLATION_OK` | Two simultaneously allocated address spaces map the same user virtual address to different physical frames; switching CR3 resolves the correct private contents, read-only versus writable permissions are distinguished, NX is observable through the page-flags API, unmapped holes are rejected, and all test frames/page tables are reclaimed. |
| `VANTAOS_ELF_VALIDATION_OK` | A zero-filled 64-byte buffer is rejected as an ELF image. |
| `VANTAOS_ELF_VALIDATION_MATRIX_OK` | The production ELF loader rejects malformed ELF header/table metadata, unsupported machine/type, invalid segment flags and ranges, bad alignment, invalid entry points, stack collisions, argument-vector violations, and an over-budget image after allocating 61 pages; every rejection must restore PMM free-frame accounting. |
| `VANTAOS_USER_PROCESS_FAULT` | The expected ring-3 fault path was reached and handled as a user-process fault rather than a kernel panic; this marker alone does not prove arbitrary-fault containment. |
| `VANTAOS_FILESYSTEM_EXEC_OK` | The FAT32-loaded user ELF reaches ring 3, performs the tested output calls, and reaches its expected completion marker. |
| `VANTAOS_SCHEDULER_PROBE_OK` | The scheduler runs the dedicated kernel-mode probe entry. |
| `VANTAOS_SCHEDULER_REAP_OK` | The observer sees the completed probe process removed from the process table. |

Kernel self-tests run inside the kernel. Separately, the workflow builds `tests/user/hello.S`, installs the ELF in the FAT32 image, and launches it through the shell's file-backed `exec` path. That user program checks its initial arguments, exercises serial/terminal output, and exits through the syscall path. These are deterministic smoke tests, not adversarial isolation tests or a general application compatibility suite.

## Demand-paging coverage

- **Host:** `scripts/test_vm_region.c` (region validation, overlap/budget, fault classification, accounting, 8-thread concurrent insertion; compiled plain and with `-fsanitize=thread`) and `scripts/test_demand_paging_structure.py` (wiring invariants; also verifies the generated ring-3 program header is current — regenerate with `python3 scripts/gen_vm_selftest_programs.py os/selftest/vm_selftest_programs.h`, which needs `nasm`).
- **QEMU:** `os/selftest/demand_paging_selftest.c` runs real ring-3 programs (`kernel/selftest/vm/*.asm`) and asserts per-process exit status, demand-fault count, last fault class/address/error code and frames reclaimed, read from the process exit log rather than from anything the program prints. The page-cache teardown assertion queries references for a uniquely patterned test page instead of comparing the global active-mapping count, which can legitimately change while other processes run. The optional Explorer E2E image is skipped only when a minimal/no-storage fixture omits the optional image; normal GRUB and UEFI images still require its success marker. It emits one `VANTAOS_VM_<CASE>_OK` marker per case and `VANTAOS_VM_DEMAND_PAGING_OK` only when all passed; the full set is required in the GRUB matrix (1/2/4 vCPUs) and the UEFI/OVMF run. The `RUNTIME_MAPPING` case issues real ring-3 `mmap`, middle-punch/head/tail `munmap`, remapping, and `brk` grow/shrink/regrow calls, then checks syscall success, nine demand faults, and zero demand frames left resident after explicit release.
- Allocation-failure injection (`vm_fault_inject_alloc_failures`) is test-only and scoped to a virtual-address window so unrelated processes cannot consume it.

## NVX (NVIDIA GPU driver) checks

Workflow: [`.github/workflows/nvx-tests.yml`](../../.github/workflows/nvx-tests.yml). Host-only; no GPU is involved.

| Check | What it asserts | What it does not prove |
| --- | --- | --- |
| Strict-warning builds of NVX sources | Sources compile with `-std=c11 -Wall -Wextra -Werror` | Kernel link or runtime behavior |
| `scripts/test_nvx_*.c`, `test_gpu_*.c` | Parsers, encoders, state machines and rollback paths against synthetic inputs and known answers | Real device behavior |
| `scripts/test_nvx_fw_manifest.c` | SHA-256 against NIST vectors; manifest verification fails closed | NVIDIA signatures |
| `scripts/test_nvx_vbios_prom.c` | IFR v1/v3 and PCI ROM chain parsing, failure modes | Any real VBIOS layout |
| `scripts/test_nvx_wpr_policy.c` | WPR/heap policy arithmetic against independently derived answers | That the policy matches the firmware (hypothesis) |
| `scripts/nvx_knowledge.py check` | Knowledge database is well-formed; every fact has provenance | Facts are true |
| `scripts/nvx_knowledge.py gen-survey --check` | Generated `nvx_survey_table.h` is up to date | |
| Survey analyzer good/bad logs | The analyzer confirms, contradicts and rejects truncated logs correctly | |

## Documentation checks

`python3 scripts/check_doc_links.py` verifies every relative Markdown link and
in-page anchor under `docs/` and the repository root; CI runs it via
[`.github/workflows/docs.yml`](../../.github/workflows/docs.yml). It does not
fetch external URLs or judge accuracy.

## Run locally

On a compatible Linux development environment with the packages listed in the README:

```sh
VANTAOS_SELF_TEST=1 ./build.sh
```

Then boot headless and capture serial output:

```sh
timeout 12s qemu-system-x86_64 \
  -machine pc -m 256M \
  -drive file=VantaOS.iso,media=cdrom,format=raw \
  -drive file=vantaos.img,if=ide,format=raw \
  -boot order=d -display none \
  -serial file:boot.log -monitor none -no-reboot
```

Exit code 124 from `timeout` is expected for this smoke test: the guest is expected to remain alive through the test window. After QEMU exits, allow its serial file to flush before checking the markers. An earlier exit, missing marker, or failure marker is a test failure. Inspect `boot.log` when debugging.

## UEFI boot test

The workflow also builds `VantaOS-UEFI.img` and boots it with OVMF. The image contains the removable-media entry point at `EFI/BOOT/BOOTX64.EFI` and the separate `kernel-uefi.elf` at `EFI/VANTA/KERNEL.ELF`.

The UEFI smoke test requires serial markers proving that the loader started, validated and loaded the ELF64 kernel, successfully called `ExitBootServices`, transferred control to the UEFI kernel entry, validated the normalized handoff, and reached `VANTAOS_BOOT_OK`. The original GRUB ISO tests still run independently in the 1-, 2-, and 4-vCPU matrix described above.

This test does not yet establish physical-hardware compatibility or complete removal of legacy Multiboot-shaped metadata from OS services. GRUB remains the fallback until the UEFI path is repeatedly green and malformed-ELF regression tests are added.

## Unicode FAT32 long filenames

The strict FAT32 LFN host regression validates canonical UTF-8 decoding into UTF-16 code units, supplementary-plane surrogate pairs, the 255-byte path ABI and 255-code-unit on-disk limit, and rejection of overlong, truncated, surrogate, out-of-range, control, forbidden-character, and trailing-dot/space inputs. The in-memory FAT32 device regression creates and writes a mixed-script filename, remounts and reads it back, renames it, and creates a nested Unicode directory and file. Lookup compares non-ASCII UTF-8 bytes exactly; Unicode case folding and normalization are intentionally not implemented.

## FAT32 staged whole-file replacement

The host-only `scripts/test_fat32_staged_replace.c` test mounts a disposable in-memory FAT32 volume through a fault-injected block-device stub. It verifies that a data-write failure before the directory-entry commit preserves the previous file contents, that a failed directory-sector flush retains both potentially reachable chains, and that a later successful replacement reclaims the now-obsolete chain. This validates the staged software ordering and conservative error handling. It does not simulate power loss between arbitrary sector writes, provide a journal, or prove crash-atomic FAT mirror updates.

## FAT32 corrupt-chain regressions

The in-memory disk fixture corrupts both FAT mirrors to verify that file reads and range reads return errors for invalid next-cluster markers. It also constructs a directory with no end marker and a self-referential FAT chain, verifies enumeration terminates with an error rather than looping forever, restores the fixture, and confirms the empty directory remains removable. These tests exercise malformed media without touching a host disk.


The in-memory FAT32 device regression moves regular files and directory subtrees between directories, verifies file contents before and after remount, and checks that a moved directory's on-disk \`..\` entry follows its new parent. It rejects occupied destinations and attempts to move a directory into itself or a descendant. The implementation publishes the destination before updating directory ancestry and unlinking the old name; ambiguous failures may leave duplicate names, but do not deliberately free or orphan the moved object's cluster chain. This remains non-journaled and is not a power-loss atomic transaction.

## VFS open-file operation lifetime

The host-only `scripts/test_vfs_handles.c` test blocks backend reads and writes with a condition-variable gate while another thread attempts I/O, close, and slot allocation on the same global handle. The active operation must retain the slot, competing I/O and close must fail without advancing or freeing it, and the next sequential operation must observe the exact updated offset. Reopening after a completed close must start at offset zero. The test also retains the existing four-thread open/close stress and slot-exhaustion checks. VFS uses a non-blocking per-handle reservation: callers retry a same-handle operation or close that returns `-1`; no spinlock is held across filesystem I/O.

## What is not yet covered

- Exhaustive process-state combinations, sustained preemption stress, race conditions, or long-duration stability.
- Invalid syscall-pointer fuzzing, fault containment for arbitrary user programs, and adversarial process-to-process isolation tests beyond the deterministic two-address-space regression.
- Exhaustive malformed ELF program-header combinations, overlapping-segment cases, integer-boundary fuzzing, and injected allocator-failure coverage.
- Physical-memory-map malformed-entry/overflow fuzzing, allocator fragmentation, allocation-failure recovery, and long-duration memory-pressure tests.
- Exhaustive filesystem corruption and power-loss recovery; the CI persistence marker covers only the tested disposable-image round trip.
- Pixel-level desktop correctness, end-to-end scripted mouse/keyboard interaction with the ring-3 apps, display modes, and full visual regression tests.
- Real-device compatibility, USB/HID edge cases, NICs, Wi-Fi, audio, GPU acceleration, sleep/resume, and firmware variations.
- Security auditing, fuzzing, sanitizers suitable for this freestanding target, and formal verification.

The next useful test increments are end-to-end interaction tests for ring-3 apps and copy/move/archive round-trips, malformed ELF and user-fault containment tests, allocation-failure recovery, repeated scheduler stress, and focused page-table/memory-manager invariants. Tests should be added alongside each new subsystem instead of relying on a single boot marker.


The in-memory FAT32 device regression moves regular files and directory subtrees between directories, verifies file contents before and after remount, and checks that a moved directory's on-disk \`..\` entry follows its new parent. It rejects occupied destinations and attempts to move a directory into itself or a descendant. The implementation publishes the destination before updating directory ancestry and unlinking the old name; ambiguous failures may leave duplicate names, but do not deliberately free or orphan the moved object's cluster chain. This remains non-journaled and is not a power-loss atomic transaction.

## VFS open-file operation lifetime

The host-only `scripts/test_vfs_handles.c` test blocks backend reads and writes with a condition-variable gate while another thread attempts I/O, close, and slot allocation on the same global handle. The active operation must retain the slot, competing I/O and close must fail without advancing or freeing it, and the next sequential operation must observe the exact updated offset. Reopening after a completed close must start at offset zero. The test also retains the existing four-thread open/close stress and slot-exhaustion checks. VFS uses a non-blocking per-handle reservation: callers retry a same-handle operation or close that returns `-1`; no spinlock is held across filesystem I/O.

## What is not yet covered

- Exhaustive process-state combinations, sustained preemption stress, race conditions, or long-duration stability.
- Invalid syscall-pointer fuzzing, fault containment for arbitrary user programs, and adversarial process-to-process isolation tests beyond the deterministic two-address-space regression.
- Exhaustive malformed ELF program-header combinations, overlapping-segment cases, integer-boundary fuzzing, and injected allocator-failure coverage.
- Physical-memory-map malformed-entry/overflow fuzzing, allocator fragmentation, allocation-failure recovery, and long-duration memory-pressure tests.
- Exhaustive filesystem corruption and power-loss recovery; the CI persistence marker covers only the tested disposable-image round trip.
- Pixel-level desktop correctness, end-to-end scripted mouse/keyboard interaction with the ring-3 apps, display modes, and full visual regression tests.
- Real-device compatibility, USB/HID edge cases, NICs, Wi-Fi, audio, GPU acceleration, sleep/resume, and firmware variations.
- Security auditing, fuzzing, sanitizers suitable for this freestanding target, and formal verification.

The next useful test increments are end-to-end interaction tests for ring-3 apps and copy/move/archive round-trips, malformed ELF and user-fault containment tests, allocation-failure recovery, repeated scheduler stress, and focused page-table/memory-manager invariants. Tests should be added alongside each new subsystem instead of relying on a single boot marker.


## Process interrupt-frame stack bounds

The host regression for `process_stack_frame_bounds_valid()` exercises the
same bounds predicate used by `process_stack_is_valid_locked()` before the
scheduler reads a saved context. It checks the exact minimum extent for a
ring-0 frame (19 qwords) and a ring-3 frame (21 qwords, including saved RSP
and SS), as well as truncated frames, pointers below the stack, misalignment,
unknown code selectors, invalid ranges, and near-`UINTPTR_MAX` arithmetic.

This validates the bounds of an already-saved scheduler frame. It does not
detect a stack overflow before a frame is saved and does not provide guard
pages or canaries; those remain separate kernel-stack hardening work.
