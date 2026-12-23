"""Linux black-box check. Usage: python3 collector_live.py /path/to/embwave-collector [--timeouts]"""
import json
import math
import os
from pathlib import Path
import select
import subprocess as sp
import sys
import time


def check(condition, label):
    if not condition:
        raise AssertionError(label)


def near(actual, expected, label):
    check(actual is not None and math.isclose(actual, expected, rel_tol=1e-5, abs_tol=0.01), label)


def proc(name):
    try:
        return (Path("/proc") / name).read_text(errors="replace").strip()
    except OSError:
        return ""


def reference():
    uptime = proc("uptime").split()
    memory = {row.split(":")[0]: int(row.split()[1]) * 1024
              for row in proc("meminfo").splitlines() if row.startswith(("MemTotal:", "SwapTotal:"))}
    return float(uptime[0]) if uptime else None, memory


def check_system(frame, before, after):
    host = frame["host"]
    aliases = {"arm64": "aarch64", "amd64": "x86_64"}
    arch = host["arch"].lower()
    machine = os.uname().machine.lower()
    check(aliases.get(arch, arch) == aliases.get(machine, machine), "host architecture")
    check(host["page_size"] == os.sysconf("SC_PAGE_SIZE"), "target page size")
    check(host["clock_ticks"] == os.sysconf("SC_CLK_TCK"), "target clock ticks")
    boot = proc("sys/kernel/random/boot_id")
    if boot:
        check(host["boot_id"] == boot, "boot identity")
    if before[0] is not None and after[0] is not None:
        check(before[0] - 0.1 <= frame["uptime_sec"] <= after[0] + 0.1, "uptime in seconds")
    if proc("stat").startswith("cpu "):
        check(any(c["name"] == "cpu" for c in frame["cpus"]), "visible host CPU missing")
    if "lo:" in proc("net/dev"):
        check(any(n["name"] == "lo" for n in frame["interfaces"]), "loopback interface missing")

    mem = frame["memory"]
    for key, field in (("MemTotal", "total_bytes"), ("SwapTotal", "swap_total_bytes")):
        if key in before[1] and before[1][key] == after[1].get(key):
            check(mem[field] == before[1][key], "memory capacity in bytes")
    if mem["available_bytes"] is not None and mem["total_bytes"] is not None:
        check(mem["used_bytes"] == mem["total_bytes"] - mem["available_bytes"], "memory used")
    if mem["swap_used_bytes"] is not None:
        check(0 <= mem["swap_used_bytes"] <= mem["swap_total_bytes"], "swap usage")
    for fs in frame["filesystems"]:
        if not fs["error"]:
            # Reserved blocks may be free but unavailable to an unprivileged writer.
            check(0 <= fs["used_bytes"] <= fs["total_bytes"], "filesystem usage")
            check(0 <= fs["available_bytes"] <= fs["total_bytes"] - fs["used_bytes"],
                  "filesystem availability")


def check_diagnostics(frame, disabled=False):
    d = frame["process_diagnostics"]
    rows = frame["processes"]
    reasons = ("vanished", "denied", "read_error", "malformed", "capped", "duplicate")
    check(sum(d[name] for name in reasons) == frame["skipped_processes"], "skip reasons")
    check(d["uid_missing"] == sum(p["uid"] is None for p in rows), "missing effective UID")
    check(d["path_missing"] == sum(p["exe_path"] == "" for p in rows), "missing requested path")
    check(d["disabled"] is disabled, "process enumeration mode")
    self_missing = not disabled and not any(p["pid"] == frame["collector"]["pid"] for p in rows)
    check(d["self_missing"] is self_missing, "missing collector row")
    complete = not (frame["skipped_processes"] or d["scan_failed"] or disabled or self_missing)
    check(frame["processes_complete"] is complete, "scan state consistent with causes")


