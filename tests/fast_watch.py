"""Black-box EWF1 checks and measured 8-channel local-pipe performance.

Run python3 tests/fast_watch.py COLLECTOR WATCH_SIGNALS --check
or  python3 tests/fast_watch.py COLLECTOR WATCH_SIGNALS --seconds 3 --hz 1000 5000 10000
Each benchmark prints a JSON row. Rates and quantiles use device CLOCK_MONOTONIC.
No scheduling privileges, network sockets or changes to system policy are needed.
"""
import argparse
import ctypes
import fcntl
import json
import math
import os
from pathlib import Path
import select
import signal
import struct
import subprocess
import sys
import time

from watch_live import check, command, event, inspecting, rejected, running

FIELDS = ["wave_sine", "frame_count", "wave_triangle", "telemetry.gate",
          "telemetry.temperature", "telemetry.channels[0]", "sensor::serial", "bias"]
HEADER = struct.Struct("<4sIIIII")


def receive(reader, deadline):
    def exact(size):
        data = bytearray()
        while len(data) < size:
            left = deadline - time.monotonic()
            check(left > 0 and select.select([reader.stdout], [], [], left)[0], "frame timeout")
            chunk = os.read(reader.stdout.fileno(), size - len(data))
            check(chunk, "truncated frame")
            data.extend(chunk)
        return data

    size = int.from_bytes(exact(4), "big")
    check(0 < size <= 16 * 1024 * 1024, "invalid frame length")
    data = exact(size)
    if not data.startswith(b"EWF1"):
        return json.loads(data)
    _, rev, period, width, count, flags = HEADER.unpack_from(data)
    row = struct.Struct("<QQII" + "Q" * width) if 0 < width <= 8 else None
    check(row and 0 < count <= 256 and flags in (0, 1), "batch layout")
    check(len(data) == HEADER.size + count * row.size, "inconsistent batch size")
    return {"type": "fast", "rev": rev, "period": period, "width": width, "done": bool(flags),
            "rows": list(row.iter_unpack(data[HEADER.size:]))}


def wait_for(reader, kind, rev=0, timeout=4):
    deadline = time.monotonic() + timeout
    while True:
        frame = receive(reader, deadline)
        if frame["type"] == kind and (not rev or rev == frame.get("rev")):
            return frame
        if frame["type"] == "idle" or (frame["type"] in ("fast", "sample") and
                                      (frame["rev"] < rev or kind == "error")):
            continue
        raise AssertionError("unexpected frame: " + str(frame)[:240])


def subscribe(reader, rev, us, count, cpu, ids):
    command = ["FAST", str(rev), str(us), str(count), str(cpu)] + [str(i) for i in ids]
    reader.stdin.write((" ".join(command) + "\n").encode())


def ids_for(reader):
    catalog = event(reader, "catalog")
    check(catalog.get("fast") == 1, "missing fast capability")
    by_name = {v["name"]: i for i, v in enumerate(catalog["variables"])}
    ids = [by_name[name] for name in FIELDS]
    expected = [("f", 8), ("u", 8), ("f", 4), ("b", 1), ("f", 4), ("i", 2), ("u", 8), ("i", 4)]
    check([(catalog["variables"][i]["kind"], catalog["variables"][i]["size"]) for i in ids]
          == expected, "inconsistent scalar metadata")
    return ids


def validate(row):
    _, _, _, _, sine, _, triangle, gate, temp, signed, serial, bias = row
    check(abs(struct.unpack("<d", sine.to_bytes(8, "little"))[0]) <= 1.0, "double")
    check(abs(struct.unpack("<f", triangle.to_bytes(4, "little"))[0]) <= 1.0, "float")
    check(gate in (0, 1) and temp == 0x42150000 and signed == (-1234 & 0xffff) and
          serial == 0xfedcba9876543210 and bias == (-70001 & 0xffffffff), "lossless EWF1 fields")


