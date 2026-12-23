"""Compare clocks on Windows and WSL2, independently of Qt, SSH and the collector."""
import argparse
import json
from pathlib import Path
import statistics
import subprocess
import sys
import time


def serve():
    raw = time.CLOCK_MONOTONIC_RAW
    try:
        source = Path("/sys/devices/system/clocksource/clocksource0/current_clocksource").read_text().strip()
    except OSError:
        source = "unknown"
    print(source, flush=True)
    for line in sys.stdin.buffer:
        if line != b"T\n":
            break
        print(time.monotonic_ns(), time.clock_gettime_ns(raw), time.time_ns(), flush=True)


def exchange(child):
    start = time.perf_counter_ns()
    child.stdin.write(b"T\n")
    child.stdin.flush()
    reply = child.stdout.readline()
    end = time.perf_counter_ns()
    mono, raw, real = map(int, reply.split())
    return dict(pc_ns=(start + end) // 2, rtt_ns=end - start,
                mono_ns=mono, raw_ns=raw, real_ns=real)


def measure(args):
    command = ["wsl.exe", "-d", args.distribution, "--exec", "python3", "-u",
               "tests/clock_probe.py", "--worker"]
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        source = child.stdout.readline().decode().strip()
        if not source:
            raise RuntimeError("WSL helper did not start")
        records = []
        try:
            start = time.perf_counter()
            for index in range(args.seconds + 1):
                time.sleep(max(0., start + index - time.perf_counter()))
                # Pick the lowest RTT pair of each burst to reduce scheduling error.
                row = min((exchange(child) for _ in range(5)), key=lambda r: r["rtt_ns"])
                records.append(row)
                print(json.dumps(row), flush=True)
        finally:
            child.stdin.close()
        if child.wait(timeout=5):
            raise RuntimeError("WSL helper failed")

    def span(key):
        return (records[-1][key] - records[0][key]) / 1e9

    elapsed = span("pc_ns")
    report = {"source": source, "pairs": len(records), "pc_s": elapsed,
              "median_rtt_ms": statistics.median(r["rtt_ns"] for r in records) / 1e6,
              "max_rtt_ms": max(r["rtt_ns"] for r in records) / 1e6,
              "endpoint_error_ms": (records[0]["rtt_ns"] + records[-1]["rtt_ns"]) / 2e6}
    for name in ("mono", "raw", "real"):
        delta = span(name + "_ns")
        report[name + "_s"] = delta
        report[name + "_ppm"] = (delta / elapsed - 1) * 1e6
    print(json.dumps(report))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--worker", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--distribution", default="Ubuntu-24.04")
    parser.add_argument("--seconds", type=int, default=120)
    opts = parser.parse_args()
    if opts.worker:
        serve()
    elif 5 <= opts.seconds <= 3600:
        measure(opts)
    else:
        parser.error("seconds must be between 5 and 3600")
