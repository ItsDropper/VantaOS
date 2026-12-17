# AHCI/SATA bring-up plan

VantaOS has legacy IDE-compatible ATA PIO and NVMe code. The PRDT builder,
ABAR validator, and read-only PCI discovery stage are AHCI groundwork, not a
SATA driver and must not be reported as device support.

## Implemented primitives

- Encodes the 16-byte AHCI PRDT entry layout.
- Splits a contiguous DMA address range into entries of at most 4 MiB each.
- Validates nonzero length, DWORD-aligned DMA address, 64-bit end-address overflow,
  output capacity, and the PRDT byte-count encoding.
- Sets IOC only on the final entry when requested.
- `ahci_pci_abar_valid()` validates BAR type, base, size, alignment, and address overflow after PCI sizing. Discovery maps only the 64-byte global-register window first, then checks that BAR5 covers the complete port-register span implied by CAP.NP before accepting the controller.
- `ahci_initialize()` scans AHCI-class PCI functions and inspects CAP/PI/version only when PCI I/O decode, memory decode, and bus mastering are disabled. It measures BAR5 only under that safe condition, temporarily enables memory decode for a read-only register probe, unmaps the range, and restores the original command register.
- Host regression coverage exercises the normal discovery/restore path, refuses a function with bus mastering already enabled before touching BARs, and verifies cleanup after invalid CAP or GHC register reads.
- Leaves the entry array unchanged when validation fails.

The PRDT builder assumes its caller already owns a device-visible DMA mapping.
The shared DMA allocator now supports an explicit device address width, base
alignment, and no-crossing boundary, and the PMM can find a contiguous run
satisfying those constraints. This provides the allocation primitive for AHCI
command-list/FIS/table structures, but the AHCI driver does not yet allocate or
program those structures, perform cache synchronization, or transfer buffer
ownership to the HBA.

## Required next stages

1. Extend discovery to handle firmware-active controllers through an explicit safe handoff/resource contract. Current discovery intentionally skips functions with I/O decode, memory decode, or bus mastering already enabled.
2. Implement a reset/enable state machine with bounded waits and fail-closed
   recovery; do not reset an active controller without an explicit ownership
   contract.
3. Integrate the constrained DMA allocator for aligned command-list,
   received-FIS, command-table, and PRDT allocations. The allocator now
   enforces device address width, alignment, and boundary constraints; the
   PRDT builder still independently validates DWORD alignment and entry bounds.
4. Implement IDENTIFY DEVICE and bounded READ DMA EXT / WRITE DMA EXT commands,
   with command-slot ownership, timeout handling, status/error capture, and
   cache/ordering rules.
5. Integrate only after disposable QEMU disk-image tests cover timeouts,
   controller errors, malformed capacities, DMA boundaries, and readback.
6. Add physical hardware validation only after emulator tests pass.

Do not enable PCI bus mastering or issue writes until DMA mappings and controller
ownership are demonstrably safe. Test against disposable images, never a host
system disk.
