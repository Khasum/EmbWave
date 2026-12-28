"""Verify device timestamps and business keys from a real three-thread pipeline.

Usage: python3 tests/point_frames_live.py EMBWAVE_COLLECTOR POINT_FRAMES
"""
from pathlib import Path
import re
import select
import shutil
import statistics
import sys
import time

from hw_breakpoint_line import tool
from point_live import process, reader_for, response, send, wait_ack
from point_multi_live import Point, group, slots
from watch_live import check, receive


SOURCE = Path(__file__).resolve().parents[1] / "examples" / "point_frames.cpp"
SITES = [("A", "received", "ew-recv"), ("B", "parsed", "ew-recv"),
         ("C", "processed", "ew-algo"), ("D", "sent", "ew-send")]
FRAMES = range(18425, 19425)


def locations(exe):
    build = re.search(r"Build ID: ([\da-f]+)", tool("readelf", "-W", "-n", exe))[1]
    segments = []
    for row in tool("readelf", "-W", "-l", exe).splitlines():
        parts = row.split()
        if parts[:1] == ["LOAD"] and "E" in "".join(parts[6:-1]):
            segments.append(tuple(int(parts[i], 16) for i in (1, 2, 4)))
    lines = SOURCE.read_text(encoding="utf-8").splitlines()
    rows = tool("readelf", "-W", "--debug-dump=decodedline", exe)
    positions = {}
    for tag, store, _ in SITES:
        line, = (i for i, s in enumerate(lines, 1) if s.strip() == store + " = frame_id;")
        pattern = r"^\s*point_frames\.cpp\s+%d\s+(0x[0-9a-fA-F]+)" % line
        pc, = {int(v, 16) for v in re.findall(pattern, rows, re.MULTILINE)}
        check(tool("addr2line", "-s", "-e", exe, hex(pc)).split()[0] == "{}:{}".format(SOURCE.name, line),
              "unresolved source statement at " + tag)
        positions[tag], = (off + pc - base for off, base, size in segments if base <= pc < base + size)
    check(len(set(positions.values())) == 4, "distinct stores required")
    return build, positions


def configure(reader, build, positions):
    initial = response(reader, "threads", allow_skip=True)
    check(initial["buildId"] == build, "fixture image mismatch")
    tasks = {t["name"]: t for t in initial["threads"]}
    check(len({tasks[name]["tid"] for _, _, name in SITES}) == 3, "expected three worker threads")
    plan = []
    for tag, _, name in SITES:
        offset = positions[tag]
        if tag != "B":
            available = slots(reader, build, tasks[name], offset, initial=(tag == "A"))
            if not available:
                print("SKIP: no slots on", name)
                sys.exit(77)
        send(reader, "LOCALS {} {}".format(build, offset))
        msg = response(reader, "locals")
        check(msg["buildId"] == build and msg["offset"] == str(offset), "catalogue identity")
        if not msg["fields"] and "libdw" in msg["note"]:
            print("SKIP:", msg["note"])
            sys.exit(77)
        fields = {f["name"]: f["id"] for f in msg["fields"] if not f["reason"]}
        keys = ["frame_id", "point_count"]
        if tag == "C":
            keys.extend(["process_time", "target_speed"])
        check(set(keys) <= fields.keys(), "unavailable fields at {}: {}".format(tag, msg))
        plan.append(Point(tag, tasks[name], offset, ids=tuple(fields[k] for k in keys)))
    return plan


def collect(reader, target, plan):
    active = {p.tag: p for p in plan}
    samples = {p.tag: {} for p in plan}
    start = time.monotonic_ns()
    send(target, "frames")
    deadline = time.monotonic() + 10
    stopping = False
    while active:
        pipes = [reader.stdout] if stopping else [reader.stdout, target.stdout]
        ready = select.select(pipes, [], [], max(0, deadline - time.monotonic()))[0]
        check(ready, "pipeline timed out")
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
        check(msg["type"] in ("events", "done") and tag in active, "unexpected status: " + str(msg)[:180])
        check(msg["lost"] == msg["throttle"] == "0", "loss or throttling at " + tag)
        for timestamp, _, values in msg.get("events", []):
            ns, frame = int(timestamp), int(values[0])
            check(start <= ns <= time.monotonic_ns(), "wrong clock domain")
            check(frame in FRAMES and frame not in samples[tag], "invalid or duplicate frame")
            expected = [frame, 2048 + frame % 23]
            if tag == "C":
                expected.extend([60 + frame % 40, (frame & 63) * 0.25])
            check([float(v) for v in values] == expected, "incorrect snapshot at " + tag)
            samples[tag][frame] = ns
        if msg["type"] == "done":
            check(stopping and int(msg["hits"]) == len(FRAMES), "wrong hit count")
            check(list(samples[tag]) == list(FRAMES[active[tag].every - 1::active[tag].every]),
                  "wrong business keys at " + tag)
            del active[tag]
    response(reader, "ended")
    return samples


def verify(samples):
    intervals = {"AB": [], "BC": [], "CD": [], "AD": []}
    for frame in FRAMES:
        for pair, values in intervals.items():
            begin, end = (samples[tag].get(frame) for tag in pair)
            if begin is not None and end is not None:
                check(begin < end, "out-of-order timestamps at {} in frame {}".format(pair, frame))
                values.append(end - begin)
    check(len(intervals["AB"]) == len(intervals["AD"]) == len(FRAMES), "missing endpoints")
    check(len(intervals["BC"]) == len(intervals["CD"]) == len(samples["C"]), "filled a missing C")
    print("PASS: stage count and median in us:", ", ".join(
        "{}={}/{:.3f}".format(pair, len(values), statistics.median(values) / 1000)
        for pair, values in intervals.items()))


def main(collector, sample):
    if not all(shutil.which(tool_name) for tool_name in ("readelf", "addr2line")):
        print("SKIP: GNU binutils required")
        return 77
    exe = Path(sample).resolve()
    build, positions = locations(exe)
    with process([exe, "--controlled"]) as target:
        wait_ack(target, "ready")
        with reader_for(collector, target.pid) as reader:
            plan = configure(reader, build, positions)
            # Reuse the same frame numbers in a separate run with missing C records.
            for every in (1, 2):
                plan[2].every = every
                group(reader, build, plan, exe, target.pid)
                verify(collect(reader, target, plan))
            send(reader, "STOP")
            check(reader.wait(timeout=3) == 0, "collector did not exit")
        target.stdin.close()
        check(target.wait(timeout=3) == 0, "fixture did not exit")
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
