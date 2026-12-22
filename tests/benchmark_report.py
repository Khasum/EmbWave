"""Validate monitor_stress JSONL and print a Markdown report (Python 3.8+)."""
import argparse
import json
from pathlib import Path
import statistics as stats


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def matrix(rows):
    require(len(rows) == 24, "matrix must contain 2 rates x 6 groups x 2 runs")
    for row in rows:
        require(row["expected_frames"] == 8000 and row["warmup_s"] == 2, "unexpected duration")
        require(row["received_frames"] + row["missing_frames"] == 8000 and
                row["skipped_frames"] + row["transport_missing_frames"] == row["missing_frames"],
                "inconsistent frame accounting")
        require([s["offset_s"] for s in row["per_second"]] == list(range(8)), "time bins")
        for field in ("received_frames", "skipped_frames", "late_frames", "transport_missing_frames"):
            require(sum(s[field] for s in row["per_second"]) == row[field], field)
    print("| 目标 MB/s | 组 | 实收 MB/s | 跳帧 | 已发未收 | 迟到帧 | 较高 P99 μs | 最大 μs | 探针 CPU % | 峰值 KiB |")
    print("| ---: | :---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for rate in (375, 200):
        for group in "ABCDEF":
            pair = [r for r in rows if r["target_MBps"] == rate and r["group"] == group]
            require(len(pair) == 2 and {r["round"] for r in pair} == {1, 2}, f"{rate} {group}")

            def value(key, operation=sum):
                return operation(r[key] for r in pair)

            print(f"| {rate} | {group} | {value('received_MBps', stats.mean):.3f} | "
                  f"{value('skipped_frames')} | {value('transport_missing_frames')} | "
                  f"{value('late_frames')} | {value('latency_p99_us', max):.0f} | "
                  f"{value('latency_max_us', max):.0f} | {value('cpu_pct', stats.mean):.2f} | "
                  f"{value('rss_peak_kib', max)} |")


def stability(rows):
    last = rows[-1]
    dual = last["phase"] == "soak"
    require(last["phase"] in ("soak", "budget"), "unexpected phase")
    prev = -1
    for row in rows:
        require(row["phase"] == last["phase"] and row["elapsed_ms"] > prev, "mixed runs")
        prev = row["elapsed_ms"]
    duration = last["elapsed_ms"] / 1000
    print(f"## {'双设备长稳' if dual else '单设备资源'}观测记录\n")
    print(f"已记录 {duration:.1f} 秒。切断 {last['cuts']} 次，恢复 {last['restores']} 次，"
          f"最长恢复用时 {last['max_recovery_ms']} ms。")
    print(f"从连接到首帧 {last['start_ms']} ms，A 首帧及部署共 {last['deploy_bytes']} 字节，"
          f"此后双向 SSH 平均 {last['ssh_KBps']:.2f} KB/s，包含重连。\n")
    print("| 设备 | 帧数 | 会话 | 平均进程数 | CPU % | 峰值 RSS MiB | 采样均值 ms | 部分名单 | 跳周期 | 丢弃 | 界面合并 | 最后采集器数 |")
    print("| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for key in ("ab" if dual else "a"):
        d = last[key]
        cpu = d.get("collector_cpu_pct", float("nan"))
        print(f"| {key.upper()} | {d['samples']} | {d['sessions']} | {d['avg_processes']:.1f} | "
              f"{cpu:.2f} | {d['peak_rss_MiB']:.2f} | {d['sample_ms']:.2f} | {d['partial']} | "
              f"{d['skipped']} | {d['dropped']} | {d['coalesced']} | {d['last_collectors']} |")
    print(f"\nWindows 工作集峰值 {last['peak_working_MiB']:.2f} MiB，"
          f"事件循环最大观测间隔 {last['event_loop_max_ms']} ms。")
    # Compare non-overlapping windows after the 10-minute tracked history fills.
    steady = [row for row in rows if row["elapsed_ms"] >= 600000]
    if len(steady) >= 120:
        for field, name in (("working_MiB", "工作集"), ("private_MiB", "私有字节")):
            start = stats.median(r[field] for r in steady[:60])
            end = stats.median(r[field] for r in steady[-60:])
            print(f"\n{name}在预热后最初和最后各 60 次记录的中位数为 "
                  f"{start:.2f} 和 {end:.2f} MiB，变化 {end - start:+.2f} MiB。")
    if dual and duration < 86400:
        print("\n未达到 24 小时。")
    print("\n此表只汇总已写入的记录。请同时核对测试退出码、最终清理和资源趋势。")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("jsonl", type=Path)
    args = parser.parse_args()
    with args.jsonl.open(encoding="utf-8-sig") as stream:
        data = [json.loads(line) for line in stream if line.strip()]
    require(data, "empty log")
    if "group" in data[0]:
        matrix(data)
    else:
        require(data[-1]["a"]["samples"], "no snapshots yet")
        stability(data)
