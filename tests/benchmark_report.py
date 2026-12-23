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


def timing_report(last, keys):
    def display(value):
        return "—" if value is None else f"{value:.2f}"

    print("\n### 最近的采样窗口\n")
    print("| 设备 | 间隔数 | 采样周期均值 ms | 采样偏差 P95 ms | 到达间隔均值 ms | 到达偏差 P95 ms | 设备对 PC ppm | 设备对 RAW ppm | RAW 对 PC ppm |")
    print("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for key in keys:
        t = last[key]["latest_timing"]
        print(f"| {key.upper()} | {t['window']} | " + " | ".join(display(t[k]) for k in
              ("device_ms", "device_p95_ms", "arrival_ms", "arrival_p95_ms",
               "clock_ppm", "mono_vs_raw_ppm", "raw_vs_pc_ppm")) + " |")
    print("\nP95 为相对设定周期的绝对偏差。钟速估计使用最近最多 121 帧，缺测时留空。")
    print("\n### 观测到的进程缺测原因\n")
    print("| 设备 | 消失 | 权限 | 读取 | 格式 | 上限 | 重复 PID | 扫描失败帧 | 自身缺失帧 | UID | 路径 | 原因未知帧 | 未观测帧 |")
    print("| --- |" + " ---: |" * 12)
    for key in keys:
        d = last[key]
        c = d["observed_reasons"]
        labels = ("vanished", "denied", "read_error", "malformed", "capped", "duplicate",
                  "scan_failed", "self_missing", "uid_missing", "path_missing")
        print(f"| {key.upper()} | " + " | ".join(str(c[k]) for k in labels) +
              f" | {d['unknown_partial']} | {d['missed_observations']} |")
    print("\n前六项按跳过的进程行计。UID 和路径只反映元数据。未观测帧按本会话内的序号空档统计。")


def frame_report(path, last, keys):
    # Sum only adjacent intervals. Across a reconnect neither the device
    # epoch nor the first delivery latency has to match the previous run.
    # Avoid holding a full day's decoded JSON objects in memory. Retain
    # only the intervals needed for exact percentiles on one target.
    def board_frames(board):
        with path.open(encoding="utf-8-sig") as stream:
            for line in stream:
                if line.strip():
                    f = json.loads(line)
                    require(f["board"] in allowed, "unexpected board")
                    if f["board"] == board:
                        yield f

    allowed = {k.upper() for k in keys}
    print("\n### 全程相邻帧复核\n")
    print("| 设备 | 间隔数 | 设定 ms | 采样周期均值 ms | 采样偏差 P95 ms | 到达间隔均值 ms | 到达偏差 P95 ms | 设备对 PC ppm | 设备对 RAW ppm | RAW 对 PC ppm |")
    print("| --- |" + " ---: |" * 9)
    for key in keys:
        target = None
        seen = missed = 0
        totals = dict.fromkeys(last[key]["observed_reasons"], 0)
        elapsed = {"device_ns": [], "pc_ns": [], "raw_ns": []}
        prev = None
        for item in board_frames(key.upper()):
            seen += 1
            if target is None:
                target = item["interval_ms"]
            require(item["interval_ms"] == target, "mixed sampling periods")
            if "reasons" in item:
                for name in totals:
                    totals[name] += item["reasons"][name]
                skipped = sum(item["reasons"][k] for k in
                              ("vanished", "denied", "read_error", "malformed", "capped", "duplicate"))
                require(skipped == item["skipped_processes"], "inconsistent skipped process count")
            same = prev and item["session"] == prev["session"]
            previous_seq = prev["seq"] if same else 0
            require(item["seq"] > previous_seq, "sequence did not advance")
            missed += item["seq"] - previous_seq - 1
            if same and item["seq"] == previous_seq + 1:
                for name, values in elapsed.items():
                    if name in item and name in prev:
                        values.append((int(item[name]) - int(prev[name])) / 1e6)
            prev = item
        require(seen == last[key]["samples"], "trace count mismatch")
        require(missed == last[key]["missed_observations"], "sequence gap count mismatch")
        require(totals == last[key]["observed_reasons"], "process diagnostics mismatch")
        device, pc, raw = elapsed.values()
        require(device and min(device) > 0 and min(pc) >= 0 and sum(pc) > 0, "invalid frame times")

        def p95(values):
            return sorted(abs(x - target) for x in values)[(95 * len(values) - 1) // 100]

        def rate(a, b):
            return f"{(sum(a) / sum(b) - 1) * 1e6:.1f}"

        use_raw = len(raw) == len(device) and min(raw) > 0
        print(f"| {key.upper()} | {len(device)} | {target} | {stats.mean(device):.3f} | "
              f"{p95(device):.3f} | {stats.mean(pc):.3f} | {p95(pc):.3f} | {rate(device, pc)} | "
              f"{rate(device, raw) if use_raw else '—'} | {rate(raw, pc) if use_raw else '—'} |")
    print("\n全程钟速由各自相邻帧间隔总和之比计算，排除跨会话与序号缺口。")


def stability(rows, trace=None):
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
    print("| 设备 | 帧数 | 会话 | 平均进程数 | CPU % | 峰值 RSS MiB | 采集耗时均值 ms | 部分名单 | 跳周期 | 丢弃 | 界面合并 | 最后采集器数 |")
    print("| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for key in ("ab" if dual else "a"):
        d = last[key]
        cpu = d.get("collector_cpu_pct", float("nan"))
        print(f"| {key.upper()} | {d['samples']} | {d['sessions']} | {d['avg_processes']:.1f} | "
              f"{cpu:.2f} | {d['peak_rss_MiB']:.2f} | {d['sample_ms']:.2f} | {d['partial']} | "
              f"{d['skipped']} | {d['dropped']} | {d['coalesced']} | {d['last_collectors']} |")
    print(f"\nWindows 工作集峰值 {last['peak_working_MiB']:.2f} MiB，"
          f"事件循环最大观测间隔 {last['event_loop_max_ms']} ms。")
    keys = "ab" if dual else "a"
    if "latest_timing" in last["a"]:
        timing_report(last, keys)
        print(f"\n末次窗口对象数 {last['window_objects']}，控件数 {last['widgets']}，"
              f"系统句柄数 {last.get('handles', '—')}。")
    if trace:
        frame_report(trace, last, keys)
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
    parser.add_argument("--frames", type=Path, help="optional EMBWAVE_FRAME_LOG from the same run")
    args = parser.parse_args()
    with args.jsonl.open(encoding="utf-8-sig") as stream:
        data = [json.loads(line) for line in stream if line.strip()]
    require(data, "empty log")
    if "group" in data[0]:
        matrix(data)
    else:
        require(data[-1]["a"]["samples"], "no snapshots yet")
        stability(data, args.frames)
