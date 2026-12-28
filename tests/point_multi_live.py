"""Exercise one real multi-point Perf channel against its own PIE fixture.

Usage: python3 tests/point_multi_live.py EMBWAVE_COLLECTOR POINT_MULTI
"""
from dataclasses import dataclass
from pathlib import Path
import re
import select
import shutil
import sys
import time

from hw_breakpoint_line import relocate, tool
from point_live import process, reader_for, response, send, threads, wait_ack
from watch_live import check, receive, running


SOURCE = Path(__file__).resolve().parents[1] / "examples" / "point_multi.cpp"


def locations(exe):
    build = re.search(r"Build ID: ([\da-f]+)", tool("readelf", "-W", "-n", exe))[1]
    segments = []
    for row in tool("readelf", "-W", "-l", exe).splitlines():
        fields = row.split()
        if fields[:1] == ["LOAD"] and "E" in "".join(fields[6:-1]):
            segments.append(tuple(int(fields[i], 16) for i in (1, 2, 4)))

    def offset(pc):
        pos, = (off + pc - base for off, base, size in segments if base <= pc < base + size)
        return pos

    # For oversubscription use real instruction boundaries in this same binary.
    # Only the two source stores are executed during the data test.
    lines = SOURCE.read_text(encoding="utf-8").splitlines()
    rows = tool("readelf", "-W", "--debug-dump=decodedline", exe)
    stores, instructions = [], set()
    for symbol, counter in (("parse_frame", "parsed"), ("send_frame", "sent")):
        asm = tool("objdump", "--no-show-raw-insn", "--disassemble=" + symbol, exe)
        ops = {int(v, 16) for v in re.findall(r"^\s*([0-9a-fA-F]+):\s+\S+", asm, re.MULTILINE)}
        line, = (i for i, s in enumerate(lines, 1) if s.strip() == counter + " = frame_id;")
        pattern = r"^\s*point_multi\.cpp\s+%d\s+(0x[0-9a-fA-F]+)" % line
        pc, = ops & {int(v, 16) for v in re.findall(pattern, rows, re.MULTILINE)}
        check(tool("addr2line", "-s", "-e", exe, hex(pc)).split()[0] == "{}:{}".format(SOURCE.name, line),
              "source line mismatch")
        stores.append(offset(pc))
        instructions.update(offset(op) for op in ops)
    check(stores[0] != stores[1], "stores must be distinct")
    return build, stores, sorted(instructions)


def catalogue(reader, build, offset):
    send(reader, "LOCALS {} {}".format(build, offset))
    msg = response(reader, "locals")
    check(msg["buildId"] == build and msg["offset"] == str(offset), "catalogue identity")
    if not msg["fields"] and "libdw" in msg["note"]:
        print("SKIP:", msg["note"])
        sys.exit(77)
    fields = {f["name"]: f["id"] for f in msg["fields"] if not f["reason"]}
    check({"frame_id", "velocity", "residual"} <= fields.keys(), "needed locals absent: " + str(msg))
    return fields


def slots(reader, build, task, offset, initial=False):
    send(reader, "SLOTS {} {} {} {}".format(build, task["tid"], task["start"], offset))
    msg = response(reader, "slots", allow_skip=initial)
    n = msg["available"]
    check(msg["tid"] == task["tid"] and type(n) is int and 0 <= n <= 16 and
          msg["capped"] is (n == 16), "invalid slot report")
    if initial and n < 2:
        print("SKIP: fewer than two available slots on the test thread")
        sys.exit(77)
    return n


@dataclass
class Point:
    tag: str
    task: dict
    offset: int
    every: int = 1
    ids: tuple = ()

    def spec(self):
        return "{}:{}:{}:{}:{}:{}".format(self.tag, self.task["tid"], self.task["start"], self.offset,
                                           self.every, ",".join(map(str, self.ids)) or "-")


def group(reader, build, points, exe, pid, reject=None):
    send(reader, "PING")
    send(reader, "GROUP {} {}".format(build, " ".join(p.spec() for p in points)))
    if reject:
        msg = response(reader, "rejected")
        check((msg["tag"], msg["code"]) == reject and msg["message"], "wrong rejection: " + str(msg))
        running(pid)
        return
    for p in points:
        msg = response(reader, "armed")
        check(msg["tag"] == p.tag and msg["tid"] == p.task["tid"] and msg["every"] == p.every and
              msg["offset"] == str(p.offset) and msg["pc"] == str(relocate(pid, exe, p.offset)) and
              msg.get("ids", []) == list(p.ids),
              "mismatched armed response: " + str(msg))
    check(response(reader, "started")["count"] == len(points), "group count")


