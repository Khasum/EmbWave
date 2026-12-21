"""Verify one complete collector stream using the generated snapshot_pb2 module.

    python tests/proto_check.py capture.bin [--jsonl same_snapshots.jsonl]

The optional JSONL must come from encoding the same samples twice. Two separate
collector runs will not match. Output contains only aggregate metrics.
"""
import argparse
import json
import math
import struct
import sys
from contextlib import nullcontext
from pathlib import Path

import snapshot_pb2


MAX_FRAME = 16 * 1024 * 1024


class InvalidCapture(Exception):
    pass


def check(condition, label):
    if not condition:
        raise InvalidCapture(label)


def frames(stream):
    while True:
        prefix = stream.read(4)
        if not prefix:
            return
        check(len(prefix) == 4, "truncated length prefix")
        size, = struct.unpack(">I", prefix)
        check(0 < size <= MAX_FRAME, "invalid frame length")
        payload = stream.read(size)
        check(len(payload) == size, "truncated payload")
        yield snapshot_pb2.Snapshot.FromString(payload), size + 4


def match_value(value, other, path):
    if hasattr(value, "DESCRIPTOR"):
        match_json(value, other, path)
    elif isinstance(value, float):
        check(type(other) in (int, float) and math.isfinite(value) and value == other, path)
    else:
        check(type(value) is type(other) and value == other, path)


def match_json(message, row, path="snapshot"):
    """Compare native uint64 integers and round-trip doubles, including presence."""
    fields = message.DESCRIPTOR.fields_by_name
    check(isinstance(row, dict) and all(key in fields for key in row), path + " keys")
    for name, field in fields.items():
        label = path + "." + name
        value = getattr(message, name)
        other = row.get(name)
        repeated = (field.is_repeated if hasattr(field, "is_repeated")
                    else field.label == field.LABEL_REPEATED)
        if repeated:
            if not value and other is None:
                continue
            check(isinstance(other, list) and len(value) == len(other), label + " length")
            for a, b in zip(value, other):
                match_value(a, b, label)
        elif message.HasField(name):
            match_value(value, other, label)
        else:
            check(other is None, label + " presence")


def require(message, names):
    for name in names.split():
        check(message.HasField(name), message.DESCRIPTOR.name + "." + name + " absent")


def validate_cpus(frame, prev):
    cpus = {c.name: c for c in frame.cpus}
    old = {c.name: c for c in prev.cpus}
    check(len(cpus) == len(frame.cpus), "duplicate CPU")
    if frame.cpu_complete:
        check("cpu" in cpus and len(cpus) == frame.online_cpus + 1 and frame.online_cpus,
              "online CPU count")
    for name, cpu in cpus.items():
        check(name and len(cpu.ticks) == 8, "CPU identity or tick count")
        ticks = old[name].ticks if name in old else cpu.ticks
        delta = [a - b for a, b in zip(cpu.ticks, ticks)]
        total = sum(delta)
        hotplug = name == "cpu" and (not frame.cpu_complete or cpus.keys() != old.keys())
        if not total or min(delta) < 0 or hotplug:
            check(not cpu.HasField("busy_pct") and not cpu.pct, "CPU baseline")
        else:
            require(cpu, "busy_pct")
            busy = 100 * (total - delta[3] - delta[4]) / total
            check(math.isclose(cpu.busy_pct, busy) and len(cpu.pct) == 8, "CPU busy rate")
            check(all(math.isclose(a, b * 100 / total) for a, b in zip(cpu.pct, delta)),
                  "CPU component rates")


def validate_processes(frame, prev):
    check(frame.process_count == len(frame.processes), "process count")
    check(frame.thread_count == sum(p.threads for p in frame.processes), "thread count")
    old = {p.pid: p for p in prev.processes}
    seen = set()
    for p in frame.processes:
        require(p, "pid ppid name state start_ticks cpu_ticks threads rss_bytes virt_bytes")
        check(p.pid > 0 and p.pid not in seen and len(p.state) == 1, "process identity")
        check(p.rss_bytes % frame.host.page_size == 0, "RSS page units")
        seen.add(p.pid)
        prior = old.get(p.pid)
        if prior is None or prior.start_ticks != p.start_ticks or p.cpu_ticks < prior.cpu_ticks:
            check(not p.HasField("cpu_pct"), "process CPU baseline")
        else:
            require(p, "cpu_pct")
            expected = (p.cpu_ticks - prior.cpu_ticks) * 1e11 / frame.host.clock_ticks / frame.elapsed_ns
            check(math.isclose(p.cpu_pct, expected), "process CPU rate")
        if p.pid == frame.collector.pid:
            stats = frame.collector
            check(stats.HasField("rss_bytes") and stats.rss_bytes == p.rss_bytes, "collector RSS")
            check(stats.HasField("cpu_pct") == p.HasField("cpu_pct") and stats.cpu_pct == p.cpu_pct,
                  "collector CPU accounting")
    if frame.processes_complete:
        check(not frame.skipped_processes and frame.collector.pid in seen, "complete process table")


