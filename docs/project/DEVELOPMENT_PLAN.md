# VantaOS Reliability Roadmap

This roadmap prioritizes a trustworthy kernel over visual features. A Windows alternative is a multi-year goal, not a delivery guarantee.

The separate [anti-cheat and Windows game compatibility plan](ANTI_CHEAT_COMPATIBILITY_PLAN.md) tracks EAC investigation, userspace compatibility, platform integrity, and vendor-approved acceptance gates. It explicitly forbids spoofing trust or claiming unsupported anti-cheat compatibility.

## Engineering rules

- Work on a feature branch and preserve the default branch and dated backup.
- Make small, reviewable changes.
- A successful compile is not proof of a successful boot.
- Record emulator evidence separately from compilation evidence.
- Do not claim user-mode isolation until privilege transitions and per-process address-space permissions are implemented and tested.
- If a test cannot run, mark it NOT RUN.
- Add success markers only after their assertions pass.

## Milestones

### M0 — Reproducible baseline
- [x] Build the kernel and ISO from a clean GitHub Actions checkout.
- [x] Boot the ISO in headless QEMU and capture serial output.
- [ ] Record compiler, assembler, linker, GRUB, and QEMU versions.
- [ ] Capture visual desktop and known crash/reboot baselines.

### M1 — Build and boot regression checks
- [x] Add CI for kernel, ISO, and disk-image creation.
- [x] Capture serial output and assert boot/process lifecycle markers.
- [x] Run QEMU smoke tests at 256 MiB and 512 MiB.
- [x] Document build, architecture, test coverage, and hardware limitations.
- [x] Split build source lists into subsystem Makefiles.
- [x] Move source code into architecture, kernel, memory, drivers, and filesystem directories.

### M1.5 — Independent UEFI boot path (implemented; further hardening planned)
- [x] Define a versioned boot-info ABI and normalize boot information for the physical memory manager; migration of every legacy consumer remains incomplete.
- [x] Keep GRUB/Multiboot as a working fallback and add a separate UEFI x86-64 entry.
- [x] Load ELF64 kernel segments, acquire the final UEFI memory map, and call `ExitBootServices` in the tested OVMF path.
- [x] Add OVMF/QEMU CI for the UEFI loader while retaining GRUB as the fallback.
- [ ] Expand malformed-ELF, memory-map boundary, and missing optional firmware-data tests.

### M2 — Process and scheduler correctness
- [x] Test selected process API guards and lifecycle transitions.
- [x] Verify a returning kernel process is reaped.
- [x] Exercise concurrent scheduler work, remote wakeups, and process migration in the multi-vCPU QEMU regression matrix.
- [x] Add host regressions for interrupt-frame layout and privilege-dependent saved-frame stack bounds; live stack-overflow detection and guard pages remain separate work.
- [ ] Expand sustained scheduling and timer-preemption stress coverage.

### M3 — Memory safety and address spaces
- [ ] Add bounds/overflow checks to mapping and frame calculations.
- [x] Add the initial per-process user address-space path and bounded ELF page mappings with write/execute permissions.
- [x] Validate user output buffers at the initial syscall boundary.
- [x] Add per-process VM regions (ELF, anonymous, stack, guard) with canonical/alignment/overflow/user-kernel and W^X validation (host-tested).
- [x] Add demand paging: lazy zero-fill frames for `.bss`, stack growth and anonymous regions, permission enforcement, recoverable-versus-protection fault classification, instruction restart, and out-of-memory containment (emulated: ring-3 QEMU suite at 1/2/4 vCPUs under GRUB; UEFI/OVMF separately validates loader and kernel handoff). See [User virtual memory and demand paging](../architecture/VIRTUAL_MEMORY.md).
- [x] Capture CR2 and the full error code, terminate only the faulting process, and reclaim its demand frames and page tables; kernel-mode faults still panic.
- [x] Add page-fault diagnostics, invalid-mapping tests, allocation-failure cleanup, and concurrent-fault coverage.
- [x] Add anonymous `mmap`/`munmap`/`brk` with run-time region removal and demand-frame release; host fixtures and the GRUB 1/2/4-vCPU ring-3 QEMU regression both cover the syscall path. See [User virtual memory and demand paging](../architecture/VIRTUAL_MEMORY.md).
- [x] Run the ring-3 `mmap`/`munmap`/`brk` regression through the GRUB CI matrix (real page-table walk, TLB shootdown, frame reclamation at 1/2/4 vCPUs). UEFI/OVMF is a separate loader/handoff smoke test, not the process-lifecycle matrix.
- [x] Split user page-table synchronization by address space; a short global lifecycle pin protects teardown while each space's PTE walks and updates use its own lock. Address-space lifecycle and concurrent-fault checks pass in the 1/2/4-vCPU QEMU matrix.
- [ ] Add file-backed lazy loading (needs a retained page cache), file-backed `mmap`, `mprotect`/`mremap`, and memory-pressure policy. Swapping and copy-on-write remain out of scope.
- [ ] Exercise page-fault handling on real hardware; nothing here is hardware-verified.

