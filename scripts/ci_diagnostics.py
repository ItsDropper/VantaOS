#!/usr/bin/env python3
"""Turn failed VantaOS Actions logs into evidence-linked diagnostics.

Observed evidence is kept separate from likely causes. Unknown failures stay unknown.
"""
from __future__ import annotations
import argparse
import json
import re
from pathlib import Path

PATTERNS = [
    ("kernel-panic", re.compile(r"VANTAOS_PANIC|\\bkernel panic\\b|\\bPANIC:", re.I),
     "The guest reported a kernel panic. Inspect the panic frame and preceding kernel trace."),
    ("kernel-self-test", re.compile(r"VANTAOS_[A-Z0-9_]*_FAIL(?:\\b|$)"),
     "A kernel self-test emitted an explicit failure marker. The marker identifies the failing test path."),
    ("missing-assertion", re.compile(r"(Missing required|Missing .* marker|expected marker|did not report|did not complete|neither completed)", re.I),
     "A CI assertion did not observe an expected result. This may indicate a guest regression, timing issue, or test/log-parser defect; inspect the named marker and raw serial output."),
    ("qemu-exit", re.compile(r"(QEMU exited|qemu-system.*(?:exited|terminated)|triple fault|guest has not initialized)", re.I),
     "The emulator exited or the guest failed to reach its expected state. Check QEMU stderr, guest serial output, firmware mode and exit status."),
    ("compiler-or-linker", re.compile(r"(fatal error:|undefined reference|nasm: error|make: \\*\\*\\*)", re.I),
     "The build toolchain reported a compile, assembly, link or build-system error. The first compiler diagnostic is usually the actionable location."),
    ("runner-or-service", re.compile(r"(The runner.*lost|Runner has received shutdown signal|Rate limit exceeded|API rate limit|Failed to download action|Service unavailable|No space left on device)", re.I),
     "The log contains a runner or hosted-service failure signature. This is not sufficient evidence of a VantaOS code defect."),
    ("timeout", re.compile(r"(timed out|timeout waiting|operation timed out|deadline exceeded)", re.I),
     "A bounded operation exceeded its deadline. Determine whether the guest stopped progressing, the timeout is undersized, or the runner was unusually slow."),
]

def load_jobs(path):
    if not path or not path.exists():
        return []
    data = json.loads(path.read_text(errors="replace"))
    return data.get("jobs", []) if isinstance(data, dict) else data

def analyze(log_text, jobs):
    failed_jobs = [
        {"name": j.get("name", "unnamed job"), "conclusion": j.get("conclusion", "unknown"),
         "url": j.get("html_url") or j.get("url")}
        for j in jobs if j.get("conclusion") not in (None, "success", "neutral", "skipped")
    ]
    evidence = []
    for category, pattern, explanation in PATTERNS:
        for match in pattern.finditer(log_text):
            start = max(0, log_text.rfind("\\n", 0, match.start()) + 1)
            end = log_text.find("\\n", match.end())
            if end < 0:
                end = len(log_text)
            line = log_text[start:end].strip()
            item = {"category": category, "evidence": line[:500], "interpretation": explanation}
            if item not in evidence:
                evidence.append(item)
            if len(evidence) >= 30:
                break
        if len(evidence) >= 30:
            break
    if not failed_jobs and not evidence:
        status = "No failed job or recognizable failure signature was supplied."
    elif evidence:
        status = "Failure signatures found. Interpretations are diagnostic leads, not proven root causes."
    else:
        status = "A job failed, but the available logs contain no recognized signature. Root cause is undetermined."
    return {"failed_jobs": failed_jobs, "evidence": evidence, "status": status}

def render(report, run_url=""):
    lines = ["<!-- vantaos-ci-diagnostics -->", "## VantaOS CI failure report", ""]
    if run_url:
        lines += [f"Workflow run: {run_url}", ""]
    if report["failed_jobs"]:
        lines += ["### Failed jobs"]
        for job in report["failed_jobs"]:
            suffix = f" ([logs]({job['url']}))" if job.get("url") else ""
            lines.append(f"- **{job['name']}**: {job['conclusion']}{suffix}")
        lines.append("")
    lines += ["### Diagnosis", report["status"], ""]
    if report["evidence"]:
        for item in report["evidence"]:
            lines += [f"#### {item['category']}", f"> {item['evidence'].replace('|', chr(92) + '|')}",
                      item["interpretation"], ""]
    else:
        lines += ["No matching signature was found. Raw failed-job logs are required before assigning a cause.", ""]
    lines += [
        "### Evidence policy",
        "- A category is a diagnostic lead, not proof of root cause.",
        "- The quoted line is observed evidence; unrelated warnings are not treated as the failure.",
        "- If the cause is unclear, preserve it as undetermined rather than guessing.",
        "- Download the vantaos-ci-diagnostics artifact for complete logs and the machine-readable report.",
    ]
    return "\\n".join(lines) + "\\n"

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--logs", type=Path, required=True)
    parser.add_argument("--jobs-json", type=Path)
    parser.add_argument("--summary", type=Path, required=True)
    parser.add_argument("--json", type=Path, required=True)
    parser.add_argument("--run-url", default="")
    args = parser.parse_args()
    log_text = args.logs.read_text(errors="replace") if args.logs.exists() else ""
    report = analyze(log_text, load_jobs(args.jobs_json))
    args.json.write_text(json.dumps(report, indent=2) + "\\n")
    markdown = render(report, args.run_url)
    args.summary.write_text(markdown)
    print(markdown)
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
