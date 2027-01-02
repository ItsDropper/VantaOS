# NVMe driver

The NVMe driver discovers PCI NVMe controllers and registers supported namespaces as generic block devices. FAT32 consumes the same block-device interface for NVMe and ATA; controller-specific commands stay inside each driver.

## Implemented data path

- PCI class 01h / subclass 08h / programming interface 02h discovery.
- Admin and I/O queue depth is selected from CAP.MQES (capped at 64 entries), rather than rejecting controllers that support fewer than 64 entries. I/O batches are capped at `min(NVME_IO_SLOTS, queue_depth - 1)`, preserving the NVMe submission-queue empty-slot invariant even on controllers exposing the minimum depth of two entries. The production path and host-tested `nvme_submission_batch_limit()` share this calculation; host coverage includes depths 0, 1, 2, 3, 8, 9 and 64 plus an empty software-slot pool.
- BAR0 MMIO mapping sized from CAP.DSTRD, capability validation, controller ready handshakes, and Admin Submission/Completion Queues.
- Identify Controller and active-namespace discovery; unsupported metadata formats and logical block sizes outside 512–4096 bytes are rejected.
- Block-device read/write/flush, 64-bit LBA handling, range validation, and bounded polling.
- Direct DMA from validated, mapped caller buffers when every page is present, addressable below 4 GiB, and writable when the controller will write into it; falls back to preallocated DMA buffers when direct mapping is unsafe or unavailable.
- PRP1/PRP2 and PRP-list construction for multi-page transfers. Each I/O command can transfer up to 16 pages, capped further by Identify Controller MDTS.
- Up to eight I/O commands are submitted per batch and the submission doorbell is rung once per batch. Completion queue entries are matched by command ID, so commands may complete out of submission order.
- The completion-to-slot matcher is a host-tested contract: out-of-order IDs resolve to their own active slots, while stale, duplicate, inactive, and already-completed IDs fail closed. The QEMU driver self-test separately exercises the integrated hardware queue path. The same contract now centralizes CQ phase matching, validates the head/phase cursor before indexing the queue, and advances/toggles phase on wrap; host tests cover two full ring epochs and malformed cursors. The shared `nvme_completion_consume()` transition combines phase observation, unique command-ID matching, status extraction, slot retirement, and cursor advancement; host tests cover spurious phase observations, out-of-order CQEs, status errors, stale/duplicate IDs, and wraparound without mutating state on rejected entries.
- DMA buffers are preallocated per queue slot to avoid per-I/O allocation. The QEMU driver self-test exercises multi-page transfers, write/readback, flush, out-of-range rejection, and restoration of the scratch range.

## Filesystem integration

- ATA and NVMe expose block_device_t objects through block_device_register(). Filesystem code must not call controller APIs directly.
- FAT32 requires 512-byte logical sectors and validates partition extents and volume geometry against the selected device's reported capacity, using overflow-safe intermediate arithmetic. A firmware-selected live boot volume may be mounted read-only; the common block layer rejects writes.
- On UEFI boots, the loader passes the EFI Hard Drive Media Device Path identity through version-4 normalized boot info. GPT uses unique partition GUID plus exact start/size; MBR uses disk signature plus exact start/size. If the identified partition is an ESP, FAT32 resolves its parent disk and mounts exactly one valid non-ESP FAT32 sibling as the installed data volume; multiple valid siblings fail closed. An ESP-only live image may mount the ESP only when firmware marked the boot read-only. An installed writable boot with no valid data sibling remains unmounted. A non-ESP firmware-selected partition is mounted exactly. Stale, malformed, missing, or ambiguous identity fails closed. Boot paths without firmware identity retain the exactly-one-valid-non-ESP-volume fallback; multiple valid volumes remain unmounted.
- If no persistent volume is available, VantaOS retains its in-memory namespace. Kernel startup initializes ATA and NVMe before filesystem initialization; filesystem initialization does not reinitialize drivers.
- The NVMe-only QEMU filesystem test attaches a disposable FAT32 image only as NVMe, asserts VANTAOS_FAT32_BACKEND_NVME_OK, exercises real filesystem mutations and multi-cluster I/O, reboots with the same image, and verifies the persisted file. The ATA regression matrix separately requires VANTAOS_FAT32_BACKEND_ATA_OK.

## Remaining production work

This is a substantial performance improvement, but it is **not yet a complete production-grade storage stack**.

- Completion is still polled; MSI/MSI-X interrupts and interrupt-driven wait queues are not implemented.
- CSTS.RDY transitions use the controller's CAP.TO value in 500 ms units (zero is treated as one unit). Command completions use a separate 30-second monotonic deadline; CAP.TO does not define command execution time. Both paths retain a bounded fallback if the monotonic timer stops advancing.
- On a timeout or queue-integrity failure, the driver disables the controller and waits for CSTS.RDY=0 before modifying DMA queue memory. It then resets queue state and recreates the admin/I/O queues. If quiescence cannot be proven, DMA memory remains retained and the controller stays offline. The QEMU self-test forces a failure after the I/O submission doorbell, verifies that recovery returns the controller to service, and checks a subsequent read against the original data. The build workflow requires the recovery-success marker.
- The DMA layer is identity-mapped, below-4-GiB, cache-coherent x86 only. No IOMMU mapping, DMA mask negotiation, or high-memory support.
- The direct-DMA fast path depends on the current x86 identity-mapped/below-4-GiB DMA contract. It falls back to preallocated DMA buffers and copies when a caller buffer cannot be safely mapped.
- A single I/O queue is used; per-CPU/multi-queue scaling, queue affinity, and scheduler-aware blocking are not implemented.
- Error handling fails closed on timeout, controller-fatal status, or queue corruption. Controller reset/reinitialization, namespace hotplug/rescan, power management, and telemetry are not implemented.
- FAT32 operations flush each sector write for conservative durability; this is correct but expensive. Filesystem-level crash consistency and multi-sector transactions are not implemented.

## Running the integration tests

Run the repository GitHub Actions workflow at .github/workflows/build.yml or manually reproduce the NVMe-only FAT32 filesystem integration and reboot persistence step. It copies the disposable CI image before attaching it to QEMU, does not use a real disk, requires explicit NVMe backend and filesystem success markers, and checks /VNTTEST.TXT after reboot using mcopy.
