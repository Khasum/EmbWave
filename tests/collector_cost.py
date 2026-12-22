"""Paired, local, 1 Hz collector measurements in a stable process population."""
import argparse
import json
from pathlib import Path
import statistics
import subprocess as sp
import sys


def measure(binary, count):
    frames = [json.loads(line) for line in sp.check_output(
        [binary, "--count", str(count + 1), "--interval-ms", "1000", "--format", "jsonl"],
        timeout=count + 15).splitlines()][1:]  # exclude initial snapshot
    assert len(frames) == count
    samples = [frame["collector"] for frame in frames]
    return dict(binary=binary, n=count,
                processes=statistics.mean(f["process_count"] for f in frames),
                sample_us=statistics.mean(s["sample_us"] for s in samples),
                cpu_pct=statistics.mean(s["cpu_pct"] for s in samples),
                peak_bytes=max(s["rss_bytes"] for s in samples),
                skipped=samples[-1]["skipped_intervals"], dropped=samples[-1]["dropped_snapshots"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--count", type=int, choices=range(1, 601), metavar="1..600", default=20)
    parser.add_argument("binaries", nargs="+")
    args = parser.parse_args()
    with sp.Popen([sys.executable, Path(__file__).with_name("process_load.py"),
                   "--seconds", str((args.count + 20) * len(args.binaries))],
                  stdin=sp.PIPE, stdout=sp.PIPE) as fixture:
        try:
            if not fixture.stdout.readline().startswith(b"ready"):
                raise RuntimeError("process fixture unavailable")
            for path in args.binaries:
                print(json.dumps(measure(path, args.count)), flush=True)
        finally:
            fixture.stdin.close()
            fixture.wait(timeout=10)
