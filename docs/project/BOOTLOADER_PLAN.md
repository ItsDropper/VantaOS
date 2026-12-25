# VantaOS Bootloader Plan

## Current state

VantaOS does **not** have its own bootloader yet. The current boot path is:

1. GRUB loads the Multiboot-compatible `kernel.bin`.
2. `arch/x86_64/boot/boot.asm` receives the Multiboot 32-bit entry, creates an initial identity map, enables long mode, and calls `kernel_main`.
3. The kernel consumes the Multiboot information structure for the memory map and framebuffer.

Keep this path working until the replacement boots reliably. Do not replace GRUB in-place before the new path passes the same automated checks.

## Target: Vanta Boot Manager (UEFI x86-64 first)

Start with a UEFI application, because that is the standard boot path on modern x86-64 PCs. Treat legacy BIOS support as a later compatibility project, not a requirement for the first milestone.

The custom loader must own the handoff to the kernel; it must not quietly chain back into GRUB.

### Required stages

1. **Define a stable boot contract.** The version-4 `vanta_boot_info` structure and Multiboot adapter live in `include/vanta_boot_info.h` and `kernel/boot/boot_info.c`. In addition to normalized memory regions, framebuffer metadata, kernel image bounds, and optional ACPI/loader-reclaimable fields, UEFI records the loaded application's hard-drive device-path identity (GPT unique partition GUID or MBR disk signature plus partition extent). FAT32 uses that identity to resolve the boot disk. When the identified partition is an ESP, it selects exactly one valid non-ESP FAT32 sibling as the installed data volume; an ESP-only live image may mount the ESP only under read-only boot policy. Stale or ambiguous identity, multiple data siblings, and an installed disk without a valid data sibling fail closed. Boot paths without an identity retain the exactly-one-valid-non-ESP-volume fallback. The existing kernel subsystems still consume Multiboot directly during this transition; removing that dependency is a later step.
2. **Separate boot entry paths.** The version-4 `vanta_boot_info_t` contract includes legacy metadata reservation ranges and firmware-selected partition identity, and the physical memory manager consumes it rather than parsing Multiboot itself; the Multiboot adapter preserves legacy metadata ranges so the allocator cannot hand those pages out while the existing OS still uses them. Automated QEMU tests cover normalized PMM inputs and reserved-range precedence. The remaining graphics/filesystem consumers still need migration before the UEFI entry can replace `kernel_main`. Keep the current Multiboot entry as a fallback and add a distinct x86-64 UEFI entry that begins in the firmware's 64-bit execution environment. Both paths should normalize their inputs into the same kernel boot contract.
3. **Load the kernel safely.** Parse ELF64 program headers, validate every offset/size/address calculation, reject unsupported segments and overlapping destinations, allocate backing pages, zero each segment's BSS, and never trust unchecked file metadata.
4. **Collect firmware information.** Read the UEFI memory map, GOP framebuffer information, and ACPI configuration-table pointer. Keep boot-services allocations reserved until the kernel has consumed the handoff.
5. **Exit boot services correctly.** Obtain the final memory map and its key, call `ExitBootServices`, and retry map acquisition if the key becomes stale. After success, do not call UEFI boot-service functions.
6. **Transfer control.** Pass the versioned boot-info pointer using a documented x86-64 calling convention, establish only the mappings required by the entry contract, and jump to the kernel entry point.
7. **Test both paths.** CI must continue to test the GRUB fallback and add OVMF/QEMU tests for the UEFI loader. Check malformed ELF inputs, memory-map boundaries, missing framebuffer, and loader failures as well as the successful boot marker.

## Non-negotiable safety rules

- Keep the current GRUB ISO bootable until the custom path is proven.
- Do not free loader memory before the kernel has copied or consumed its metadata.
- Validate all ELF ranges, integer additions, alignments, physical-address limits, and destination overlaps before writing memory.
- Make the boot-info structure versioned and size-tagged so future fields can be added safely.
- Keep serial diagnostics available before graphics initialization.
- Test the loader in QEMU/OVMF before trying it on physical hardware.
- Never report the custom loader as working until CI proves it reaches the kernel under OVMF.

## First implementation sequence

1. Stabilize physical-frame allocator accounting and add regression probes.
2. [x] Introduce the versioned boot-info header and a Multiboot-to-boot-info adapter without changing the existing boot path; require automated QEMU regression checks.
3. [x] Add a separate UEFI entry, validated ELF64 loader, normalized memory-map/GOP/ACPI handoff, and EFI system image.
4. [x] Add OVMF/QEMU CI while preserving the GRUB fallback.
5. [x] Add a separate non-installing UEFI test-media workflow with GPT/FAT32 validation, OVMF smoke boot, SHA-256 manifest, and downloadable artifact.\n6. [x] Enforce a UEFI live-boot read-only block-device policy and test that the common block API rejects writes.\n7. Run the dedicated workflow and then perform the first physical test using the procedure in `docs/project/FIRST_HARDWARE_BOOT.md`.

This sequence deliberately avoids mixing a new firmware handoff with untested memory-management changes in one risky switch.
