#!/usr/bin/env python3
"""Evaluate the M16 24-hour soak acceptance gate from summary.json."""
import argparse
import json
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("summary", type=Path)
    args = parser.parse_args()
    summary = json.loads(args.summary.read_text(encoding="utf-8"))
    checks = {
        "status_completed": summary.get("status") == "completed",
        "elapsed_at_least_24h": summary.get("elapsed_seconds", 0) >= 86400,
        "expected_frames": summary.get("frames") == 86401,
        "no_skipped_intervals": summary.get("skipped_intervals") == 0,
        "no_dropped_snapshots": summary.get("dropped_snapshots") == 0,
    }
    report = {"status": "passed" if all(checks.values()) else "blocked",
              "checks": checks, "summary": summary}
    print(json.dumps(report, ensure_ascii=False, sort_keys=True))
    return 0 if report["status"] == "passed" else 2


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"M16 soak gate failed: {error}", file=sys.stderr)
        raise SystemExit(2)
