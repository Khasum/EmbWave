"""M11.5 opt-in, same-process TCP disturbance check. Linux, Python 3.8+.

g++ -std=c++17 -O2 -g -pthread -fPIE -pie -Wl,--build-id -DEMBWAVE_TCP_POINTS \
    tests/throughput_probe.cpp -o point-tcp
python3 tests/point_tcp_impact.py COLLECTOR ./point-tcp --seconds 2 --rounds 2

All cases execute the same four marker stores per transmitted/received frame.
Only the measurement window hits these stores. A/B bracket send(), C/D
bracket validation at the receiver. Arrival is timestamped after D. A write
return and a receive completion need not occur in that order. The original
probe without EMBWAVE_TCP_POINTS retains its original timing and interface.
collector_cpu_pct covers the start gate, warmup, measurement and final drain.
It is quantized to scheduler ticks. cpu_pct is the workload's measurement only.
"""
import argparse
import json
import os
from pathlib import Path
import re
import select
import sys
import time

from fast_watch import cpu_ticks
from hw_breakpoint_line import tool
from point_live import process, reader_for, response, send, wait_ack
from point_multi_live import Point, group, slots
from watch_live import check, receive


SOURCE = Path(__file__).with_name("throughput_probe.cpp")
SITES = ("submitted", "sent", "received", "checkedFrame")


def locations(exe):
    build = re.search(r"Build ID: ([\da-f]+)", tool("readelf", "-W", "-n", exe))[1]
    segments = []
    for line in tool("readelf", "-W", "-l", exe).splitlines():
        parts = line.split()
        if parts[:1] == ["LOAD"] and "E" in "".join(parts[6:-1]):
            segments.append(tuple(int(parts[i], 16) for i in (1, 2, 4)))
    source = SOURCE.read_text(encoding="utf-8").splitlines()
    rows = tool("readelf", "-W", "--debug-dump=decodedline", exe)
    offsets = []
    for name in SITES:
        line, = (i for i, s in enumerate(source, 1) if s.strip() == "volatile Seq " + name + " = frame_id;")
        pattern = r"^\s*throughput_probe\.cpp\s+%d\s+(0x[0-9a-fA-F]+)" % line
        pcs = sorted(set(int(pc, 16) for pc in re.findall(pattern, rows, re.MULTILINE)))
        check(pcs, "missing marker; build with -g -DEMBWAVE_TCP_POINTS")
        # GCC 9 on ARM64 lists the prologue on the store line as well.
        # Require a reverse mapping to the store, not just a line-table row.
        resolved = [pc for pc in pcs if tool("addr2line", "-s", "-e", exe, hex(pc)).split()[0]
                    == "{}:{}".format(SOURCE.name, line)]
        check(resolved, "no matching instruction at " + name)
        pc = resolved[0]
        offset, = (off + pc - base for off, base, size in segments if base <= pc < base + size)
        offsets.append(offset)
    check(len(set(offsets)) == 4, "merged markers")
    return build, offsets


def attach(reader, exe, pid, layout, mode):
    build, offsets = layout
    info = response(reader, "threads", allow_skip=True)
    check(info["buildId"] == build, "wrong binary")
    tx, = (t for t in info["threads"] if t["tid"] == pid)
    rx, = (t for t in info["threads"] if t["name"] == "ew-tcp-rx")
    count = 1 if mode == "one_event" else 4
    plan = []
    for i in range(count):
        task = tx if i < 2 else rx
        offset = offsets[i]
        if i in (0, 2):
            check(slots(reader, build, task, offset) >= min(count, 2), "insufficient slots")
        ids = ()
        if count > 1:
            send(reader, "LOCALS {} {}".format(build, offset))
            catalog = response(reader, "locals")
            check(catalog["buildId"] == build and catalog["offset"] == str(offset), "wrong local catalog")
            ids = tuple(f["id"] for f in catalog["fields"] if f["name"] == "frame_id" and not f["reason"])
            check(len(ids) == 1, "missing frame_id at " + SITES[i])
        plan.append(Point("ABCD"[i], task, offset, ids=ids))
    group(reader, build, plan, exe, pid)
    return plan


