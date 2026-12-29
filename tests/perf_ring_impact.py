#!/usr/bin/env python3
"""Compare collector overhead with scheduler sampling disabled and requested."""
import argparse
import json
import statistics
import subprocess as subprocess_module
import sys
import time


def numeric(values):
    return [value for value in values if isinstance(value, (int, float)) and value == value]


def median_field(frames, section, field):
    values = numeric([frame.get(section, {}).get(field) for frame in frames])
    return statistics.median(values) if values else None


def run(binary, mode, count, interval_ms):
    command = [
        binary,
        "--system-only",
        "--scheduler", mode,
        "--format", "jsonl",
        "--count", str(count),
        "--interval-ms", str(interval_ms),
    ]
    started = time.monotonic()
    completed = subprocess_module.run(
        command,
        check=True,
        capture_output=True,
        text=True,
        timeout=max(15, count * interval_ms / 1000 + 10),
    )
    frames = [json.loads(line) for line in completed.stdout.splitlines() if line.strip()]
    if len(frames) != count:
        raise RuntimeError(f"{mode} returned {len(frames)} frames, expected {count}")
    scheduler = frames[-1].get("scheduler", {})
    return {
        "mode": mode,
        "frames": len(frames),
        "elapsed_sec": round(time.monotonic() - started, 6),
        "sample_us_median": median_field(frames, "collector", "sample_us"),
        "sample_us_max": max(numeric([f.get("collector", {}).get("sample_us") for f in frames]), default=None),
        "collector_cpu_pct_median": median_field(frames, "collector", "cpu_pct"),
        "rss_bytes_max": max(numeric([f.get("collector", {}).get("rss_bytes") for f in frames]), default=None),
        "scheduler": {
            "backend": scheduler.get("backend"),
            "supported": scheduler.get("supported"),
            "permission_denied": scheduler.get("permission_denied"),
            "lost_events": scheduler.get("lost_events", 0),
            "parse_errors": scheduler.get("parse_errors", 0),
            "events_seen": scheduler.get("events_seen", 0),
            "status": scheduler.get("status"),
        },
    }


def percent_delta(before, after):
    if not isinstance(before, (int, float)) or not isinstance(after, (int, float)) or before == 0:
        return None
    return round((after - before) * 100.0 / before, 3)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("--count", type=int, choices=range(2, 61), default=5)
    parser.add_argument("--interval-ms", type=int, choices=range(500, 5001), default=500)
    args = parser.parse_args()

    baseline = run(args.binary, "off", args.count, args.interval_ms)
    requested = run(args.binary, "perf", args.count, args.interval_ms)
    perf_supported = requested["scheduler"]["supported"] is True
    comparison = {
        "status": "measured" if perf_supported else "perf_unavailable",
        "sample_us_median_pct": percent_delta(baseline["sample_us_median"], requested["sample_us_median"]),
        "collector_cpu_pct_median_pct": percent_delta(
            baseline["collector_cpu_pct_median"], requested["collector_cpu_pct_median"]
        ),
        "rss_bytes_max_pct": percent_delta(baseline["rss_bytes_max"], requested["rss_bytes_max"]),
    }
    if not perf_supported:
        comparison["reason"] = requested["scheduler"]["status"] or "perf scheduler backend unavailable"
    report = {
        "schema_version": 1,
        "interval_ms": args.interval_ms,
        "count": args.count,
        "baseline": baseline,
        "requested": requested,
        "comparison": comparison,
    }
    print(json.dumps(report, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, ValueError, subprocess_module.CalledProcessError) as error:
        print(f"perf ring impact probe failed: {error}", file=sys.stderr)
        raise SystemExit(2)
