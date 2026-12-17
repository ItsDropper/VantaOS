# CI and verification architecture

VantaOS CI is intentionally layered. No single environment proves that a kernel is correct or hardware-compatible.

## Verification layers

| Layer | What it checks | What it does not prove |
|---|---|---|
| Host-side tests | Deterministic C/Python tests for allocators, parsers, drivers, protocols, ABI contracts and data structures | Correct behavior with real device timing, firmware or DMA |
| Build and static contracts | Freestanding compilation, strict warnings, binary and image structure, script syntax and source-level invariants | That firmware will actually load or execute the image |
| QEMU system tests | BIOS boot, SMP, memory-pressure configurations, userspace, storage, network and input-device behavior | Compatibility with every physical chipset or firmware implementation |
| UEFI/OVMF tests | GPT/ESP layout, EFI application structure, ExitBootServices and kernel handoff under emulated UEFI firmware | Compatibility with every vendor UEFI implementation |
| Hardware-oriented qualification | Hardware-safe code paths, PCI/ACPI/SMBIOS validation and boot-media generation | A successful physical boot unless a real machine is actually used |

The main build currently exercises the QEMU regression configurations at 256 MiB/1 CPU, 512 MiB/2 CPUs and 512 MiB/4 CPUs. It also performs a UEFI/OVMF handoff check. Separate workflows cover CPU feature decoding, kernel tracing, storage and memory host regressions, NVX tests, panic handling, installer boot, screenshots and documentation links.

The hosted workflow is not a substitute for a physical-hardware lab. Physical compatibility claims must be backed by a recorded test on named hardware and firmware, not inferred from QEMU success.

## Failure reporting

The CI diagnostics layer has two entry points:

- The main build job runs the diagnostic classifier even after an earlier build step fails. It writes a Markdown job summary and uploads raw logs plus JSON/Markdown reports as the vantaos-build-diagnostics artifact.
- The centralized workflow-run observer collects failed-job metadata and logs for completed workflows. It publishes an evidence-based diagnosis and, for same-repository pull requests, maintains one bot comment rather than posting a new comment for every retry.

The classifier recognizes explicit kernel self-test failures, panic signatures, missing CI assertions, QEMU exits, compiler/linker failures, runner/service failures and timeouts. A classification is a lead, not a proven root cause. When the evidence does not support a diagnosis, the report explicitly says the cause is undetermined.

## Local diagnostic tests

Run the classifier's unit tests with:

    python3 -m unittest discover -s scripts -p 'test_ci_diagnostics.py'

Generate a report from a captured log:

    python3 scripts/ci_diagnostics.py \
      --logs failed-jobs.log \
      --jobs-json failed-jobs.json \
      --summary ci-diagnostics.md \
      --json ci-diagnostics.json

Keep the original log alongside the report. Do not edit away failure markers or treat a green parser result as proof that the guest passed.

## CI change policy

1. Preserve the failing raw log and exact commit SHA.
2. Identify the first failing assertion or subsystem boundary.
3. Reproduce the failure in the narrowest environment that preserves it.
4. Distinguish product defects from test-harness and runner defects.
5. Fix the cause without weakening unrelated assertions.
6. Re-run the targeted test, then the full affected regression matrix.
7. Record any remaining hardware-only uncertainty explicitly.
