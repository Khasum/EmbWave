"""Generate a paired summary CSV and a self-contained offline view (Python 3.8+)."""
import argparse
import csv
import json
from pathlib import Path
from statistics import mean, median

BASE = (0, 0, 1)
MODES = [BASE] + [(n, k, step) for n in (1, 4)
                  for k, step in [(0, 1000000), (0, 1), (1, 1), (4, 1), (8, 1), (8, 10)]]


def mode(row):
    return row["points"], row["fields"], row["every"]


def valid(row):
    return row["status"] in ("ok", "loss")


def validate(row, milliseconds):
    if not valid(row):
        if row["status"] != "failed" or not row.get("reason"):
            raise ValueError("missing trial status")
        return
    n = row["completed"]
    k = row["points"]
    expected = k * (n // row["every"])
    if not (0 < n <= row["scheduled"] == row["hz"] * milliseconds // 1000 and
            n + row["skipped"] == row["scheduled"] and 0 <= row["missed"] <= n and
            row["hits"] == k * n and row["filtered"] == row["hits"] - expected and
            0 <= row["lost"] <= expected and row["received"] + row["lost"] == expected and
            (row["status"] == "ok") == (row["lost"] == row["throttled"] == 0)):
        raise ValueError("inconsistent hit or business counters")
    for key in ("service_ns", "wake_ns", "response_ns"):
        d = row[key]
        if not 0 <= d["p50"] <= d["p95"] <= d["p99"] <= d["p999"] <= d["max"]:
            raise ValueError("invalid percentile order")


def summarize(path, host):
    records = [json.loads(line) for line in path.read_text(encoding="utf-8-sig").splitlines()]
    first, *trials, end = records
    if (first["type"] != "start" or end["type"] != "end" or first["arch"] != end["arch"]
            or any(t["type"] != "trial" for t in trials)):
        raise ValueError("incomplete run")
    if first["arch"] != {"Orin": "aarch64", "WSL2": "x86_64"}[host]:
        raise ValueError("check the architecture and file name")
    if end["non_clean"] != sum(t["status"] != "ok" for t in trials):
        raise ValueError("inconsistent failure count")
    for t in trials:
        validate(t, first["ms"])
    rates = sorted(first["hz"])
    if not rates or len(set(rates)) != len(rates) or not set(rates) <= {1000, 5000, 10000}:
        raise ValueError("invalid frequency list")
    if len(trials) != len(rates) * first["rounds"] * (len(MODES) + 1):
        raise ValueError("expected a complete matrix, not a smoke test")
    for hz in rates:
        data = [t for t in trials if t["hz"] == hz]
        base = {}
        for r in range(1, first["rounds"] + 1):
            block = [t for t in data if t["round"] == r]
            if ([t["order"] for t in block] != list(range(len(MODES) + 1)) or
                    sorted(map(mode, block)) != sorted(MODES + [BASE]) or
                    mode(block[0]) != BASE or mode(block[-1]) != BASE):
                raise ValueError("unbalanced baseline or invalid order")
            if all(valid(t) for t in (block[0], block[-1])):
                base[r] = mean(t["service_ns"]["p50"] for t in (block[0], block[-1]))
        for points, fields, every in MODES:
            rows = [t for t in data if mode(t) == (points, fields, every)]
            usable = [t for t in rows if valid(t)]

            def med(fn):
                return round(median(fn(t) for t in usable), 5) if usable else None

            def total(name):
                return sum(t[name] for t in usable) if usable else None

            # Pair first, then take the median. Do not subtract unpaired
            # percentiles across the whole machine or pool unequal frame counts.
            changes = [(t["service_ns"]["p50"] - base[t["round"]]) / 1000
                       for t in usable if t["round"] in base]
            delta = round(median(changes), 5) if changes else None
            paired = round(delta / points, 5) if points and delta is not None else None
            yield dict(host=host, hz=hz, points=points, fields=fields, every=every,
                       rounds=first["rounds"], ms=first["ms"], warm_ms=first["warm_ms"],
                       trials=len(rows), failed=len(rows) - len(usable), paired=len(changes),
                       hz_actual=med(lambda t: t["completed"] * 1e9 / t["elapsed_ns"]),
                       p50=med(lambda t: t["service_ns"]["p50"] / 1000),
                       p95=med(lambda t: t["service_ns"]["p95"] / 1000),
                       p99=med(lambda t: t["service_ns"]["p99"] / 1000),
                       p999=med(lambda t: t["service_ns"]["p999"] / 1000),
                       max=max((t["service_ns"]["max"] / 1000 for t in usable), default=None),
                       delta=delta, per_hit=paired, min_delta=min(changes, default=None),
                       max_delta=max(changes, default=None),
                       response99=med(lambda t: t["response_ns"]["p99"] / 1000),
                       wake99=med(lambda t: t["wake_ns"]["p99"] / 1000),
                       scheduled=total("scheduled"), skipped=total("skipped"), missed=total("missed"),
                       hits=med(lambda t: t["hits"] * 1e9 / t["elapsed_ns"]),
                       received=med(lambda t: t["received"] * 1e9 / t["elapsed_ns"]),
                       lost=total("lost"), throttled=total("throttled"),
                       cpu=med(lambda t: 100 * t["collector_cpu_ns"] / t["wall_ns"]),
                       target_cpu=med(lambda t: 100 * t["cpu_ns"] / t["elapsed_ns"]),
                       rss=max((round(t["collector_peak_kib"] / 1024, 4) for t in usable), default=None),
                       mb_s=med(lambda t: t["wire_bytes"] * 1000 / t["elapsed_ns"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="directory containing orin.jsonl and/or wsl.jsonl")
    parser.add_argument("--html", type=Path, help="optional output HTML filename")
    args = parser.parse_args()
    rows = []
    for name, host in [("orin", "Orin"), ("wsl", "WSL2")]:
        src = args.directory / (name + ".jsonl")
        if src.is_file():
            rows.extend(summarize(src, host))
    if not rows:
        parser.error("no benchmark files")
    with (args.directory / "summary.csv").open("w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)
    if args.html:
        token = "/*IMPACT_DATA*/[]"
        template = Path(__file__).with_suffix(".html").read_text(encoding="utf-8")
        if template.count(token) != 1:
            raise ValueError("expected a single data marker")
        data = json.dumps(rows, allow_nan=False, separators=(",", ":")).replace("<", "\\u003c")
        args.html.write_bytes(template.replace(token, data).encode("utf-8"))
    print("Verified and summarized {} conditions".format(len(rows)))


if __name__ == "__main__":
    main()
