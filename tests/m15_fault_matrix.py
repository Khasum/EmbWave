#!/usr/bin/env python3
"""Run a bounded collector fault and recovery matrix without a device connection."""
import argparse
import json
import os
import signal
import select
import subprocess
import sys
import time


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def read_line(process, timeout=5):
    check(process.stdout is not None, "collector stdout is unavailable")
    ready, _, _ = select.select([process.stdout], [], [], timeout)
    check(ready, "collector output timeout")
    line = process.stdout.readline()
    check(line, "collector output closed before a frame")
    return line


def read_json(process, timeout=5):
    try:
        return json.loads(read_line(process, timeout))
    except json.JSONDecodeError as error:
        raise AssertionError(f"malformed collector JSON: {error}") from error


def start(binary, extra=None):
    args = [binary, "--managed", "--system-only", "--scheduler", "perf",
            "--format", "jsonl", "--count", "0", "--interval-ms", "500"]
    if extra:
        args.extend(extra)
    return subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, bufsize=1)


def close_process(process):
    if process.poll() is None:
        process.kill()
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=3)
    if process.stdin:
        process.stdin.close()
    if process.stdout:
        process.stdout.close()
    if process.stderr:
        process.stderr.close()


def assert_scheduler(frame):
    scheduler = frame.get("scheduler")
    check(isinstance(scheduler, dict), "scheduler capability missing")
    check(scheduler.get("backend") == "perf", "requested perf backend missing")
    check(isinstance(scheduler.get("supported"), bool), "scheduler supported flag missing")
    check(isinstance(scheduler.get("events_seen", 0), int), "scheduler event count invalid")
    return scheduler


def run_matrix(binary):
    report = []

    result = subprocess.run(
        [binary, "--system-only", "--scheduler", "perf", "--format", "jsonl", "--count", "1", "--interval-ms", "500"],
        capture_output=True, text=True, timeout=8, check=True,
    )
    frame = json.loads(result.stdout.splitlines()[0])
    scheduler = assert_scheduler(frame)
    report.append({"case": "single_snapshot_perf", "status": scheduler.get("status"),
                   "supported": scheduler.get("supported")})

    invalid = subprocess.run([binary, "--scheduler", "invalid"], capture_output=True,
                             text=True, timeout=3)
    check(invalid.returncode == 2 and "Usage:" in invalid.stderr, "invalid scheduler was not rejected")
    report.append({"case": "invalid_scheduler", "returncode": invalid.returncode})

    interval = subprocess.run([binary, "--interval-ms", "100"], capture_output=True,
                              text=True, timeout=3)
    check(interval.returncode == 2 and "interval" in interval.stderr, "invalid interval was not rejected")
    report.append({"case": "invalid_interval", "returncode": interval.returncode})

    process = start(binary)
    try:
        first = read_json(process)
        assert_scheduler(first)
        check(process.stdin is not None, "managed stdin unavailable")
        process.stdin.write("PING\n")
        process.stdin.write("STOP\n")
        process.stdin.flush()
        check(process.wait(timeout=5) == 0, "managed STOP did not exit cleanly")
        report.append({"case": "heartbeat_then_stop", "returncode": process.returncode})
    finally:
        close_process(process)

    process = start(binary)
    try:
        first = read_json(process)
        assert_scheduler(first)
        check(process.stdin is not None, "managed stdin unavailable")
        process.stdin.close()
        process.stdin = None
        check(process.wait(timeout=5) == 0, "managed stdin EOF did not exit cleanly")
        report.append({"case": "stdin_eof", "returncode": process.returncode})
    finally:
        close_process(process)

    process = start(binary)
    try:
        read_json(process)
        check(process.stdin is not None, "managed stdin unavailable")
        process.stdin.write("BROKEN-COMMAND\n")
        process.stdin.flush()
        check(process.wait(timeout=5) != 0, "malformed control command did not fail")
        report.append({"case": "malformed_control", "returncode": process.returncode})
    finally:
        close_process(process)

    process = start(binary)
    try:
        read_json(process)
        process.send_signal(signal.SIGTERM)
        check(process.wait(timeout=5) == 0, "SIGTERM did not stop collector cleanly")
        report.append({"case": "signal_stop", "returncode": process.returncode})
    finally:
        close_process(process)

    process = start(binary)
    try:
        read_json(process)
        if process.stdout:
            process.stdout.close()
            process.stdout = None
        check(process.wait(timeout=5) == 0, "broken output pipe did not terminate collector")
        report.append({"case": "output_disconnect", "returncode": process.returncode})
    finally:
        close_process(process)

    print(json.dumps({"schema_version": 1, "cases": report}, ensure_ascii=False, sort_keys=True))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    args = parser.parse_args()
    run_matrix(args.binary)


if __name__ == "__main__":
    try:
        main()
    except (AssertionError, OSError, subprocess.SubprocessError) as error:
        print(f"M15 fault matrix failed: {error}", file=sys.stderr)
        raise SystemExit(1)
