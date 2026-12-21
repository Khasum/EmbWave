"""Opt-in local validation for an idle test machine, not part of CTest.

Uses at most two low-priority compression workers for about four seconds,
8 MiB of test memory, and a 2 MiB temporary allocation on the current disk.
Run inside a writable scratch directory on a local filesystem.
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import zlib


def task(frame):
    return next(p for p in frame["processes"] if p["pid"] == os.getpid())


def storage(exe):
    here = Path.cwd()
    frame = json.loads(subprocess.check_output([exe], timeout=8))
    mounts = [m for m in frame["filesystems"] if not m["error"] and
              (here == Path(m["mountpoint"]) or Path(m["mountpoint"]) in here.parents)]
    if not mounts:
        return None
    mount = max(mounts, key=lambda m: len(m["mountpoint"]))
    vfs = os.statvfs(mount["mountpoint"])
    if mount["total_bytes"] != vfs.f_blocks * vfs.f_frsize:
        raise RuntimeError("statvfs total capacity mismatch")
    return mount["used_bytes"], (vfs.f_blocks - vfs.f_bfree) * vfs.f_frsize


def monitor(exe):
    command = [exe, "--interval-ms", "500", "--count", "9"]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as child:
        try:
            baseline = task(json.loads(child.stdout.readline()))
            block = bytearray(8 * 1024 * 1024)
            for i in range(0, len(block), os.sysconf("SC_PAGE_SIZE")):
                block[i] = 1

            def work():
                # CPython releases the GIL while compressing a large input.
                until = time.monotonic() + 2.3
                while time.monotonic() < until:
                    zlib.compress(block, 1)

            stages = []
            for n in (1, 2):
                workers = [threading.Thread(target=work) for _ in range(n)]
                for worker in workers:
                    worker.start()
                # Exclude the transition interval between worker groups.
                observations = [task(json.loads(child.stdout.readline())) for _ in range(4)][1:]
                stages.append({
                    "threads": max(p["threads"] for p in observations),
                    "cpu_pct_peak": round(max(p["cpu_pct"] for p in observations), 2),
                    "rss_growth_bytes": max(p["rss_bytes"] for p in observations) - baseline["rss_bytes"],
                })
                for worker in workers:
                    worker.join()
            if child.wait(timeout=3):
                raise RuntimeError("collector failed")
        finally:
            if child.poll() is None:
                child.terminate()
        if any(stat["threads"] < i + 2 or stat["rss_growth_bytes"] < 6 * 1024**2
               or stat["cpu_pct_peak"] <= 0 for i, stat in enumerate(stages)):
            raise RuntimeError("worker threads, resident memory or CPU time not observed")
        return stages


def main(exe):
    os.nice(10)
    summary = {"worker_stages": monitor(exe)}
    before = storage(exe)
    if before:
        with tempfile.TemporaryFile(dir=".") as scratch:
            os.posix_fallocate(scratch.fileno(), 0, 2 * 1024**2)
            during = storage(exe)
            if not during:
                raise RuntimeError("mount disappeared")
            summary.update(disk_delta_bytes=during[0] - before[0],
                           statvfs_delta_bytes=during[1] - before[1])
    print(json.dumps(summary))


if __name__ == "__main__":
    main(sys.argv[1])