def terminal(reader, tags, kind="done", ended=True):
    # An idle group can still report periodic empty event batches.
    left = set(tags)
    deadline = time.monotonic() + 4
    while left:
        msg = receive(reader, deadline)
        if msg["type"] == "idle":
            continue
        if msg["type"] == "events":
            check(not msg["events"] and msg["hits"] == "0", "unexpected idle hits")
            continue
        check(msg["type"] == kind and msg["tag"] in left, "unexpected point status: " + str(msg))
        if kind == "failed":
            check(msg["code"] == "thread" and msg["message"], "wrong thread exit diagnostic")
        else:
            check(msg["hits"] == msg["lost"] == msg["throttle"] == "0", "idle counters")
        left.remove(msg["tag"])
    if ended:
        response(reader, "ended")


def reservations(reader, observer, build, tasks, stores, instructions, exe, pid):
    parse, sender = tasks
    one, two = stores
    capacity = slots(reader, build, parse, one, True)
    other = slots(reader, build, sender, one, True)
    print("Slots: ew-parse={}, ew-send={}".format(capacity, other))
    send(reader, "SLOTS {} {} {} {}".format(build, parse["tid"], int(parse["start"]) + 1, one))
    msg = response(reader, "rejected")
    check(msg["code"] == "thread" and msg["message"], "stale TID accepted")
    first = Point("A", parse, one)
    bad = [(Point("A", parse, two), ("A", "duplicate")),
           (Point("B", parse, one, 5), ("B", "duplicate")),
           (Point("B", parse, two, 0), ("B", "command")),
           (Point("B", parse, two, 1, (0,)), ("B", "locals")),
           (Point("B", dict(sender, start=str(int(sender["start"]) + 1)), two), ("B", "thread"))]
    for point, reason in bad:
        group(reader, build, [first, point], exe, pid, reason)
        check(slots(observer, build, parse, one) == capacity, "rejected group leaked a slot")

    points = [Point(chr(65 + i), parse, instructions[i]) for i in range(min(16, capacity + 1))]
    if capacity < 16:
        group(reader, build, points, exe, pid, (points[-1].tag, "slots"))
        check(slots(observer, build, parse, one) == capacity, "over-budget group leaked slots")
        print("PASS: rejected {} real instructions, recovered all {} slots".format(capacity + 1, capacity))
    group(reader, build, points[:capacity], exe, pid)
    if capacity < 16:
        check(slots(observer, build, parse, one) == 0, "expected full thread")
        check(slots(observer, build, sender, one) == other, "unrelated thread capacity changed")
    send(reader, "DISARM A")
    terminal(reader, ["A"], ended=False)
    if capacity < 16:
        check(slots(observer, build, parse, one) == 1, "individual release failed")
    send(reader, "DISARM")
    terminal(reader, [p.tag for p in points[1:capacity]])
    check(slots(observer, build, parse, one) == capacity, "group release failed")
    print("PASS: duplicate, stale and unbound rejections, slot isolation and partial/full release")

    # Hold both workers' budgets at once on the idle fixture. Throughput and
    # ordering are checked separately below, with known, executable stores.
    if capacity + other <= 16:
        full = points[:capacity] + [
            Point(chr(65 + capacity + i), sender, instructions[i]) for i in range(other)]
        group(reader, build, full, exe, pid)
        check(all(slots(observer, build, t, one) == 0 for t in tasks), "worker budget not exhausted")
        send(reader, "DISARM")
        terminal(reader, [p.tag for p in full])
        check([slots(observer, build, t, one) for t in tasks] == [capacity, other], "leaked group slots")
        print("PASS: reserved and released {} + {} slots together".format(capacity, other))