def test_launcher(collector, example):
    # Same opt-in parent + independently launched reader used over SSH.
    with subprocess.Popen([collector, "--watch-run", example], stdin=subprocess.DEVNULL,
                          stderr=subprocess.PIPE, start_new_session=True) as launcher:
        try:
            check(select.select([launcher.stderr], [], [], 4)[0], "launcher startup")
            ready = launcher.stderr.readline(128)
            check(ready.startswith(b"EmbWave Watch PID "), "parent unavailable")
            pid = int(ready.split()[-1])
            for period in (100, 1000):
                with subprocess.Popen(command(collector, pid), stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, bufsize=0) as reader:
                    try:
                        subscribe(reader, 1, period, 0, -1, ids_for(reader))
                        batch = wait_for(reader, "fast", 1)
                        validate(batch["rows"][0])
                        reader.stdin.write(b"STOP\n")
                        check(reader.wait(timeout=3) == 0, "relay STOP")
                    finally:
                        if reader.poll() is None:
                            reader.kill()
                running(pid)
            os.kill(pid, signal.SIGTERM)
            launcher.wait(timeout=4)
        finally:
            if launcher.poll() is None:
                try:
                    os.killpg(launcher.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass


def test(collector, example):
    with inspecting(collector, example) as (reader, pid):
        ids = ids_for(reader)
        affinity = os.sched_getaffinity(pid)
        subscribe(reader, 1, 1000, 37, min(os.sched_getaffinity(0)), ids)
        seq, previous = 0, 0
        while True:
            batch = wait_for(reader, "fast", 1)
            check(batch["period"] == 1000 and batch["width"] == 8, "subscription metadata")
            for row in batch["rows"]:
                seq += 1
                check(row[0] == seq and row[1] > previous and row[2] > 0, "sample metadata")
                previous = row[1]
                validate(row)
            if batch["done"]:
                break
        check(seq == 37 and os.sched_getaffinity(pid) == affinity, "finite count and target affinity")
        wait_for(reader, "idle")
        subscribe(reader, 2, 100, 0, -1, ids[:1])
        batch = wait_for(reader, "fast", 2)
        check(batch["width"] == 1 and batch["rows"][0][0] == 1 and not batch["done"], "continuous")
        subscribe(reader, 3, 200, 1, -1, list(reversed(ids)))
        batch = wait_for(reader, "fast", 3)
        check(batch["done"] and len(batch["rows"]) == 1 and batch["rows"][0][4] == (-70001 & 0xffffffff),
              "reorder and revision")
        subscribe(reader, 4, 1000, 0, -1, [])
        wait_for(reader, "idle")
        reader.stdin.write(("SET 5 10 %d\n" % ids[-1]).encode())
        check(wait_for(reader, "sample", 5)["values"] == ["-70001"], "return to M9 SET")
        reader.stdin.write(b"STOP\n")
        check(reader.wait(timeout=2) == 0, "STOP")
        running(pid)
    for args in ("1 99 0 -1 0", "1 100 0 -2 0", "1 100 10000001 -1 0",
                 "1 100 0 -1 0 0", "1 100 0 -1 0 1 2 3 4 5 6 7 8",
                 "1 100 0 -1 99999", "1 1000001 0 -1 0", "0 100 0 -1 0", "1 100 0 999999 0"):
        with inspecting(collector, example) as (reader, pid):
            ids_for(reader)
            reader.stdin.write(("FAST " + args + "\n").encode())
            rejected(reader, "affinity" if args.split()[3] == "999999" else "command")
            running(pid)
    with inspecting(collector, example) as (reader, pid):
        subscribe(reader, 1, 1000, 0, -1, ids_for(reader))
        wait_for(reader, "fast", 1)
        os.kill(pid, signal.SIGTERM)
        err = wait_for(reader, "error")
        check(err["code"] in ("read", "identity"), "ended target detection")
    with inspecting(collector, example) as (reader, pid):
        # Constrain only our test pipe, including on 64 KiB-page systems.
        if hasattr(fcntl, "F_SETPIPE_SZ"):  # Exposed by Python 3.10+ on Linux.
            fcntl.fcntl(reader.stdout, fcntl.F_SETPIPE_SZ, os.sysconf("SC_PAGESIZE"))
        subscribe(reader, 1, 100, 0, -1, ids_for(reader))
        wait_for(reader, "fast", 1)
        # The parent's local pipe plus 64 pending 10 ms batches should fill
        # well before this. Resume reads and require an explicit overload.
        time.sleep(2.5)
        err = wait_for(reader, "error")
        check(err["code"] == "overload", "producer must stop on a stalled reader")
        check(reader.wait(timeout=2) > 0, "overload exit")
        running(pid)
    test_launcher(collector, example)
    print("PASS: EWF1 exact 8 fields, count, affinity, revision, M9 fallback, overload, relay and errors")


def cpu_ticks(pid):
    fields = Path("/proc/{}/stat".format(pid)).read_bytes().rsplit(b")", 1)[1].split()
    return int(fields[11]) + int(fields[12])


def distribution(ns):
    values = sorted(ns)
    return {k: round(values[math.ceil(len(values)*q)-1]/1000, 3)
            for k, q in [("p50", 0.5), ("p95", 0.95), ("p99", 0.99), ("p999", 0.999), ("max", 1.0)]}


def measure(collector, example, hz, seconds, cpu):
    us = 1000000 // hz
    count = round(hz * seconds)
    with inspecting(collector, example) as (reader, pid):
        ids = ids_for(reader)
        stamps, spans = [], []
        missed = 0
        ticks = cpu_ticks(reader.pid)
        started = time.monotonic()
        heartbeat = started + 3
        subscribe(reader, 1, us, count, cpu, ids)
        while True:
            batch = wait_for(reader, "fast", 1)
            check(batch["width"] == 8 and batch["period"] == us, "benchmark subscription")
            for row in batch["rows"]:
                seq, stamp, span, skipped = row[:4]
                check(seq == len(stamps)+1 and (not stamps or stamp > stamps[-1]), "sequence/time")
                stamps.append(stamp)
                spans.append(span)
                missed += skipped
            validate(batch["rows"][-1])
            if batch["done"]:
                break
            now = time.monotonic()
            if now > heartbeat:
                reader.stdin.write(b"PING\n")
                heartbeat = now + 3
            check(now < started + seconds*5 + 5, "benchmark overrun")
        elapsed = time.monotonic() - started
        cpu_pct = 100 * (cpu_ticks(reader.pid)-ticks)/os.sysconf("SC_CLK_TCK")/elapsed
        check(len(stamps) == count, "incomplete finite capture")
        reader.stdin.write(b"STOP\n")
        check(reader.wait(timeout=2) == 0, "benchmark stop")
        running(pid)
    dt = [b-a for a, b in zip(stamps, stamps[1:])]
    actual = 1e9 * len(dt) / sum(dt)
    return {"arch": os.uname().machine, "kernel": os.uname().release, "hz": hz,
            "cpu": cpu, "channels": len(ids), "samples": count, "missed": missed,
            "actual_hz": round(actual, 4), "error_pct": round(100*abs(actual-hz)/hz, 5),
            "reader_cpu_pct_one_core": round(cpu_pct, 3), "elapsed_s": round(elapsed, 5),
            "interval_us": distribution(dt), "abs_jitter_us": distribution([abs(t-us*1000) for t in dt]),
            "span_us": distribution(spans)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("collector")
    parser.add_argument("example")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--seconds", type=float, default=3)
    parser.add_argument("--hz", type=int, choices=[100, 1000, 5000, 10000], nargs="+", default=[1000, 5000, 10000])
    parser.add_argument("--cpu", type=int, default=-1)
    args = parser.parse_args()
    if not 0.1 <= args.seconds <= 120:
        parser.error("--seconds must be between 0.1 and 120")
    scope_file = Path("/proc/sys/kernel/yama/ptrace_scope")
    scope = int(scope_file.read_text()) if scope_file.exists() else 0
    status = Path("/proc/self/status").read_text().splitlines()
    privileged = any(int(line.split()[1], 16) & (1 << 19) for line in status if line.startswith("CapEff:"))
    if scope == 3 or (scope == 2 and not privileged):
        print("SKIP: parent observation denied by system policy")
        return 77
    check(ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) == 0, "cannot adopt test processes")
    if args.check:
        test(args.collector, args.example)
    else:
        for hz in args.hz:
            print(json.dumps(measure(args.collector, args.example, hz, args.seconds, args.cpu)), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
