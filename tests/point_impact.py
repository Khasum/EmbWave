"""Opt-in M11.5 measurement on this script's own point-impact process.

Python 3.8+, Linux. Write JSON Lines to stdout; diagnostics go to stderr.
See docs/m115-point-impact.md for the definitions and comparison procedure.
"""
import argparse
import ctypes
import json
import os
from pathlib import Path
import platform
import random
import re
import select
import shutil
import sys
import time

from hw_breakpoint_line import tool
from point_live import process, reader_for, response, send, wait_ack
from point_multi_live import Point, group
from watch_live import check


SOURCE = Path(__file__).with_name("point_impact_target.cpp")
KEYS = ["frame_id"] + ["value" + str(i) for i in range(1, 8)]
NO_SAMPLE = 1000000   # beyond the largest possible measured run
BASELINE = (0, 0, 1)


def locations(exe):
    build = re.search(r"Build ID: ([\da-f]+)", tool("readelf", "-W", "-n", exe))[1]
    segments = []
    for row in tool("readelf", "-W", "-l", exe).splitlines():
        parts = row.split()
        if parts[:1] == ["LOAD"] and "E" in "".join(parts[6:-1]):
            segments.append(tuple(int(parts[i], 16) for i in (1, 2, 4)))
    lines = SOURCE.read_text(encoding="utf-8").splitlines()
    rows = tool("readelf", "-W", "--debug-dump=decodedline", exe)
    offsets = []
    for name in ("received", "parsed", "processed", "sent"):
        line, = (i for i, s in enumerate(lines, 1) if s.strip() == name + " = sequence;")
        pattern = r"^\s*point_impact_target\.cpp\s+%d\s+(0x[0-9a-fA-F]+)" % line
        pc, = {int(v, 16) for v in re.findall(pattern, rows, re.MULTILINE)}
        resolved = tool("addr2line", "-s", "-e", exe, hex(pc)).split()[0]
        check(resolved == "{}:{}".format(SOURCE.name, line), "ambiguous instruction")
        position, = (off + pc - base for off, base, size in segments if base <= pc < base + size)
        offsets.append(position)
    check(len(set(offsets)) == 4, "need four distinct stores")
    return build, offsets


def cpu_clock(pid):
    clock = ctypes.c_int()
    if ctypes.CDLL(None).clock_getcpuclockid(pid, ctypes.byref(clock)):
        raise RuntimeError("unable to measure collector CPU time")
    return clock.value


def peak_kib(pid):
    text = Path("/proc/{}/status".format(pid)).read_text()
    return int(re.search(r"VmHWM:\s+(\d+)", text)[1])


def output(data):
    print(json.dumps(data, separators=(",", ":"), allow_nan=False), flush=True)


def load_plan(reader, task, build, offsets, count, width, every):
    points = []
    for tag, offset in zip("ABCD"[:count], offsets):
        ids = ()
        if width:
            send(reader, "LOCALS {} {}".format(build, offset))
            msg = response(reader, "locals")
            check(msg["offset"] == str(offset) and msg["buildId"] == build, "catalogue mismatch")
            if not msg["fields"] and "libdw" in msg["note"]:
                print("SKIP: local snapshots need libdw", file=sys.stderr)
                sys.exit(77)
            names = {f["name"]: f for f in msg["fields"] if not f["reason"]}
            for name in KEYS[:width]:
                check(name in names and names[name]["bytes"] == 8 and names[name]["kind"] == "u",
                      "missing scalar {} at {}: {}".format(name, tag, msg["fields"]))
            ids = tuple(names[name]["id"] for name in KEYS[:width])
        points.append(Point(tag, task, offset, every, ids))
    return points


def packet(reader, deadline):
    def read(n):
        b = bytearray()
        while len(b) < n:
            left = deadline - time.monotonic()
            check(left > 0 and select.select([reader.stdout], [], [], left)[0], "reader timeout")
            chunk = os.read(reader.stdout.fileno(), n - len(b))
            check(chunk, "collector closed before final reconciliation")
            b.extend(chunk)
        return bytes(b)
    size = int.from_bytes(read(4), "big")
    check(0 < size <= 2**20, "invalid packet size")
    return read(size)


class InterruptedTrial(Exception):
    """No reliable command boundary remains. Never reuse this worker."""