def check_rates(frame, previous):
    raw = frame["monotonic_raw_ns"]
    if raw is not None:
        check(type(raw) is int and raw >= 0, "raw clock in nanoseconds")
        if previous.get("monotonic_raw_ns") is not None:
            check(raw > previous["monotonic_raw_ns"], "raw monotonic elapsed time")
    cpus = {cpu["name"]: cpu for cpu in frame["cpus"]}
    old = {cpu["name"]: cpu for cpu in previous.get("cpus", [])}
    if frame["online_cpus"] is not None:
        check("cpu" in cpus and len(cpus) == frame["online_cpus"] + 1, "online CPU count")
    for name, cpu in cpus.items():
        ticks = cpu["ticks"]
        check(len(ticks) == 8, "CPU tick vector")
        baseline = old[name]["ticks"] if name in old else ticks
        delta = [a - b for a, b in zip(ticks, baseline)]
        total = sum(delta)
        if min(delta) < 0 or not total or (name == "cpu" and cpus.keys() != old.keys()):
            check(cpu["busy_pct"] is None and cpu["pct"] is None, "CPU baseline")
        elif cpu["busy_pct"] is not None or frame["online_cpus"] is not None:
            near(cpu["busy_pct"], 100 * (total - delta[3] - delta[4]) / total, "CPU busy %")
            check(len(cpu["pct"]) == 8, "CPU percentage vector")
            for value, ticks in zip(cpu["pct"], delta):
                near(value, 100 * ticks / total, "CPU component %")

    old = {nic["name"]: nic for nic in previous.get("interfaces", [])}
    for nic in frame["interfaces"]:
        prior = old.get(nic["name"])
        for direction in ("rx", "tx"):
            now = nic[direction]
            rate = now["bytes_per_sec"]
            if not prior or any(nic.get(k) != prior.get(k) for k in ("ifindex", "operstate")):
                check(rate is None, "interface baseline")
                continue
            then = prior[direction]
            if any(now[k] < then[k] for k in ("bytes", "packets", "errors", "dropped")):
                check(rate is None, "interface counter reset")
            else:
                near(rate, (now["bytes"] - then["bytes"]) * 1e9 / frame["elapsed_ns"], "bytes/s")

    old = {(p["pid"], p["start_ticks"]): p for p in previous.get("processes", [])}
    for p in frame["processes"]:
        prior = old.get((p["pid"], p["start_ticks"]))
        if not prior or p["cpu_ticks"] < prior["cpu_ticks"]:
            check(p["cpu_pct"] is None, "process CPU baseline")
        else:
            ticks = p["cpu_ticks"] - prior["cpu_ticks"]
            near(p["cpu_pct"], ticks * 1e11 / frame["host"]["clock_ticks"] / frame["elapsed_ns"],
                 "process CPU %")


def stop(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=1)
        except sp.TimeoutExpired:
            child.kill()
            child.wait()


def snapshots(cmd):
    sleeper = sp.Popen(["sleep", "5"], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    try:
        before = reference()
        def raw_time():
            try:
                return time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW)
            except (AttributeError, OSError):
                return None
        raw_start = raw_time()
        sample = sp.Popen(cmd + ["--count", "3", "--interval-ms", "500"],
                          stdout=sp.PIPE, stderr=sp.DEVNULL)
        try:
            data, _ = sample.communicate(timeout=10)
            check(sample.returncode == 0, "finite run")
        finally:
            stop(sample)
        after = reference()
        raw_end = raw_time()
        frames = [json.loads(line) for line in data.splitlines()]
        check(len(frames) == 3, "snapshot count")
        previous = {}
        seen = False
        for seq, frame in enumerate(frames, 1):
            raw = frame["monotonic_raw_ns"]
            if raw_start is not None and raw_end is not None and raw is not None:
                check(raw_start <= raw <= raw_end, "raw clock within observation window")
            check(frame["seq"] == seq and frame["interval_ms"] == 500, "sequence or interval")
            elapsed = frame["elapsed_ns"]
            if previous:
                check(elapsed == frame["monotonic_ns"] - previous["monotonic_ns"] and elapsed > 0,
                      "monotonic elapsed time")
            else:
                check(elapsed is None, "first elapsed interval")
            check_system(frame, before, after)
            check_diagnostics(frame)
            check_rates(frame, previous)
            stats = frame["collector"]
            check(stats["pid"] == sample.pid and stats["sample_us"] >= 0, "collector statistics")
            check(stats["supports_paths"] is False, "unmanaged path requests disabled")
            rows = frame["processes"]
            check(len(rows) == frame["process_count"], "process count")
            check(sum(p["threads"] for p in rows) == frame["thread_count"], "thread count")
            check(isinstance(frame["processes_complete"], bool), "process scan completeness")
            for p in rows:
                check(p["exe_path"] is None, "unsolicited path in normal snapshot")
                if p["pid"] == sleeper.pid and p["ppid"] == os.getpid():
                    check(p["uid"] in (None, os.geteuid()), "sleep effective UID")
                    check(p["rss_bytes"] % frame["host"]["page_size"] == 0, "RSS page units")
                    seen = True
            previous = frame
        if proc(str(sleeper.pid) + "/stat") and sleeper.poll() is None:
            check(seen, "visible sleep process missing")
        return frames[-1]["process_count"], seen
    finally:
        stop(sleeper)


