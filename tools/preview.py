"""Preview piped JSONL, or run a finite diagnostic via the local OpenSSH client."""
import argparse
import json
from pathlib import Path
import subprocess
import sys


def reading(value, scale=1, suffix=""):
    return "-" if value is None else "{:.2f}{}".format(value / scale, suffix)


def text(value):
    # Keep foreign Linux names and control bytes out of terminal escape sequences.
    return "".join(c if c.isprintable() else "?" for c in value)


def show(s, opts):
    if s["schema_version"] != 1:
        raise ValueError("unsupported snapshot version")
    cpu = next((c["busy_pct"] for c in s["cpus"] if c["name"] == "cpu"), None)
    memory = s["memory"]
    count = "{}{}".format(s["process_count"], "" if s["processes_complete"] else " (partial)")
    parts = ["#{} {}".format(s["seq"], text(s["host"]["arch"])), "CPU " + reading(cpu, 1, "%"),
             "RAM {}/{} GiB".format(reading(memory["used_bytes"], 2**30),
                                    reading(memory["total_bytes"], 2**30)),
             "tasks " + count]
    nic = next((n for n in s["interfaces"] if n["name"] == opts.interface), None)
    if nic is None:
        parts.append("interfaces " + ", ".join(text(n["name"]) for n in s["interfaces"]))
    else:
        scale = 125000 if opts.mbit else 1000000
        parts.append("{} RX {} TX {} {}".format(text(nic["name"]),
                     reading(nic["rx"]["bytes_per_sec"], scale),
                     reading(nic["tx"]["bytes_per_sec"], scale), "Mbit/s" if opts.mbit else "MB/s"))
    if opts.process:
        matches = [p for p in s["processes"]
                   if opts.process == str(p["pid"]) or opts.process.casefold() in p["name"].casefold()]
        for p in matches[:5]:
            parts.append("{}[{}] CPU {} RSS {} MiB".format(text(p["name"]), p["pid"],
                         reading(p["cpu_pct"], 1, "%"), reading(p["rss_bytes"], 2**20)))
        if len(matches) > 5:
            parts.append("+{} matches".format(len(matches) - 5))
        if not matches:
            parts.append("no matching process in sample")
    print(" | ".join(parts), flush=True)


def consume(stream, opts):
    count = 0
    for line in stream:
        count += 1
        try:
            show(json.loads(line), opts)
        except (KeyError, ValueError, TypeError) as e:
            sys.exit("Invalid snapshot at line {} ({})".format(count, type(e).__name__))
    if not count:
        sys.exit("No snapshots received")
    return count


def run_remote(opts):
    # Use one OpenSSH session. Credentials and host verification stay with ssh.
    # Only validated integers enter the shell command. No device-specific paths.
    binary = opts.binary.read_bytes()
    if not binary.startswith(b"\x7fELF"):
        sys.exit("Expected a Linux ELF executable")
    command = """
set -eu
umask 077
d=$(mktemp -d /tmp/embwave-check.XXXXXXXX)
file="$d/embwave-collector"
trap 'rm -f -- "$file"; rmdir -- "$d"' EXIT
trap 'exit 1' HUP INT TERM
cat > "$file"
test "$(wc -c < "$file")" -eq %d
chmod 700 "$file"
"$file" --count %d --interval-ms %d --format jsonl
""" % (len(binary), opts.count, opts.interval_ms)
    args = ["ssh", "-T", "-o", "ConnectTimeout=8"]
    if opts.known_hosts:
        args += ["-o", "StrictHostKeyChecking=yes", "-o",
                 'UserKnownHostsFile="' + opts.known_hosts.as_posix() + '"']
    else:
        args += ["-o", "StrictHostKeyChecking=ask"]
    args += ["--", opts.target, command]
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE) as child:
        try:
            with child.stdin:
                child.stdin.write(binary)
            count = consume(child.stdout, opts)
            if child.wait(timeout=8) or count != opts.count:
                sys.exit("Incomplete remote run")
        finally:
            if child.poll() is None:
                child.terminate()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--interface", default="eth0", help="device interface name (default eth0)")
    parser.add_argument("--mbit", action="store_true", help="display Mbit/s instead of MB/s")
    parser.add_argument("--process", help="PID or substring of the kernel task name")
    parser.add_argument("--target", help="OpenSSH destination, e.g. user@hostname")
    parser.add_argument("--binary", type=Path, help="local path to the matching Linux collector")
    parser.add_argument("--known-hosts", type=Path, help="require an existing key in this file")
    parser.add_argument("--count", type=int, default=10, help="remote samples (1..3600)")
    parser.add_argument("--interval-ms", type=int, default=1000, help="remote interval (500..5000)")
    opts = parser.parse_args()
    if bool(opts.target) != bool(opts.binary) or (opts.target and opts.target.startswith("-")):
        parser.error("specify both --target and --binary for a remote preview")
    if not 1 <= opts.count <= 3600 or not 500 <= opts.interval_ms <= 5000:
        parser.error("invalid remote count or interval")
    sys.stdout.reconfigure(errors="backslashreplace")
    if opts.target:
        run_remote(opts)
    else:
        consume(sys.stdin.buffer, opts)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, subprocess.TimeoutExpired) as error:
        sys.exit("Preview failed: " + str(error))
