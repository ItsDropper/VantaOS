# Storage driver architecture

The storage subsystem has three layers.

- PCI storage-driver registry: matches PCI class/subclass/programming-interface and optional vendor/device IDs. A probe callback claims a controller only after successful initialization.
- Block-device registry: uniform sector-based reads, writes, and flushes. It validates request ranges and read-only policy before dispatching hardware-specific operations.
- DMA page API: zeroed, physically contiguous pages validated against each device's address width, alignment, and optional no-crossing boundary. The current x86 backend is identity-mapped and coherent, has no IOMMU translation or streaming cache-maintenance API, and defaults to a 32-bit device mask. Each page allocation is independent; adjacent allocations are not assumed contiguous.
- MMIO region mapper: maps physical BAR ranges into unused pages of the reserved uncached kernel MMIO window, supports non-page-aligned ranges, and tracks exact mappings for safe unmap.

## Driver rules

1. Register block devices only after the controller is initialized and capacity/sector size are known.
2. Use mmio_map_region() for controller BARs; never reuse hard-coded virtual addresses or alias APIC/IOAPIC mappings.
3. Enable PCI bus mastering only after DMA memory and controller state are ready.
4. Bound every hardware wait using a monotonic deadline when calibrated TSC or delivered timer IRQs provide a clock; retain a bounded fallback when they do not. Report timeout/completion errors as I/O failures.
5. Validate LBA/count without overflow. Never DMA directly from user pointers.
6. Keep hardware serialization in drivers; the generic registry lock protects registry metadata only.
7. Return UNSUPPORTED when flush is unavailable.
8. Stop DMA before freeing DMA pages; unregister devices before freeing their storage. A device remove callback must mask its interrupt source, release and drain the vector, stop DMA, and prove hardware quiescence. Return failure if any step cannot be verified; the device model quarantines it.
9. Probe callbacks run without the registry lock and may register block devices.

## Block-device consumers and selection

ATA currently probes the legacy channels and registers the first supported LBA28 disk as ata0, using its IDENTIFY-reported sector count and 512-byte sectors; additional ATA disks are not enumerated yet. NVMe registers each supported namespace with a stable nvme... name and its Identify-reported capacity/sector size. Both drivers implement generic read/write/flush operations; callers should not use ATA or NVMe entry points directly for filesystem I/O.

FAT32 uses the selected block_device_t for every partition-relative read and write. It requires 512-byte sectors and validates partition/BPB bounds against the selected device capacity. On UEFI boots, the loader copies the EFI Hard Drive Media Device Path identity into version-4 normalized boot info. GPT identity uses the unique partition GUID plus exact start/size; MBR identity uses the four-byte disk signature plus exact start/size. If the identified partition is an EFI System Partition, FAT32 resolves its parent disk and mounts exactly one valid non-ESP FAT32 sibling as the installed system-data volume. Multiple valid siblings fail closed. An ESP-only live image may mount that ESP only when firmware marked the boot read-only; an installed writable boot with no valid data sibling remains unmounted. If firmware identifies a non-ESP partition, that exact partition is mounted. Stale, malformed, missing-from-registry, or ambiguous identity never falls back to another disk. UEFI live-boot write protection still applies. Boot paths without firmware identity retain the exactly-one-valid-volume fallback across eligible non-ESP devices. MBR partitions expose zeroed GPT GUID fields, and GPT partitions expose zeroed MBR disk signatures.

## AHCI/SATA target

AHCI now transfers firmware ownership through BOHC when available and uses a
strict port-engine/CI/SACT quiescence fallback when BOHC is absent. It performs
bounded HBA/port startup and COMRESET, and registers supported LBA48/512-byte SATA disks after
IDENTIFY. The polling command path uses constrained DMA pages for command
lists, received FIS, command tables, and data. Reads and writes batch up to one page (eight 512-byte sectors with the current
4 KiB DMA page) per serialized DMA command; larger requests are split into
sequential commands. FLUSH CACHE EXT is preferred, with FLUSH CACHE as a supported fallback; disks
without either durable-flush command are registered read-only.
QEMU CI exercises a disposable AHCI-only FAT32 image through read/write,
filesystem mutation, reboot persistence, and host-side readback. The current
implementation remains 32-bit identity-mapped coherent DMA and does not
support ATAPI, NCQ, IOMMU mappings, or interrupt-driven completions. See
`docs/architecture/AHCI_BRINGUP.md` for ownership rules and limitations.

## NVMe target

Bind PCI class 01h, subclass 08h, programming interface 02h. Read the controller BAR, map MMIO, allocate admin/I/O queue pages through the DMA API, identify namespaces, and register each usable namespace as a block device. Use 64-bit LBAs. Initial bounded polling is acceptable while MSI/MSI-X routing is brought up, but waits must time out.