def collect(reader, target, points, command, ack, bases, second_store, names):
    active = {p.tag: p for p in points}
    samples = {p.tag: [] for p in points}
    hits = {p.tag: 0 for p in points}
    start = time.monotonic_ns()
    send(target, command)
    stopping = False
    deadline = time.monotonic() + 9
    while active:
        left = deadline - time.monotonic()
        check(left > 0, "timed out collecting group")
        pipes = [reader.stdout] if stopping else [target.stdout, reader.stdout]
        ready = select.select(pipes, [], [], left)[0]
        if target.stdout in ready:
            wait_ack(target, ack)
            send(reader, "DISARM")
            stopping = True
        if reader.stdout not in ready:
            continue
        msg = receive(reader, deadline)
        if msg["type"] == "idle":
            continue
        tag = msg.get("tag")
        check(msg["type"] in ("events", "done") and tag in active, "unexpected event: " + str(msg)[:180])
        p = active[tag]
        check(msg["throttle"] == msg["lost"] == "0" and hits[tag] <= int(msg["hits"]) <= 1000,
              "counter inconsistency for " + tag)
        hits[tag] = int(msg["hits"])
        times = samples[tag]
        for timestamp, cpu, values in msg.get("events", []):
            now = int(timestamp)
            check(start <= now <= time.monotonic_ns() and (not times or now > times[-1]) and
                  type(cpu) is int and cpu >= 0, "timestamp or CPU mismatch")
            times.append(now)
            seq = bases[p.task["name"]] + len(times) * p.every
            residual = 127 - (seq & 255) if p.offset == second_store else (seq & 255) - 128
            expected = {"frame_id": seq, "residual": residual, "velocity": residual * .25}
            check(len(values) == len(names[tag]) and all(isinstance(v, str) for v in values),
                  "invalid fields for " + tag)
            for key, value in zip(names[tag], values):
                actual = float(value) if key == "velocity" else int(value)
                check(actual == expected[key], "mixed-up worker/site/field " + tag + " " + key)
        if msg["type"] == "done":
            check(stopping and hits[tag] == 1000 and len(times) == 1000 // p.every, "wrong count for " + tag)
            del active[tag]
    response(reader, "ended")
    print("PASS:", ", ".join("{}={}/{}".format(t, len(rows), hits[t]) for t, rows in samples.items()))
    return samples


def disconnects(collector, observer, build, tasks, stores, exe, pid):
    before = [slots(observer, build, t, stores[0]) for t in tasks]
    for how in ("STOP", "EOF"):
        with reader_for(collector, pid) as channel:
            threads(channel, build, pid)
            group(channel, build, [Point("P", tasks[0], stores[0]), Point("A", tasks[1], stores[1])],
                  exe, pid)
            if how == "STOP":
                send(channel, how)
            else:
                channel.stdin.close()
            check(channel.wait(timeout=3) == 0, "failed " + how)
        check([slots(observer, build, t, stores[0]) for t in tasks] == before, "slot leak on " + how)
        running(pid)
    print("PASS: STOP and control EOF released both workers' slots")


def exercise(reader, target, exe, build, tasks, stores):
    p, s = tasks
    first, second = stores
    fields = {offset: catalogue(reader, build, offset) for offset in stores}
    names = {"A": ("frame_id", "residual", "velocity"), "B": ("velocity", "frame_id", "residual"),
             "C": ("frame_id",), "D": ("frame_id", "residual")}

    def configured(tag, worker, offset, every):
        return Point(tag, worker, offset, every, tuple(fields[offset][key] for key in names[tag]))

    # Request tags out of alphabetical order, sharing both offsets across TIDs.
    points = [configured("B", p, second, 1), configured("A", p, first, 1),
              configured("D", s, second, 10), configured("C", s, first, 2)]
    group(reader, build, points, exe, target.pid)
    times = collect(reader, target, points, "both", "1001000 2001000",
                    {"ew-parse": 1000000, "ew-send": 2000000}, second, names)
    check(all(a <= b for a, b in zip(times["A"], times["B"])) and
          all(c <= d for c, d in zip(times["C"][4::5], times["D"])), "incorrect within-frame order")
    check(max(t[0] for t in times.values()) < min(t[-1] for t in times.values()),
          "worker sampling windows did not overlap")
    print("PASS: overlapping worker windows, ordered stores, shared addresses, field order")

    # Reuse the same catalogues and channel. One worker retires while the
    # surviving point is still armed and must deliver all of its samples.
    live = points[:3]
    group(reader, build, live, exe, target.pid)
    send(reader, "DISARM A")
    terminal(reader, ["A"], ended=False)
    send(target, "end-parse")
    wait_ack(target, "1001000 2001000")
    terminal(reader, ["B"], "failed", ended=False)
    collect(reader, target, [points[2]], "send", "1001000 2002000", {"ew-send": 2001000}, second, names)
    running(target.pid)
    print("PASS: independent disarm and worker exit left the other worker running")


def main(collector, sample):
    if not all(shutil.which(tool) for tool in ("readelf", "objdump", "addr2line")):
        print("SKIP: GNU binutils required")
        return 77
    exe = Path(sample).resolve()
    build, stores, instructions = locations(exe)
    with process([exe, "--controlled"]) as target:
        wait_ack(target, "ready")
        pid = target.pid
        with reader_for(collector, pid) as reader, reader_for(collector, pid) as observer:
            tasks = threads(reader, build, pid, allow_skip=True)
            threads(observer, build, pid, allow_skip=True)
            reservations(reader, observer, build, tasks, stores, instructions, exe, pid)
            disconnects(collector, observer, build, tasks, stores, exe, pid)
            exercise(reader, target, exe, build, tasks, stores)
            for channel in (reader, observer):
                send(channel, "STOP")
                check(channel.wait(timeout=3) == 0, "collector did not exit")
        target.stdin.close()
        check(target.wait(timeout=3) == 0, "fixture did not exit")
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