def broken_pipe(cmd):
    child = sp.Popen(cmd + ["--count", "0", "--interval-ms", "500"],
                     stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL)
    try:
        deadline = time.monotonic() + 5
        while True:
            ready, _, _ = select.select([child.stdout], [], [], max(0, deadline - time.monotonic()))
            check(ready, "continuous output timeout")
            chunk = os.read(child.stdout.fileno(), 65536)
            check(chunk, "continuous output ended before a snapshot")
            if b"\n" in chunk:
                break
        check(child.poll() is None, "continuous run exited before downstream closed")
        child.stdout.close()
        child.wait(timeout=3)
        check(child.returncode == 0, "closed output should stop cleanly")
    finally:
        stop(child)
        child.stdout.close()
        child.stdin.close()


def system_only(cmd):
    before = reference()
    child = sp.Popen(cmd + ["--system-only", "--managed", "--count", "0", "--interval-ms", "500"],
                     stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL)
    try:
        previous = {}
        for seq in (1, 2):
            check(select.select([child.stdout], [], [], 5)[0], "system-only timeout")
            frame = json.loads(child.stdout.readline())
            check_system(frame, before, reference())
            check_diagnostics(frame, disabled=True)
            check_rates(frame, previous)
            check(frame["seq"] == seq and frame["processes"] == [] and
                  frame["processes_complete"] is False and frame["process_count"] == 0 and
                  frame["thread_count"] == 0 and frame["skipped_processes"] == 0,
                  "system-only membership must be unknown")
            stats = frame["collector"]
            check(stats["supports_paths"] is False and stats["pid"] == child.pid and
                  stats["rss_bytes"] >= 0 and (stats["cpu_pct"] is None) == (seq == 1),
                  "system-only collector metrics")
            if seq == 1:
                child.stdin.write(b"PING\nPATHS 1:1\n")
                child.stdin.flush()
            previous = frame
        child.stdin.write(b"STOP\n")
        child.stdin.flush()
        check(child.wait(timeout=2) == 0, "system-only STOP")
    finally:
        stop(child)
        child.stdin.close()
        child.stdout.close()


def blocked_writer(cmd):
    # Fill the pipe before exec so even a tiny first snapshot must wait.
    reader, writer = os.pipe()
    try:
        capacity = 0
        os.set_blocking(writer, False)
        try:
            while True:
                capacity += os.write(writer, b"x" * 4096)
        except BlockingIOError:
            pass
        child = sp.Popen(cmd + ["--managed", "--system-only", "--count", "0", "--interval-ms", "500"],
                         stdin=sp.PIPE, stdout=writer, stderr=sp.PIPE)
        return child, os.fdopen(reader, "rb"), capacity
    except BaseException:
        os.close(reader)
        raise
    finally:
        os.close(writer)


def close_blocked(child, reader):
    stop(child)
    child.stdin.close()
    child.stderr.close()
    reader.close()


def slow_reader(cmd):
    child, reader, capacity = blocked_writer(cmd)
    try:
        time.sleep(1.25)
        check(reader.read(capacity) == b"x" * capacity, "pipe prefix")
        first = json.loads(reader.readline())
        second = json.loads(reader.readline())
        check(first["seq"] == 1 and second["seq"] == 2, "no duplicate or queued frames")
        check(second["collector"]["skipped_intervals"] >= 1 and
              second["collector"]["dropped_snapshots"] == 0 and second["elapsed_ns"] >= 1e9,
              "missed intervals after backpressure")
        check_rates(second, first)
        child.stdin.write(b"STOP\n")
        child.stdin.flush()
        check(child.wait(timeout=2) == 0, "recovered writer STOP")
    finally:
        close_blocked(child, reader)


def timeouts(cmd):
    start = time.monotonic()
    writers = []
    try:
        for _ in range(2):
            writers.append(blocked_writer(cmd))
        heartbeat, output = (item[0] for item in writers)
        # Both outputs remain completely blocked. Renew only the second lease.
        time.sleep(5)
        output.stdin.write(b"PING\n")
        output.stdin.flush()
        time.sleep(8)
        check(heartbeat.poll() is None and output.poll() is None, "premature timeout")
        for child, error in ((heartbeat, b"heartbeat timeout"), (output, b"output timeout")):
            check(child.wait(timeout=max(0, start + 19 - time.monotonic())) == 1,
                  "blocked collector exit status")
            check(error in child.stderr.read(), "incorrect blocked collector diagnosis")
        print("PASS: blocked heartbeat and output deadlines in {:.2f}s".format(time.monotonic() - start))
    finally:
        for child, reader, _ in writers:
            close_blocked(child, reader)


