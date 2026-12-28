"""M11.0 source-line smoke test. Run python3 tests/hw_breakpoint_line.py.

Compile the original example as a PIE, count execution of one instruction in
our own child for one second each from the parent and a same-UID sibling.
Emit one JSON result. No external PID, target
path, kernel policy change or code patch is involved. Requires GNU binutils.
"""
import ctypes
import fcntl
import json
import multiprocessing
import os
from pathlib import Path
import platform
import re
import signal
import struct
import subprocess
import sys
import tempfile
import time


SOURCE = Path(__file__).resolve().parents[1] / "examples" / "watch_signals.cpp"
STATEMENT = "++frame_count;"
# Native Linux syscall number and execution breakpoint length, in bytes.
ARCH = {"x86_64": (298, 8), "aarch64": (241, 4)}


def tool(*args):
    return subprocess.run(args, check=True, cwd=SOURCE.parent, timeout=30,
                          env=dict(os.environ, LC_ALL="C", DEBUGINFOD_URLS=""),
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          encoding="utf-8", errors="replace").stdout


def location(exe, result):
    lines = [i for i, s in enumerate(SOURCE.read_text(encoding="utf-8").splitlines(), 1)
             if s.strip() == STATEMENT]
    if len(lines) != 1:
        raise ValueError("expected one frame_count increment")
    line = result["line"] = lines[0]
    rows = tool("readelf", "-W", "--debug-dump=decodedline", exe)
    pattern = r"^\s*" + re.escape(SOURCE.name) + r"\s+%d\s+(0x[0-9a-fA-F]+)\b" % line
    candidates = sorted({int(v, 16) for v in re.findall(pattern, rows, re.MULTILINE)})
    result["line_pcs"] = [hex(pc) for pc in candidates]
    asm = tool("objdump", "--no-show-raw-insn", "--disassemble=main", exe)
    ops = {int(a, 16): op for a, op in
           re.findall(r"^\s*([0-9a-fA-F]+):\s+(\S+)", asm, re.MULTILINE)}
    # One PC only. Take the lowest line-table PC in main which decodes and
    # maps back to this line. A hit is BEFORE its instruction, not after ++.
    expected = "%s:%d" % (SOURCE.name, line)
    for pc in candidates:
        if pc in ops and tool("addr2line", "-s", "-e", exe, hex(pc)).split()[:1] == [expected]:
            break
    else:
        raise ValueError("no instruction in main agrees with the line table")
    result.update(link_pc=hex(pc), mnemonic=ops[pc])
    for row in tool("readelf", "-W", "-l", exe).splitlines():
        fields = row.split()
        if fields[:1] == ["LOAD"] and "E" in "".join(fields[6:-1]):
            offset, base, size = (int(fields[i], 16) for i in (1, 2, 4))
            if base <= pc < base + size:
                return offset + pc - base
    raise ValueError("line PC outside executable PT_LOAD")


def relocate(pid, exe, offset):
    path = Path("/proc") / str(pid)
    st = exe.stat()
    if not os.path.samestat((path / "exe").stat(), st):
        raise ValueError("child image mismatch")
    for row in (path / "maps").read_bytes().splitlines():
        bounds, perms, off, device, inode = row.split(None, 5)[:5]
        if b"x" not in perms or int(inode) != st.st_ino:
            continue
        if os.makedev(*(int(x, 16) for x in device.split(b":"))) != st.st_dev:
            continue
        begin, end = (int(x, 16) for x in bounds.split(b"-"))
        address = begin + offset - int(off, 16)
        if begin <= address < end:
            return address
    raise ValueError("no executable mapping of the selected file offset")