def run_points(reader, target, plan, args):
    lo, hi = args.warmup * 1000, (args.warmup + args.seconds) * 1000
    active = {p.tag for p in plan}
    counts = {p.tag: 0 for p in plan}
    sequences = {p.tag: [] for p in plan if p.ids}
    hits = lost = throttle = 0
    ticks = cpu_ticks(reader.pid)
    start = time.monotonic()
    deadline = start + args.warmup + args.seconds + 8
    ping = start + 3
    stopping = False
    send(target, "continue")
    while active:
        if time.monotonic() >= ping:
            send(reader, "PING")
            ping += 3
        pipes = [reader.stdout] if stopping else [reader.stdout, target.stdout]
        ready = select.select(pipes, [], [], max(0, deadline - time.monotonic()))[0]
        check(ready, "TCP benchmark timed out")
        if target.stdout in ready:
            wait_ack(target, "done")
            send(reader, "DISARM")
            stopping = True
        if reader.stdout not in ready:
            continue
        msg = receive(reader, deadline)
        if msg["type"] == "idle":
            continue
        tag = msg.get("tag")
        check(msg["type"] in ("events", "done") and tag in active,
              "incomplete TCP observation: " + msg.get("code", msg["type"]))
        batch = msg.get("events", [])
        counts[tag] += len(batch)
        if tag in sequences:
            seqs = sequences[tag]
            for _, _, values in batch:
                seq = int(values[0])
                check(lo <= seq < hi and (not seqs or seq > seqs[-1]), "invalid frame ID")
                seqs.append(seq)
        if msg["type"] == "done":
            check(stopping and int(msg["hits"]) == counts[tag] + int(msg["lost"]), "counter mismatch")
            hits += int(msg["hits"])
            lost += int(msg["lost"])
            throttle += int(msg["throttle"])
            active.remove(tag)
    response(reader, "ended")
    cpu = 100 * (cpu_ticks(reader.pid) - ticks) / os.sysconf("SC_CLK_TCK") / (time.monotonic() - start)
    status = Path("/proc/{}/status".format(reader.pid)).read_text()
    rss = int(re.search(r"VmHWM:\s*(\d+)", status)[1])
    send(reader, "STOP")
    check(reader.wait(timeout=3) == 0, "collector exit")
    if sequences and not lost:
        check(all(seq == sequences["A"] for seq in sequences.values()), "unmatched TCP frame IDs")
    return dict(points=len(plan), collector_cpu_pct=round(cpu, 3), collector_peak_kib=rss,
                hits=hits, records=sum(counts.values()), lost=lost, throttle=throttle)


def measure(args, layout, rate, mode):
    cmd = [args.probe, "--mbps", str(rate), "--seconds", str(args.seconds), "--warmup", str(args.warmup)]
    with process(cmd) as target:
        wait_ack(target, "ready")
        if mode == "baseline":
            send(target, "continue")
            check(select.select([target.stdout], [], [], args.warmup + args.seconds + 8)[0], "TCP timed out")
            wait_ack(target, "done")
            point = dict(points=0, collector_cpu_pct=None, collector_peak_kib=None,
                         hits=0, records=0, lost=0, throttle=0)
        else:
            with reader_for(args.collector, target.pid) as reader:
                plan = attach(reader, args.probe, target.pid, layout, mode)
                point = run_points(reader, target, plan, args)
        text, _ = target.communicate(b"continue\n", timeout=5)
        check(target.returncode == 0, "TCP workload failed")
        stats = json.loads(text)
        expected = point["points"] * stats["sent_frames"]
        check(stats["sent_frames"] == stats["received_frames"] and point["hits"] == expected,
              "TCP and hardware counts differ")
        del stats["start_mono_ns"]
        return dict(stats, **point)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("collector")
    parser.add_argument("probe", type=lambda p: Path(p).resolve())
    parser.add_argument("--seconds", type=int, choices=range(1, 61), default=2, metavar="1..60")
    parser.add_argument("--warmup", type=int, choices=range(0, 6), default=1, metavar="0..5")
    parser.add_argument("--rounds", type=int, choices=range(1, 11), default=2, metavar="1..10")
    parser.add_argument("--rates", type=int, nargs="+", choices=(375, 200), default=[375, 200])
    args = parser.parse_args()
    if len(set(args.rates)) != len(args.rates):
        parser.error("--rates values must be distinct")
    layout = locations(args.probe)
    modes = ["baseline", "one_event", "four_seq"]
    clean = True
    for i in range(args.rounds):
        for rate in args.rates:
            for mode in modes[::1 if i % 2 == 0 else -1]:
                result = measure(args, layout, rate, mode)
                clean &= not (result["lost"] or result["throttle"])
                print(json.dumps(dict(result, mode=mode, round=i + 1), sort_keys=True), flush=True)
    return 0 if clean else 2


if __name__ == "__main__":
    sys.exit(main())