def validate(frame, prev, seq):
    require(frame, "host collector cpu_complete processes_complete network_complete "
                   "filesystems_complete skipped_processes process_count thread_count")
    check(frame.schema_version == 1 and frame.seq == seq, "schema version or sequence")
    check(frame.session_id and frame.monotonic_ns > 0 and frame.interval_ms > 0, "session timing")
    check(frame.host.clock_ticks and frame.host.page_size, "host units")
    check(frame.host.arch.lower() in ("x86_64", "amd64", "aarch64", "arm64"), "architecture")
    stats = frame.collector
    require(stats, "sample_us skipped_intervals dropped_snapshots")
    check(stats.pid and stats.version, "collector identity")
    if seq == 1:
        check(not frame.HasField("elapsed_ns") and not stats.HasField("cpu_pct"), "first interval")
        for nic in frame.interfaces:
            check(not nic.rx.HasField("bytes_per_sec") and not nic.tx.HasField("bytes_per_sec"),
                  "network baseline")
    else:
        check(frame.session_id == prev.session_id and frame.host == prev.host
              and stats.pid == prev.collector.pid, "session changed")
        check(frame.monotonic_ns - prev.monotonic_ns == frame.elapsed_ns > 0, "elapsed time")
        check(stats.skipped_intervals >= prev.collector.skipped_intervals and
              stats.dropped_snapshots >= prev.collector.dropped_snapshots, "counter reset")
    if stats.HasField("cpu_pct"):
        check(math.isfinite(stats.cpu_pct) and stats.cpu_pct >= 0, "collector CPU rate")
    memory = frame.memory
    if memory.HasField("used_bytes"):
        require(memory, "total_bytes available_bytes")
        check(memory.used_bytes + memory.available_bytes == memory.total_bytes, "memory counters")
    previous = {nic.name: nic for nic in prev.interfaces}
    for nic in frame.interfaces:
        require(nic, "name rx tx")
        prior = previous.get(nic.name)
        same = prior is not None and prior.ifindex == nic.ifindex and prior.operstate == nic.operstate
        for label in ("rx", "tx"):
            direction = getattr(nic, label)
            fields = "bytes packets errors dropped"
            require(direction, fields)
            old = getattr(prior, label) if same else None
            if old is None or any(getattr(direction, k) < getattr(old, k) for k in fields.split()):
                check(not direction.HasField("bytes_per_sec"), "network reset")
            else:
                expected = (direction.bytes - old.bytes) * 1e9 / frame.elapsed_ns
                check(direction.HasField("bytes_per_sec") and
                      math.isclose(direction.bytes_per_sec, expected), "network delta rate")
    validate_cpus(frame, prev)
    validate_processes(frame, prev)


def verify(stream, jsonl):
    prev = snapshot_pb2.Snapshot()
    count = total_bytes = total_procs = total_us = max_us = 0
    skipped_procs = weighted_ns = partial = 0
    cpu_sum = 0.0
    peak_rss = None
    try:
        for frame, size in frames(stream):
            validate(frame, prev, count + 1)
            if jsonl is not None:
                line = jsonl.readline()
                check(line, "missing JSONL row")
                match_json(frame, json.loads(line))
            if count == 0:
                first_ns, first_bytes = frame.monotonic_ns, size
            stats = frame.collector
            if stats.HasField("rss_bytes"):
                peak_rss = max(peak_rss or 0, stats.rss_bytes)
            if stats.HasField("cpu_pct"):
                cpu_sum += stats.cpu_pct * frame.elapsed_ns
                weighted_ns += frame.elapsed_ns
            total_bytes += size
            total_us += stats.sample_us
            max_us = max(max_us, stats.sample_us)
            total_procs += frame.process_count
            skipped_procs += frame.skipped_processes
            partial += not frame.processes_complete
            count += 1
            prev = frame
        check(count, "empty capture")
        check(jsonl is None or not jsonl.read(1), "extra JSONL data")
    except InvalidCapture as exc:
        raise InvalidCapture("frame {}: {}".format(count + 1, exc)) from None

    span = (prev.monotonic_ns - first_ns) / 1e9
    return {
        "arch": prev.host.arch.lower(), "frames": count, "interval_ms": prev.interval_ms,
        "span_s": span, "frame_bytes_mean": total_bytes / count,
        "stream_bytes_per_s": (total_bytes - first_bytes) / span if span else None,
        "process_count_mean": total_procs / count, "process_partial_frames": partial,
        "skipped_processes": skipped_procs, "rss_peak_bytes": peak_rss,
        "sample_us_mean": total_us / count, "sample_us_max": max_us,
        "collector_cpu_pct": cpu_sum / weighted_ns if weighted_ns else None,
        "cpu_coverage_s": weighted_ns / 1e9, "skipped_intervals": prev.collector.skipped_intervals,
        "dropped_snapshots": prev.collector.dropped_snapshots, "jsonl_matched": True if jsonl else None,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--jsonl", type=Path, help="the exact same samples encoded as JSONL")
    args = parser.parse_args()
    with args.capture.open("rb") as source, (args.jsonl.open("rb") if args.jsonl else nullcontext()) as rows:
        print(json.dumps(verify(source, rows), allow_nan=False))


if __name__ == "__main__":
    try:
        main()
    except InvalidCapture as exc:
        sys.exit("FAIL: " + str(exc))
    except Exception as exc:
        # Input data, host identifiers, paths and process details stay out of logs.
        sys.exit("FAIL: " + type(exc).__name__)
