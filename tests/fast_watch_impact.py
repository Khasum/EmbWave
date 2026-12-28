"""Opt-in paired local TCP load test for M10. Python 3.8+, Linux.

python3 tests/fast_watch_impact.py COLLECTOR WATCH_SIGNALS THROUGHPUT_PROBE \
    --seconds 4 --warmup 1 --rounds 2 --hz 1000 10000

Every baseline runs the same separate signal generator as the sampled case.
The measured process is the unchanged loopback throughput probe. This gauges
system contention, not reads from a CSI driver, real NIC or production task.
"""
import argparse
import ctypes
import json
import os
import subprocess
import sys
import time

from fast_watch import cpu_ticks, distribution, ids_for, subscribe, validate, wait_for
from watch_live import check, inspecting, running


def run(args, rate, hz):
    cmd = [args.probe, "--mbps", str(rate), "--seconds", str(args.seconds),
           "--warmup", str(args.warmup)]
    timeout = args.seconds + args.warmup + 10
    if not hz:
        with subprocess.Popen([args.example], stdout=subprocess.DEVNULL) as target:
            try:
                stats = json.loads(subprocess.check_output(cmd, timeout=timeout))
                running(target.pid)
            finally:
                target.terminate()
        return stats, {}

    period_us = 1000000 // hz
    with inspecting(args.collector, args.example) as (reader, pid):
        subscribe(reader, 1, period_us, 0, args.cpu, ids_for(reader))
        initial = wait_for(reader, "fast", 1)
        validate(initial["rows"][-1])
        rows = [initial["rows"][-1][:4]]
        ticks = cpu_ticks(reader.pid)
        started = time.monotonic()
        heartbeat = started + 3
        with subprocess.Popen(cmd, stdout=subprocess.PIPE) as workload:
            try:
                while workload.poll() is None:
                    batch = wait_for(reader, "fast", 1)
                    validate(batch["rows"][-1])
                    rows.extend(row[:4] for row in batch["rows"])
                    now = time.monotonic()
                    if now >= heartbeat:
                        reader.stdin.write(b"PING\n")
                        heartbeat = now + 3
                    check(now < started + timeout, "workload timeout")
                check(workload.returncode == 0, "workload failed")
                stats = json.load(workload.stdout)
            finally:
                if workload.poll() is None:
                    workload.kill()
        elapsed = time.monotonic() - started
        pct = 100 * (cpu_ticks(reader.pid)-ticks)/os.sysconf("SC_CLK_TCK")/elapsed
        begin = stats["start_mono_ns"]
        end = begin + args.seconds*1000000000
        # Collect any final in-flight batch so the probe and sample summaries
        # cover exactly the same interval, excluding the warm-up period.
        while rows[-1][1] < end:
            check(time.monotonic() < started + timeout, "missing sample tail")
            rows.extend(row[:4] for row in wait_for(reader, "fast", 1)["rows"])
        check(rows[0][1] < begin and rows[-1][0] - rows[0][0] + 1 == len(rows),
              "incomplete Watch coverage")
        reader.stdin.write(b"STOP\n")
        check(reader.wait(timeout=2) == 0, "STOP")
        running(pid)
    selected = [row for row in rows if begin <= row[1] < end]
    check(len(selected) > 1, "no sampling overlap")
    gaps = [b[1]-a[1] for a, b in zip(selected, selected[1:])]
    return stats, {"sample_count": len(selected), "missed": sum(row[3] for row in selected),
                   "actual_hz": round(1e9 * len(gaps) / sum(gaps), 4),
                   "span_us": distribution([row[2] for row in selected]),
                   "abs_jitter_us": distribution([abs(g-period_us*1000) for g in gaps]),
                   "reader_cpu_pct_including_warmup": round(pct, 3)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("collector")
    parser.add_argument("example")
    parser.add_argument("probe")
    parser.add_argument("--seconds", type=int, default=4, choices=range(1, 61), metavar="1..60")
    parser.add_argument("--warmup", type=int, default=1, choices=range(0, 11), metavar="0..10")
    parser.add_argument("--rounds", type=int, default=2, choices=range(1, 11), metavar="1..10")
    parser.add_argument("--hz", type=int, choices=[100, 1000, 5000, 10000], nargs="+", default=[1000, 10000])
    parser.add_argument("--cpu", type=int, default=-1)
    parser.add_argument("--mbps", type=int, choices=[375, 200], nargs="+", default=[375, 200])
    args = parser.parse_args()
    check(ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) == 0, "cannot adopt test processes")
    for rate in args.mbps:
        for index in range(args.rounds):
            sequence = args.hz if index % 2 == 0 else args.hz[::-1]
            for pair in sequence:
                for hz in (0, pair):
                    stats, sampling = run(args, rate, hz)
                    print(json.dumps({"round": index+1, "pair_hz": pair, "hz": hz,
                                      "arch": os.uname().machine, "kernel": os.uname().release,
                                      "probe": stats, "watch": sampling}), flush=True)


if __name__ == "__main__":
    sys.exit(main())
