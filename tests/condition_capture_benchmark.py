"""Verify the JSONL contract emitted by condition_capture_benchmark."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    binary = Path(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="embwave-condition-") as directory:
        output = Path(directory) / "run.jsonl"
        result = subprocess.run([str(binary), "--duration-ms", "100", "--output", str(output)],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                timeout=30)
        require(result.returncode == 0, result.stderr or "benchmark failed")
        rows = [json.loads(line) for line in output.read_text(encoding="utf-8").splitlines()]
    require(len(rows) == 49, "expected 48 cases and one summary")
    cases = rows[:-1]
    summary = rows[-1]
    require({(r["hz"], r["fields"], r["hitRatePct"]) for r in cases} == {
        (hz, fields, rate) for hz in (1000, 5000, 10000)
        for fields in (0, 1, 4, 8) for rate in (0, 1, 10, 100)
    }, "incomplete benchmark matrix")
    total_samples = total_triggers = 0
    for row in cases:
        samples = row["hz"] // 10
        expected = 0 if row["fields"] == 0 or row["hitRatePct"] == 0 else (
            samples if row["hitRatePct"] == 100 else
            samples // (100 if row["hitRatePct"] == 1 else 10))
        require(row["samples"] == samples and row["expectedHits"] == expected,
                "sample or expected-hit count")
        require(row["triggers"] == expected and row["segments"] == expected,
                "trigger and segment count")
        require(row["missingConditions"] == (samples if row["fields"] == 0 else 0),
                "missing condition count")
        push = row["pushNs"]
        require(0 < push["p50"] <= push["p99"] <= push["max"] <= push["total"],
                "invalid push timing summary")
        require(row["historyPeak"] <= 4096 and row["historyBytesPeak"] <= 4 * 1024 * 1024,
                "cache bound exceeded")
        total_samples += samples
        total_triggers += expected
    require(summary == {"type": "summary", "schema": 1, "cases": 48,
                        "totalSamples": total_samples, "totalTriggers": total_triggers,
                        "durationMs": 100, "status": "ok"}, "invalid summary")
    print("verified 48 condition capture benchmark cases")


if __name__ == "__main__":
    main()