def managed_session(cmd):
    invalid = (b"NOPE", b"PATHS 0:1", b"PATHS 1:-1", b"PATHS 1:18446744073709551616",
               b"PATHS" + b" 1:1" * 17, b"PATHS 1:1 extra")
    for mode in ("stop", "eof", *invalid):
        child = sp.Popen(cmd + ["--managed", "--count", "0", "--interval-ms", "5000"],
                         stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.PIPE)
        try:
            check(select.select([child.stdout], [], [], 5)[0], "managed startup")
            # Leave stdout undrained to also exercise stop during a partial write.
            if mode == "stop":
                child.stdin.write(b"PI")
                child.stdin.flush()
                time.sleep(0.03)
                child.stdin.write(b"NG\nPING\nSTOP\n")
                child.stdin.flush()
            elif isinstance(mode, bytes):
                child.stdin.write(mode + b"\n")
                child.stdin.flush()
            else:
                child.stdin.close()
            check(child.wait(timeout=2) == int(isinstance(mode, bytes)), "managed control")
        finally:
            stop(child)
            child.stdin.close()
            child.stdout.close()
            child.stderr.close()


def managed_paths(cmd):
    # A full subscription spans several reads of the collector's control pipe.
    # Query the collector itself to avoid depending on access to other users.
    child = sp.Popen(cmd + ["--managed", "--count", "0", "--interval-ms", "500"],
                     stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL)
    try:
        def snapshot():
            check(select.select([child.stdout], [], [], 5)[0], "path sample timeout")
            frame = json.loads(child.stdout.readline())
            check(frame["collector"]["supports_paths"] is True, "managed path support")
            check_diagnostics(frame)
            for row in frame["processes"]:
                if row["pid"] != child.pid:
                    check(row["exe_path"] is None, "unrequested path in managed snapshot")
            return next(p for p in frame["processes"] if p["pid"] == child.pid)

        first = snapshot()
        check(first["exe_path"] is None, "initial managed path set")
        target = "{}:{}".format(child.pid, first["start_ticks"]).encode()
        stale = "{}:{}".format(child.pid, first["start_ticks"] + 1).encode()
        child.stdin.write(b"PING\nPAT")
        child.stdin.flush()
        child.stdin.write(b"HS" + b" 2147483647:18446744073709551615" * 15 + b" " + target + b"\n")
        child.stdin.flush()
        current = snapshot()
        check(current["exe_path"] == os.fsdecode(os.path.realpath(cmd[0])), "requested path")
        child.stdin.write(b"PATHS " + stale + b"\n")
        child.stdin.flush()
        check(snapshot()["exe_path"] is None, "stale instance path request")
        child.stdin.write(b"PATHS " + target + b"\nPATHS\nPING\n")
        child.stdin.flush()
        check(snapshot()["exe_path"] is None, "empty path set")
        child.stdin.write(b"STOP\n")
        child.stdin.flush()
        check(child.wait(timeout=3) == 0, "managed stop after path updates")
    finally:
        stop(child)
        child.stdin.close()
        child.stdout.close()


def main():
    if sys.argv[2:] == ["--timeouts"]:
        timeouts([sys.argv[1], "--format", "protobuf"])
        return
    cmd = [sys.argv[1], "--format", "jsonl"]
    count, seen = snapshots(cmd)
    broken_pipe(cmd)
    system_only(cmd)
    slow_reader(cmd)
    managed_session(cmd)
    managed_paths(cmd)
    invalid = sp.run(cmd + ["--count", "invalid"], timeout=3, stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    check(invalid.returncode > 0, "invalid argument must be rejected")
    print("PASS: 3 snapshots, {} visible processes, sleep {}, system-only, paths, backpressure and CLI".format(
        count, "verified" if seen else "not visible"))


if __name__ == "__main__":
    try:
        main()
    except AssertionError as failure:
        sys.exit("FAIL: " + str(failure))
    except Exception as failure:
        # Never include captured JSON, host identifiers or process names in test logs.
        sys.exit("FAIL: " + type(failure).__name__)
