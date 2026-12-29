#!/usr/bin/env python3
"""Run a bounded 1 Hz collector soak and persist resumable evidence.

The default run is 24 hours. It retains every JSONL snapshot and writes a
checkpoint once a minute so an interrupted run can be diagnosed without
claiming completion.
"""
import argparse
import json
import os
from pathlib import Path
import signal
import statistics
import subprocess
import sys
import time


def atomic_json(path, value):
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(value, ensure_ascii=False, sort_keys=True) + "\n")
    temporary.replace(path)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("--duration-seconds", type=int, default=86400)
    parser.add_argument("--interval-ms", type=int, default=1000)
    parser.add_argument("--output-dir", type=Path, default=Path("m16-soak"))
    args = parser.parse_args()
    if args.duration_seconds < 1 or args.interval_ms < 100:
        raise SystemExit("duration-seconds must be positive and interval-ms >= 100")
    args.output_dir.mkdir(parents=True, exist_ok=True)
    frames_path = args.output_dir / "frames.jsonl"
    checkpoint_path = args.output_dir / "checkpoint.json"
    summary_path = args.output_dir / "summary.json"
    started_wall = time.time()
    started_mono = time.monotonic()
    expected = args.duration_seconds * 1000 // args.interval_ms
    stop_requested = False

    def request_stop(signum, _frame):
        nonlocal stop_requested
        stop_requested = True
        print(f"stop requested by signal {signum}", file=sys.stderr, flush=True)

    signal.signal(signal.SIGTERM, request_stop)
    signal.signal(signal.SIGINT, request_stop)
    fixture = subprocess.Popen(
        [sys.executable, str(Path(__file__).with_name("process_load.py")),
         "--seconds", str(args.duration_seconds + 120)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    collector = None
    frames = []
    error = None
    try:
        ready = fixture.stdout.readline() if fixture.stdout else b""
        if not ready.startswith(b"ready"):
            raise RuntimeError(f"process fixture unavailable: {ready!r}")
        collector = subprocess.Popen(
            [str(Path(args.binary)), "--count", str(expected + 1),
             "--interval-ms", str(args.interval_ms), "--format", "jsonl"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        with frames_path.open("w", encoding="utf-8") as output:
            while True:
                if stop_requested:
                    collector.terminate()
                    break
                line = collector.stdout.readline() if collector.stdout else b""
                if not line:
                    break
                try:
                    frame = json.loads(line)
                except json.JSONDecodeError as exc:
                    error = f"malformed JSON: {exc}"
                    break
                output.write(json.dumps(frame, ensure_ascii=False) + "\n")
                output.flush()
                frames.append(frame)
                if len(frames) == 1 or len(frames) % 60 == 0:
                    collectors = [f.get("collector", {}) for f in frames]
                    latest = collectors[-1] if collectors else {}
                    checkpoint = {
                        "status": "running",
                        "started_unix": started_wall,
                        "elapsed_seconds": time.monotonic() - started_mono,
                        "expected_frames": expected + 1,
                        "frames": len(frames),
                        "missing_frames": max(0, expected + 1 - len(frames)),
                        "latest": latest,
                    }
                    atomic_json(checkpoint_path, checkpoint)
        if collector is not None:
            try:
                collector.wait(timeout=10)
            except subprocess.TimeoutExpired:
                collector.kill()
                collector.wait(timeout=10)
            if collector.returncode not in (0, -signal.SIGTERM) and error is None:
                error = f"collector exit code {collector.returncode}"
    except Exception as exc:
        error = str(exc)
        if collector is not None and collector.poll() is None:
            collector.kill()
    finally:
        if collector is not None and collector.poll() is None:
            collector.kill()
            collector.wait(timeout=10)
        if fixture.stdin:
            fixture.stdin.close()
        try:
            fixture.wait(timeout=10)
        except subprocess.TimeoutExpired:
            fixture.kill()
            fixture.wait(timeout=10)

    elapsed = time.monotonic() - started_mono
    samples = [frame.get("collector", {}) for frame in frames]
    def numeric_values(key):
        return [s[key] for s in samples if isinstance(s.get(key), (int, float))]

    sample_us_values = numeric_values("sample_us")
    cpu_values = numeric_values("cpu_pct")
    rss_values = numeric_values("rss_bytes")
    summary = {
        "status": "interrupted" if stop_requested else ("failed" if error else "completed"),
        "started_unix": started_wall,
        "finished_unix": time.time(),
        "elapsed_seconds": elapsed,
        "duration_seconds": args.duration_seconds,
        "interval_ms": args.interval_ms,
        "expected_frames": expected + 1,
        "frames": len(frames),
        "error": error,
        "skipped_intervals": samples[-1].get("skipped_intervals") if samples else None,
        "dropped_snapshots": samples[-1].get("dropped_snapshots") if samples else None,
        "sample_us_mean": statistics.mean(sample_us_values) if sample_us_values else None,
        "cpu_pct_mean": statistics.mean(cpu_values) if cpu_values else None,
        "rss_bytes_peak": max(rss_values, default=None),
    }
    atomic_json(summary_path, summary)
    atomic_json(checkpoint_path, summary)
    print(json.dumps(summary, ensure_ascii=False, sort_keys=True))
    return 0 if summary["status"] == "completed" else 2


if __name__ == "__main__":
    raise SystemExit(main())