### M3.5 — Address-space capacity and process lifetime hardening (QEMU-verified)
- [x] Size the address-space pool for the maximum process table plus an in-flight ELF loader (128 roots).
- [x] Exhaust the address-space pool, reject the next allocation, verify an active page-table operation pins the object against teardown, and confirm released slots are reusable.
- [x] Require ring-3 parent/child spawn and wait completion in the GRUB QEMU regression matrix; separately exercise nested Settings spawn/wait and persistence on the 512 MiB profile. The 256 MiB profile accepts only an explicitly reported handled allocation limit.
- [x] Pass the GRUB 1/2/4-vCPU regression matrix. OVMF separately verifies the UEFI loader, ExitBootServices, kernel handoff, and boot; the writable filesystem/process suite intentionally remains on GRUB.
- [ ] Exercise address-space/page-fault lifecycle and SMP stress on physical hardware; QEMU evidence is not hardware certification.

### Existing user-mode execution and syscall boundary
- [x] Enter ring 3 from a loaded static ELF64 `ET_EXEC` image.
- [x] Build a bounded initial stack with `argc`, `argv`, empty `envp`, and an `AT_NULL` terminator.
- [x] Provide bring-up syscalls for process exit, serial output, and terminal output through `int 0x80`.
- [x] Validate syscall context and user output-buffer ranges for the implemented write calls.
- [x] Exercise the FAT32-loaded ELF and quoted argument path in QEMU CI.
- [ ] Define a versioned/stable syscall ABI and error-code contract.
- [ ] Add comprehensive user-fault containment and malformed pointer/ELF tests.
- [x] Add bounded per-process file descriptors and user-mode file I/O for the supported VFS/FAT32 operations.
- [ ] Support `ET_DYN`, dynamic linking, and shared libraries.

### M4 — Real hardware bring-up

The goal is to turn emulator-verified platform code into a repeatable, evidence-backed physical-PC bring-up process. A successful OVMF run is not physical-hardware verification.

#### M4.0 — Trustworthy hardware-test baseline
- [x] Correct UEFI CI's ELF contract for the M3.5 static-PIE kernel (ET_DYN), and assert the absence of an interpreter/shared-library dependency.
- [x] Require the UEFI image to contain only relocation types supported by the loader.
- [x] Capture compiler, assembler, linker, GRUB, QEMU, Python, OVMF and host versions with each hardware-test artifact.
- [ ] Require every relevant master-branch CI check to pass before declaring the baseline clean.
- [ ] Record one known-good artifact hash and preserve the matching serial/debug logs.

#### M4.1 — Firmware table and platform-discovery reliability
- [x] Reject truncated MADT headers, truncated known fixed-size records and trailing partial bytes.
- [x] Exercise legacy Local APIC, x2APIC, IOAPIC and ISA interrupt-override records with synthetic host fixtures.
- [x] Keep invalid firmware data fail-closed; do not silently treat a valid prefix as a complete topology.
- [x] Add independent RSDP v1/v2, RSDT/XSDT and checksum/boundary fixtures, including malformed extended-pointer fallback (host-tested in CI; physical firmware validation remains open).
- [ ] Validate physical firmware tables on at least two distinct UEFI implementations.

#### M4.2 — Interrupt and timer platform validation
- [x] Add a pure, host-tested decoder for MADT ISA interrupt-source override polarity/trigger flags; reject reserved encodings and reserved upper bits before programming IOAPIC routes.
- [x] Mask every IOAPIC redirection entry before installing owned routes; preserve existing entry configuration while masking and cap register indices to the 8-bit selector range (host-tested).\n- [ ] Verify IOAPIC redirection programming, masking, EOI and spurious-interrupt handling through a dedicated QEMU matrix.
- [ ] Add MSI/MSI-X capability parsing and safe vector allocation before enabling device MSI.
- [ ] Validate PIT, HPET and TSC-deadline selection/calibration with fallback when firmware or CPU capabilities are absent.
- [ ] Stress timer delivery, preemption and remote wakeups under 1/2/4-vCPU load.