def measure(target, reader, hz, slots):
    # Retain the framed bytes until after DISARM. Parsing tens of thousands
    # of event values inside the business window would benchmark Python too.
    packets = []
    if reader:
        cpu = cpu_clock(reader.pid)
        before = time.clock_gettime_ns(cpu)
    drain_start = time.process_time_ns()
    start = time.monotonic_ns()
    deadline = time.monotonic() + slots / hz + 6
    try:
        result = collect(target, reader, hz, slots, deadline, packets)
    except (AssertionError, OSError, RuntimeError, ValueError) as exc:
        # The worker may still be emitting a result when the collector
        # terminates early. An incomplete matrix must not be summarized.
        raise InterruptedTrial(str(exc)) from exc
    elapsed = time.monotonic_ns() - start
    cost = time.clock_gettime_ns(cpu) - before if reader else 0
    drain = time.process_time_ns() - drain_start
    check(result["hz"] == hz and result["scheduled"] == slots and
          result["completed"] + result["skipped"] == slots and result["completed"] > 0,
          "bad workload totals")
    result["collector_cpu_ns"] = cost
    result["reader_cpu_ns"] = drain
    result["wall_ns"] = elapsed
    result["collector_peak_kib"] = peak_kib(reader.pid) if reader else 0
    result["target_peak_kib"] = peak_kib(target.pid)
    result["wire_bytes"] = sum(len(p) + 4 for p in packets)
    return result, packets


def collect(target, reader, hz, slots, deadline, packets):
    send(target, "run {} {}".format(hz, slots))
    result = None
    while True:
        pipes = ([] if result else [target.stdout]) + ([reader.stdout] if reader else [])
        ready = select.select(pipes, [], [], max(0, deadline - time.monotonic()))[0]
        check(ready, "fixture or collector timed out")
        if target.stdout in ready:
            result = json.loads(target.stdout.readline())
            if not reader:
                break
            send(reader, "DISARM")
        if reader and reader.stdout in ready:
            raw = packet(reader, deadline)
            if raw.startswith(b'{"type":"error"'):
                raise RuntimeError("collector failed: " + json.loads(raw)["code"])
            packets.append(raw)
            if raw.startswith(b'{"type":"ended"'):
                check(result is not None, "all points stopped before workload completed")
                break
    return result


