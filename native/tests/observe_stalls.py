"""从测试进程外观察 GUI 停顿附近的 CPU 时间，不修改应用的执行状态。

Windows 下传入 soak_mixed.exe 的 PID 和测试输出 JSON 路径。只记录加入监测
之后的新事件。进程 CPU 为所有线程之和，可大于墙钟间隔。采样和日志投递
存在延迟，仅作归因辅助。观察者自身明显延迟时不可准确对齐停顿边界。
"""
import argparse
from collections import deque
import json
from pathlib import Path
import time

import psutil


def sample(process):
    cpu = process.cpu_times()
    mem = process.memory_info()
    return (time.monotonic() * 1000, (cpu.user + cpu.system) * 1000,
            getattr(mem, "num_page_faults", 0), mem.rss)


def describe(points):
    start, end = points[0], points[-1]
    return {"elapsed_ms": round(end[0] - start[0], 2), "cpu_ms": round(end[1] - start[1], 2),
            "faults": end[2] - start[2], "rss_change": end[3] - start[3],
            "sample_max_ms": round(max((b[0] - a[0] for a, b in zip(points, points[1:])), default=0), 2)}


def watch(pid, report):
    proc = psutil.Process(pid)
    if proc.name().lower() not in ("soak_mixed.exe", "soak_mixed"):
        raise ValueError("Only a running soak_mixed test can be monitored")
    with report.with_suffix(".events.log").open("rb") as log, report.with_suffix(
            ".cpu.jsonl").open("x", encoding="utf8") as out:
        log.seek(0, 2)
        samples = deque(maxlen=240)
        partial = b""
        print(json.dumps({"started_epoch": time.time(), "pid": pid}), file=out, flush=True)
        while proc.is_running():
            partial += log.read()
            now = sample(proc)
            samples.append(now)
            while b"\n" in partial:
                line, partial = partial.split(b"\n", 1)
                if not line.startswith((b"STALL ", b"PROGRESS ")):
                    continue
                event = json.loads(line.split(b" ", 1)[1])
                record = {key: event[key] for key in ("start_ms", "gap_ms", "minute") if key in event}
                length = event.get("gap_ms", 1000)
                index = len(samples) - 1
                while index and now[0] - samples[index][0] < length:
                    index -= 1
                window = list(samples)[index:]
                record.update(describe(window))
                if len(window) >= 6:
                    record["inner"] = describe(window[1:-2])
                print(json.dumps(record), file=out, flush=True)
            time.sleep(0.025)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pid", type=int)
    parser.add_argument("report", type=Path)
    args = parser.parse_args()
    try:
        watch(args.pid, args.report)
    except psutil.NoSuchProcess:
        pass
