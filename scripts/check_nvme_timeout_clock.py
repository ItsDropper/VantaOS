#!/usr/bin/env python3
"""Guard NVMe command deadlines against mixing monotonic clock epochs."""

from pathlib import Path

source = Path("drivers/storage/nvme.c").read_text(encoding="utf-8")


def function_body(name: str, next_name: str) -> str:
    start = source.find(name)
    if start < 0:
        raise SystemExit(f"missing function: {name}")
    end = source.find(next_name, start + len(name))
    if end < 0:
        raise SystemExit(f"missing following function boundary: {next_name}")
    return source[start:end]


for name, next_name in (
    ("static int wait_completion(", "static int submit_command("),
    ("static int complete_io_batch(", "static block_status_t namespace_transfer("),
):
    body = function_body(name, next_name)
    if "timer_get_monotonic_ms()" not in body:
        raise SystemExit(f"{name} must start its deadline on the monotonic clock")
    if "timer_get_uptime_ms()" in body:
        raise SystemExit(f"{name} must not mix uptime and monotonic clock epochs")
    if "nvme_wait_deadline_expired(" not in body:
        raise SystemExit(f"{name} must use the shared deadline expiry helper")

print("NVMe command deadline clock consistency passed")