def verify(result, packets, points):
    n = result["completed"]
    first = result.pop("start_ns")
    last = first + result["elapsed_ns"]
    by_tag = {p.tag: p for p in points}
    prior = {tag: 0 for tag in by_tag}
    prior_id = prior.copy()
    records = prior.copy()
    done = {}
    for raw in packets:
        msg = json.loads(raw)
        kind = msg["type"]
        if kind in ("idle", "ended"):
            continue
        tag = msg["tag"]
        check(tag not in done and tag in by_tag, "unexpected point")
        point = by_tag[tag]
        check(kind in ("events", "done"), "point {} stopped: {}".format(tag, msg.get("code")))
        for event in msg.get("events", []):
            ns = int(event[0])
            check(first <= ns <= last and prior[tag] <= ns, "invalid device timestamp")
            prior[tag] = ns
            if point.ids:
                values = event[2]
                seq = int(values[0])
                check(prior_id[tag] < seq <= n and seq % point.every == 0, "bad frame sequence")
                check(values == [str(seq + i) for i in range(len(point.ids))], "wrong snapshot")
                prior_id[tag] = seq
            else:
                check(len(event) == 2, "unexpected snapshot")
            records[tag] += 1
        if kind == "done":
            expected = n // point.every
            lost = int(msg["lost"])
            check(int(msg["hits"]) == n and records[tag] + lost == expected, "unreconciled totals")
            done[tag] = (records[tag], lost, int(msg["throttle"]))
    check(len(done) == len(points), "incomplete final status")
    result.update(hits=n * len(points), received=sum(records.values()),
                  filtered=sum(n - n // p.every for p in points),
                  lost=sum(s[1] for s in done.values()), throttled=sum(s[2] for s in done.values()))
    result["status"] = "loss" if result["lost"] or result["throttled"] else "ok"
    return result


def trial(target, args, build, offsets, hz, case):
    count, width, every = case
    warm = hz * args.warm_ms // 1000
    slots = hz * args.ms // 1000
    if not count:
        if warm:
            measure(target, None, hz, warm)
        return verify(*measure(target, None, hz, slots), [])
    with reader_for(args.collector, target.pid) as reader:
        info = response(reader, "threads")
        task, = info["threads"]
        check(info["buildId"] == build and task["tid"] == target.pid, "wrong measurement target")
        points = load_plan(reader, task, build, offsets, count, width, every)
        if warm:
            group(reader, build, points, args.target, target.pid)
            measure(target, reader, hz, warm)
        # Use the same warmed collector but a fresh group so the first
        # eligible frame is always N, even when warmup skipped some frames.
        group(reader, build, points, args.target, target.pid)
        stats, packets = measure(target, reader, hz, slots)
        send(reader, "STOP")
        check(reader.wait(timeout=3) == 0, "unclean reader exit")
    return verify(stats, packets, points)


def environment():
    def values(pattern, filename, match):
        result = set()
        for directory in Path("/sys").glob(pattern):
            try:
                obj = directory / filename
                if match and not re.search(match, (directory / "type").read_text(), re.I):
                    continue
                result.add(obj.read_text().strip())
            except OSError:
                continue
        return sorted(result)
    return dict(kernel=platform.release(), arch=platform.machine(), cpus=len(os.sched_getaffinity(0)),
                governor=values("devices/system/cpu/cpufreq/policy*", "scaling_governor", ""),
                cpu_millicelsius=values("class/thermal/thermal_zone*", "temp", "cpu"),
                load1=os.getloadavg()[0],
                max_sample_rate=int(Path("/proc/sys/kernel/perf_event_max_sample_rate").read_text()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("collector")
    parser.add_argument("target", type=Path)
    parser.add_argument("--hz", type=int, choices=[1000, 5000, 10000], nargs="+", default=[1000, 5000, 10000])
    parser.add_argument("--rounds", type=int, choices=range(1, 11), default=3)
    parser.add_argument("--ms", type=int, choices=range(100, 2001), metavar="100..2000", default=600)
    parser.add_argument("--warm-ms", type=int, choices=range(0, 501), metavar="0..500", default=80)
    parser.add_argument("--seed", type=int, default=115)
    parser.add_argument("--smoke", action="store_true")
    args = parser.parse_args()
    if len(set(args.hz)) != len(args.hz):
        parser.error("--hz values must be distinct")
    if not all(shutil.which(t) for t in ("readelf", "addr2line")):
        return 77
    args.target = args.target.resolve()
    build, offsets = locations(args.target)
    cases = [(count, width, every) for count in (1, 4)
             for width, every in [(0, NO_SAMPLE), (0, 1), (1, 1), (4, 1), (8, 1), (8, 10)]]
    if args.smoke:
        args.rounds, args.hz, args.ms, args.warm_ms = 1, [1000], 100, 20
        cases = [(1, 0, NO_SAMPLE), (1, 0, 1), (4, 8, 1), (4, 8, 10)]
    seed = random.Random(args.seed)
    bad = 0
    checksums = {}
    with process([args.target]) as target:
        wait_ack(target, "ready")
        with reader_for(args.collector, target.pid) as reader:
            info = response(reader, "threads", allow_skip=True)
            task, = info["threads"]
            send(reader, "SLOTS {} {} {} {}".format(build, task["tid"], task["start"], offsets[0]))
            reply = response(reader, "slots", allow_skip=True)
            available = reply["available"]
            send(reader, "STOP")
            check(reader.wait(timeout=2) == 0, "slot check did not finish")
        output(dict(type="start", build=build, available=available, seed=args.seed, rounds=args.rounds,
                    ms=args.ms, warm_ms=args.warm_ms, hz=args.hz, **environment()))
        if args.smoke and available < 4:
            return 77
        # Keep the baseline on both sides of every independently shuffled
        # block. Save the original trial order, including all failed trials.
        for r in range(1, args.rounds + 1):
            for hz in args.hz[::1 if r % 2 else -1]:
                order = cases[:]
                seed.shuffle(order)
                for idx, case in enumerate([BASELINE] + order + [BASELINE]):
                    record = dict(type="trial", hz=hz, round=r, order=idx, points=case[0],
                                  fields=case[1], every=case[2])
                    try:
                        check(case[0] <= available, "insufficient execution slots")
                        data = trial(target, args, build, offsets, hz, case)
                        check(checksums.setdefault(data["completed"], data["checksum"]) == data["checksum"],
                              "workload checksum changed")
                        record.update(data)
                    except InterruptedTrial as exc:
                        output(dict(record, status="failed", reason=str(exc)[:200]))
                        print("aborting incomplete measurement:", exc, file=sys.stderr)
                        return 1
                    except (AssertionError, OSError, RuntimeError, ValueError) as exc:
                        record.update(status="failed", reason=str(exc)[:200])
                    output(record)
                    if record["status"] != "ok":
                        print("non-clean trial:", record["status"], hz, case, record.get("reason", ""),
                              file=sys.stderr, flush=True)
                        bad += 1
                        if args.smoke and record["status"] == "failed":
                            return 1
                    check(target.poll() is None, "workload exited")
        target.stdin.close()
        check(target.wait(timeout=3) == 0, "unclean target exit")
    output(dict(type="end", non_clean=bad, **environment()))
    return 2 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