def measure(pid, address, result):
    syscall_nr, length = ARCH[result["arch"]]
    # perf_event_attr v1, counting only. PERF_TYPE_BREAKPOINT=5,
    # disabled | pinned | exclude_kernel | exclude_hv. HW_BREAKPOINT_X=4.
    layout = struct.Struct("<IIQQQQQIIQQ")
    attr = layout.pack(5, layout.size, 0, 0, 0, 3, 0x65, 0, 4, address, length)
    libc = ctypes.CDLL(None, use_errno=True)
    libc.syscall.restype = ctypes.c_long
    result["stage"] = "perf_event_open"
    fd = libc.syscall(syscall_nr, ctypes.c_char_p(attr), pid, -1, -1, 8)
    if fd < 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err))
    try:
        result["stage"] = "count"
        start = time.monotonic_ns()
        fcntl.ioctl(fd, 0x2400, 0)  # PERF_EVENT_IOC_ENABLE on a fresh event
        time.sleep(1)
        fcntl.ioctl(fd, 0x2401, 0)  # PERF_EVENT_IOC_DISABLE
        # Per-thread perf times exclude time asleep and cannot measure wall rate.
        result["wall_ns"] = time.monotonic_ns() - start
        data = os.read(fd, 24)
        if len(data) != 24:
            raise ValueError("no complete pinned event count")
        hits, enabled, running = struct.unpack("<QQQ", data)
        result.update(hits=hits, enabled_ns=enabled, running_ns=running)
        if not hits or not running or running != enabled:
            raise ValueError("breakpoint inactive or counter multiplexed")
    finally:
        os.close(fd)


def sibling_count(pid, exe, offset, sender):
    # A deployed collector generally isn't the program's parent. Check both
    # address discovery and counting independently, with no perf fd inherited.
    data = dict(arch=platform.machine(), stage="relocate", ok=False)
    try:
        address = relocate(pid, exe, offset)
        measure(pid, address, data)
        data.update(ok=True, stage="complete")
    except OSError as error:
        data.update(errno=error.errno, error=error.strerror)
    except ValueError as error:
        data.update(error=str(error))
    with sender:
        sender.send(data)


def run(result):
    if platform.system() != "Linux" or result["arch"] not in ARCH or sys.byteorder != "little":
        raise ValueError("requires little-endian Linux x86_64 or aarch64")
    if len(sys.argv) != 1:
        raise ValueError("this test takes no arguments")
    with tempfile.TemporaryDirectory(prefix="embwave-line-") as d:
        exe = Path(d).resolve() / "watch-signals"
        result["stage"] = "compile"
        tool("g++", "-std=c++17", "-O2", "-g", "-fPIE", "-pie", SOURCE.name, "-o", exe)
        result["stage"] = "map_line"
        offset = location(exe, result)
        result.update(file_offset=hex(offset), stage="relocate")
        child = subprocess.Popen([exe], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.DEVNULL)
        try:
            time.sleep(0.05)
            address = relocate(child.pid, exe, offset)
            result["relocated"] = address != int(result["link_pc"], 16)
            measure(child.pid, address, result)
            result["stage"] = "sibling"
            ctx = multiprocessing.get_context("fork")
            receiver, sender = ctx.Pipe(duplex=False)
            with receiver, sender:
                observer = ctx.Process(target=sibling_count, args=(child.pid, exe, offset, sender))
                observer.start()
                try:
                    observer.join(5)
                    if observer.exitcode != 0 or not receiver.poll():
                        raise ValueError("sibling observer failed")
                    result["sibling"] = receiver.recv()
                finally:
                    if observer.is_alive():
                        observer.kill()
                        observer.join()
            if child.poll() is not None:
                raise ValueError("child exited early")
            if not result["sibling"]["ok"]:
                raise ValueError("same-UID sibling check failed")
        finally:
            child.terminate()
            try:
                child.wait(timeout=2)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait(timeout=2)


if __name__ == "__main__":
    def interrupt(signum, frame):
        raise ValueError("interrupted")

    signal.signal(signal.SIGTERM, interrupt)
    signal.signal(signal.SIGINT, interrupt)
    row = dict(arch=platform.machine(), kernel=platform.release(), test="source_line",
               source=SOURCE.name, statement=STATEMENT, stage="check", ok=False)
    try:
        run(row)
        row.update(ok=True, stage="complete")
    except OSError as error:
        row.update(errno=error.errno, error=error.strerror)
    except subprocess.SubprocessError as error:
        row.update(error=type(error).__name__, tool=error.cmd[0])
    except ValueError as error:
        row.update(error=str(error))
    print(json.dumps(row))
    sys.exit(0 if row["ok"] else 1)
