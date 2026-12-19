# AHCI/SATA bring-up

The AHCI driver now has a bounded, polling-based SATA block path for ordinary
512-byte logical-sector ATA disks. It is intentionally conservative: it does
not claim ATAPI, port multipliers, NCQ, MSI/MSI-X, IOMMU translation, or
arbitrary logical-sector sizes.

## Implemented controller ownership and startup

- BAR5 is read as a memory BAR and checked for the AHCI 1 KiB alignment and
  address-width constraints. When PCI bus mastering is disabled, BAR sizing is
  performed only with PCI I/O, memory, and bus-master decode disabled; the
  original command word is restored and read back. A live bus-mastering
  function is never BAR-sized.
- A controller with CAP2.BOH requests OS ownership through BOHC.OOS and waits
  for BIOS-owned and BIOS-busy to clear. If BOHC is absent, the post-firmware
  takeover path stops every implemented port and proves CR/FR, CI, and SACT
  quiescence before disabling PCI bus mastering. If any port cannot be proven
  quiescent, the controller is rejected or quarantined without releasing
  uncertain DMA state.
- Every implemented port's command and FIS engines are stopped with bounded
  CR/FR waits before the HBA reset. PCI bus mastering is disabled before reset.
  If ownership or quiescence cannot be proven, the controller is quarantined.
- HBA reset and AHCI enable are bounded. Port link startup handles a device
  present but not yet negotiated with a bounded COMRESET sequence. Ports with
  no active SATA link, invalid register reads, or non-ATA signatures are
  ignored.
- DMA memory is allocated before PCI bus mastering is enabled. Command-list,
  received-FIS, command-table, and data pages use the common allocator with a
  32-bit device address limit, 4 KiB alignment, and a 4 KiB no-crossing
  boundary. The command-table layout is compile-time checked, including the
  required PRDT offset of 0x80.
- A port is exposed as a block device only after IDENTIFY succeeds and its
  capacity and command capabilities have been validated.

## Implemented ATA command path

- IDENTIFY DEVICE (0xEC) runs through an AHCI command slot and a PRDT-backed
  page. The driver requires valid IDENTIFY command-set words, LBA48, a
  nonzero capacity, and 512-byte logical sectors.
- READ DMA EXT and WRITE DMA EXT use 48-bit LBA fields and batch requests
  through the port's page-sized DMA buffer. With a 4 KiB page and 512-byte
  logical sectors, each command transfers up to eight sectors through one
  PRDT entry; larger block requests are split into bounded sequential
  commands. Kernel buffers are copied through the DMA page; caller pointers
  are never handed directly to the HBA.
- FLUSH CACHE EXT is preferred when IDENTIFY advertises it; otherwise FLUSH
  CACHE is used when supported. A disk without either capability is registered
  read-only because the filesystem's write contract requires durable flush
  support.
- Command, link, engine-stop, and controller-ready waits are bounded. A
  command timeout stops the port engines before releasing DMA memory. If
  engine quiescence cannot be established, DMA pages are retained and the port
  is marked failed. Command errors fail the port closed; automatic retry of
  ambiguous writes is deliberately not attempted.
- Completion is polled with interrupts disabled under the per-port I/O lock.
  This is a bring-up path, not a high-throughput storage implementation.

## Regression coverage

The build workflow runs host checks for PRDT geometry, BAR constraints, and
unsafe discovery/cleanup paths. It also boots QEMU with a disposable FAT32
image attached only through an AHCI SATA port, checks controller/IDENTIFY and
filesystem-backend markers, exercises real filesystem reads and writes,
reboots with the same image, and verifies the persisted test file outside the
guest. No host disk or developer data is used.

## Remaining limitations

- No ATAPI optical devices, port multipliers, hot-plug event handling, NCQ,
  multiple outstanding command slots, MSI/MSI-X, or interrupt-driven
  completions. Multi-sector transfers are limited to one page-sized DMA batch
  per serialized polling command.
- No IOMMU mapping, non-coherent cache maintenance, or DMA addresses above
  4 GiB. The current backend is identity-mapped, x86 coherent DMA.
- No controller/port recovery after a fatal command error. The affected port
  is failed closed and its DMA is retained if hardware quiescence is uncertain.
- No runtime controller unbind or physical-controller certification. QEMU
  integration is necessary but does not replace testing on physical AHCI
  hardware and different firmware implementations.

Do not enable PCI bus mastering or issue writes until DMA mappings and
controller ownership are demonstrably safe. Tests use disposable images, never
a host system disk.
