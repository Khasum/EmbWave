#!/usr/bin/env python3
"""Collect real-device Perf capability evidence without treating fallback as pass."""
import argparse
import json
import os
import pathlib
import subprocess
import sys


def read_text(path):
    try:
        return pathlib.Path(path).read_text(encoding="ascii").strip()
    except (FileNotFoundError, PermissionError, OSError):
        return None


def exists(path):
    try:
        return pathlib.Path(path).is_file()
    except (PermissionError, OSError):
        return False


def is_dir(path):
    try:
        return pathlib.Path(path).is_dir()
    except (PermissionError, OSError):
        return False


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("collector")
    args = parser.parse_args()
    trace_roots = []
    for root in ("/sys/kernel/tracing", "/sys/kernel/debug/tracing"):
        if is_dir(root):
            trace_roots.append(
                {
                    "root": root,
                    "sched_switch_format": exists(pathlib.Path(root, "events/sched/sched_switch/format")),
                    "sched_switch_id": read_text(pathlib.Path(root, "events/sched/sched_switch/id")),
                }
            )
    completed = subprocess.run(
        [args.collector, "--system-only", "--scheduler", "perf", "--format", "jsonl",
         "--count", "1", "--interval-ms", "500"],
        capture_output=True,
        text=True,
        timeout=10,
        check=True,
    )
    frame = json.loads(next(line for line in completed.stdout.splitlines() if line.strip()))
    scheduler = frame.get("scheduler", {})
    report = {
        "schema_version": 1,
        "kernel": read_text("/proc/sys/kernel/osrelease"),
        "arch": os.uname().machine,
        "perf_event_paranoid": read_text("/proc/sys/kernel/perf_event_paranoid"),
        "kptr_restrict": read_text("/proc/sys/kernel/kptr_restrict"),
        "tracefs": trace_roots,
        "collector": {
            "version": frame.get("collector", {}).get("version"),
            "scheduler": scheduler,
        },
        "status": "verified" if scheduler.get("supported") is True else "blocked",
    }
    print(json.dumps(report, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, StopIteration, ValueError, subprocess.SubprocessError) as error:
        print(f"M16 Perf capability probe failed: {error}", file=sys.stderr)
        raise SystemExit(2)