#### M4.3 — DMA and device lifecycle (QEMU/software verification complete)
- [x] Formalize device resource ownership, interrupt teardown and safe unbind/rebind. Device lookups can now atomically acquire lifetime references; remove callbacks must preserve registry-owned state, mask device IRQ sources, drain callbacks, stop DMA, and prove quiescence. Failed or contract-violating teardown quarantines the device and retains its driver association.
- [x] Add DMA allocation with explicit device address-width, alignment and boundary constraints. The PMM now finds a physically contiguous run satisfying the complete range constraints instead of allocating an arbitrary run and rejecting it afterward.
- [x] Implement safe firmware handoff, bounded AHCI startup and disposable-image SATA command/readback tests. AHCI registers supported LBA48/512-byte SATA disks only after constrained DMA setup and IDENTIFY; QEMU CI exercises an AHCI-only FAT32 image through filesystem mutations, reboot persistence, and host-side readback.
- [x] Improve NVMe timeout, controller reset and queue recovery behaviour. CAP.TO bounds CSTS.RDY transitions; command completion uses a separate 30-second monotonic deadline. Recovery disables the controller, waits for RDY=0 before touching DMA queues, then recreates admin and I/O queues. A QEMU self-test injects an in-flight timeout and verifies a subsequent read after queue recovery; the NVMe-only FAT32 integration also verifies persistence across reboot.

M4.3's planned QEMU/software acceptance criteria are complete and the merged implementation passed the AHCI-only disposable-image persistence test. Physical-controller validation, IOMMU/non-coherent DMA, hot-plug and interrupt-driven operation remain outside this milestone and are not claimed.

#### M4.4 — First physical hardware validation
- [ ] Boot non-installing USB media on the documented test machine without changing internal storage.
- [ ] Record exact machine type, firmware version, CPU topology, memory map, ACPI tables and PCI inventory.
- [ ] Verify GOP display and external USB input independently; classify each device as discovered, initialized or functionally tested.
- [ ] Keep storage read-only and prove that no write request reaches a physical disk.
- [ ] Repeat the boot and publish redacted logs plus the exact image hash. One successful boot is an observation, not broad compatibility.

### M5 — Storage and services
- [x] Document the current VFS/FAT32 boundary and unsupported writes.
- [x] Exercise FAT32-backed executable loading using a disposable CI disk image.
- [x] Expand FAT32 read tests against disposable disk fixtures, including invalid file-chain pointers and range-read failures.
- [x] Validate bounded FAT32 8.3 regular-file writes and VFS readback in disposable QEMU disk fixtures.
- [x] Implement printable-ASCII long-filename writes, directory creation, rename/delete, and CI regression coverage on disposable FAT32 images.
- [x] Stage whole-file replacements in a fresh FAT chain, write replacement data before switching the directory entry, and reclaim the old chain only after the new entry is durable. Pre-commit write/allocation errors preserve the old file; ambiguous FAT-link/directory-commit outcomes retain allocations rather than risk freeing reachable data. This is not a journal and does not guarantee power-loss atomicity.
- [x] Add strict UTF-8 to UTF-16 Unicode LFN creation and lookup, including supplementary-plane characters, malformed UTF-8 rejection, FAT-forbidden character validation, 255-byte path-ABI bounds, rename, nested-directory traversal, and persistence coverage.
- [x] Add cross-directory file and directory moves, update on-disk `..` ancestry, reject descendant cycles and occupied destinations, and verify nested data after remount.
- [ ] Add journaled crash-atomic replacement, concurrent FAT32 mutation protection, and broader persistence/corruption tests.
- [x] Add corrupt-chain regressions for invalid FAT pointers and cyclic directories; fail closed on malformed read/enumeration paths.
- [x] Detect self-referential and multi-cluster FAT cycles during size-bounded full-file and ranged reads using constant-space Floyd cycle detection.
- [ ] Expand corruption recovery and consistent error propagation.

### M5.5 — User-space desktop application platform

- [x] Define and implement the initial bounded GUI syscall ABI for window lifecycle, draw submission, and queued input/focus/close events.
- [x] Keep framebuffer access and z-order under the kernel-owned renderer; do not expose kernel pointers to applications.
- [x] Add QEMU tests for malformed GUI requests, invalid user pointers, and cleanup when a client exits.
- [x] Implement bounded FAT32-backed regular-file create/write and user-mode write syscalls; verify the supported persistence path across a second boot.
- [x] Expand GUI regression coverage for click routing, focus transitions, queue overflow, close requests, invalid event buffers, and owner hide/restore.
- [x] Migrate Settings to a static ELF64 ring-3 app with versioned preferences, four accent colors, light/dark surfaces, compact Explorer rows, larger Settings labels, high contrast, immediate theme reload, and second-boot persistence.
- [x] Migrate File Explorer to a ring-3 ELF with validated launch, long-name file/folder creation, rename/delete, search, properties, multi-selection, and Vanta RLE archive support.
- [x] Move Terminal's window, input, and presentation onto the ring-3 GUI API while keeping its shell in ring 3.
- [ ] Add automated end-to-end mouse/keyboard tests, Unicode filename creation, cross-directory rename, and crash-atomic filesystem transactions.
- [ ] Implement RTC UTC/local policy and a timezone-rule service before claiming region-based local time or DST correctness.

