"""Linux integration: python3 watch_launch.py EMBWAVE_COLLECTOR WATCH_SIGNALS."""
from contextlib import contextmanager
import os
from pathlib import Path
import re
import select
import signal
import subprocess as sp
import sys

from watch_live import check, command, event, measure, rejected, running


@contextmanager
def watch(args):
    # Deliberately launch the observer outside the target's process tree,
    # as an independent SSH command would be.
    with sp.Popen(args, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0) as reader:
        try:
            yield reader
        finally:
            if reader.poll() is None:
                reader.kill()
            reader.wait(timeout=2)


def ready(launcher, example, args):
    check(select.select([launcher.stderr], [], [], 5)[0], "launcher startup timeout")
    match = re.fullmatch(rb"EmbWave Watch PID ([1-9][0-9]*)\n", launcher.stderr.readline(128))
    check(match, "missing launcher confirmation")
    pid = int(match[1])
    proc = Path("/proc") / str(pid)
    status = dict(line.split(":", 1) for line in (proc / "status").read_text().splitlines())
    check(int(status["PPid"]) == launcher.pid and (proc / "exe").samefile(example),
          "launcher did not start the expected child")
    check((proc / "cmdline").read_bytes().split(b"\0")[1:-1] == list(map(os.fsencode, args)),
          "target arguments were changed")
    for fd, stream in enumerate((launcher.stdin, launcher.stdout, launcher.stderr)):
        check(os.path.samestat((proc / "fd" / str(fd)).stat(), os.fstat(stream.fileno())),
              "target stdio was redirected")
    running(pid)
    return pid


def resume(reader, previous):
    entries = event(reader, "catalog")["variables"]
    index = next(i for i, row in enumerate(entries) if row["name"] == "frame_count")
    reader.stdin.write("SET 1 20 {}\n".format(index).encode())
    for _ in range(5):
        count = int(event(reader, "sample", 1)["values"][0])
        if count > previous:
            return count
    raise AssertionError("target counter did not advance between observations")


def exercise(launcher, collector, pid):
    live = command(collector, pid)
    with watch(live) as reader:
        measure(reader, pid)
        before = int(event(reader, "sample", 4)["values"][0])
        reader.stdin.write(b"STOP\n")
        check(reader.wait(timeout=2) == 0, "observer STOP failed")
    running(pid)
    print("PASS: independent observer, live waveforms, STOP preserved the target")

    for mismatch in ("ticks", "boot"):
        with watch(command(collector, pid, mismatch)) as reader:
            rejected(reader, "identity", "permission")
        running(pid)
    with watch(live) as reader:
        before = resume(reader, before)
        reader.stdin.write(b"SET 2 10 999999\n")
        rejected(reader, "command", pending=True)
    running(pid)
    print("PASS: mismatched identity and invalid subscription isolated to the observer")

    with watch(live) as reader:
        resume(reader, before)
        check(command(collector, pid) == live, "target instance changed")
        os.kill(pid, signal.SIGTERM)
        launcher.wait(timeout=4)
        reader.wait(timeout=4)
    check(not Path("/proc/{}".format(pid)).exists(), "launcher did not reap its child")
    print("PASS: reconnected to the original process, target exit ended launcher and observer")


def main(collector, example):
    yama = Path("/proc/sys/kernel/yama/ptrace_scope")
    scope = int(yama.read_text()) if yama.exists() else 0
    status = Path("/proc/self/status").read_text().splitlines()
    privileged = any(int(r.split()[1], 16) & (1 << 19) for r in status if r.startswith("CapEff:"))
    if scope == 3 or (scope == 2 and not privileged):
        print("SKIP: Yama policy disallows even parent observation")
        return 77
    if scope == 1 and not privileged:
        with sp.Popen([example]) as plain:
            try:
                with watch(command(collector, plain.pid)) as reader:
                    rejected(reader, "permission")
                running(plain.pid)
            finally:
                plain.terminate()
        print("PASS: Yama scope 1 denied observation without an opted-in parent")

    args = ["one argument", "--test"]
    with sp.Popen([collector, "--watch-run", example, *args], stdin=sp.PIPE, stdout=sp.PIPE,
                  stderr=sp.PIPE, bufsize=0, start_new_session=True) as launcher:
        try:
            pid = ready(launcher, example, args)
            exercise(launcher, collector, pid)
        finally:
            # Only this test's isolated process group, including startup failures.
            if launcher.poll() is None:
                try:
                    os.killpg(launcher.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                launcher.wait(timeout=2)
    if yama.exists():
        check(int(yama.read_text()) == scope, "Yama policy changed during test")
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