### M6 — Daily-driver prototype
- [x] Establish networking device/PCI-driver contracts, bounded RX ingress, Ethernet demultiplexing, and mock-device regression coverage.
- [ ] Add a real QEMU NIC driver, then ARP/IPv4/ICMP and end-to-end ping coverage.
- [ ] Add audio, practical USB, and reliable graphics/input.
- [ ] Package installation, signed updates, recovery, and rollback.
- [ ] Security model, permissions, app APIs, and real-hardware testing.

## Timekeeping reliability

- [x] Validate PIT frequency and divisor boundaries before programming hardware.
- [x] Use wrap-safe tick arithmetic for deadlines and elapsed time.
- [x] Add a bounded kernel watchdog registry with latched expiry, stale-handle protection, and host regression coverage.
- [x] Add the bounded watchdog registry and timer-IRQ expiry scan; the IRQ path is nonblocking and performs no recovery callbacks.
- [ ] Add a production watchdog client only at a real progress checkpoint, with a measured timeout and a safe non-IRQ observer/recovery policy. Do not add periodic kicks that could hide a stalled subsystem.

## Storage DMA groundwork

- [x] Add a bounded AHCI PRDT descriptor builder with 4 MiB entry splitting, DWORD-aligned DMA-address validation, overflow/capacity checks, and last-entry IOC encoding.
- [x] Add host regression cases for descriptor boundaries and reject 1-, 2-, and 3-byte-aligned DMA addresses.
- [x] Add a pure AHCI ABAR metadata validator with host tests for minimum aperture, power-of-two sizing, alignment, I/O BAR rejection, address overflow, and 32-bit address limits.
- [x] Add fail-closed AHCI PCI discovery for functions with PCI decoding and bus mastering disabled; validate BAR5 size before mapping, read CAP/PI/version without resetting the HBA or enabling bus mastering, then restore the original PCI command register.
- [x] Define a safe handoff for firmware-active controllers, then integrate constrained DMA allocation and bounded controller transitions before enabling bus mastering.
- [x] Add disposable-image QEMU IDENTIFY/read/write/readback coverage and command timeout/error recovery. AHCI QEMU validation does not imply physical-controller certification.

## Latest status

- Backup branch: `backup/pre-desktop-reliability-2026-10-15`.
- Default branch: `master`.
- Current user-mode status: static ELF64 execution, bounded process/file syscalls, an initial process-owned GUI ABI, and the standalone ring-3 Settings app are implemented. CI checks selected syscall, file-I/O, multi-cluster FAT32, GUI malformed-request, dead-window-cleanup, Settings storage readback, and second-boot persistence cases. Settings applies accent, light/dark, contrast, and compact-row preferences to the desktop; text size remains local to Settings. Terminal and the mutable ring-3 File Explorer UI run at ring 3, with create, rename, delete, recursive copy/move, properties, search, and Vanta RLE archive actions. The GUI ABI and storage layer remain intentionally limited. This remains an early bring-up environment, not a stable application platform.
- Current memory status: demand-paged user virtual memory is implemented and QEMU-verified (see M3); it is not hardware-verified, and file-backed pages are still loaded eagerly.
- Current next engineering slice: M5 filesystem correctness. Whole-file replacement staging, Unicode LFN creation, cross-directory moves, and VFS same-handle I/O lifetime protection are merged. Host coverage now checks malformed FAT links, directory cycles, and file-chain cycles in full and ranged reads. Journaled power-loss atomicity, direct FAT32 mutation serialization beyond the filesystem namespace lock, and broader corruption recovery remain open. M4.3 AHCI handoff and disposable-image persistence tests are merged and QEMU-verified. M4.4 physical-hardware bring-up remains an explicit evidence gate requiring real hardware; it is not inferred from QEMU/OVMF. M3.5 address-space and process-lifecycle tests are also merged and pass the GRUB matrix. See [User-space desktop applications](../architecture/USERSPACE_GUI.md) and [First controlled hardware boot](FIRST_HARDWARE_BOOT.md).
