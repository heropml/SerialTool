"""在独立应用进程连续测三条回环收发、切换标签、重连和 GUI 心跳。

python -B native/tests/soak_mixed.py --exe build/qt6/soak_mixed.exe --seconds 60
长测可用 --seconds 28800 --output build/m9-soak-8h.json。需 psutil 和 pyserial。
资源数据按真实时间采样，报告后半程分段中位数。短测仅用于找明显增长趋势，
不作为排除泄漏的证明。心跳是隐藏主窗口事件循环间隔，不是屏幕帧率。
"""
import argparse
import json
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys
from contextlib import contextmanager
import time

import psutil

ROOT = Path(__file__).resolve().parents[2]


def sample(process, elapsed):
    """同一次采样中记录主进程与进程树。RSS 求和可能重复包含共享页。"""
    with process.oneshot():
        memory = process.memory_info()
        row = {"second": round(elapsed, 3), "rss_bytes": memory.rss,
               "threads": process.num_threads()}
        if hasattr(memory, "private"):
            row["private_bytes"] = memory.private
        if hasattr(process, "num_handles"):
            row["handles"] = process.num_handles()
        elif hasattr(process, "num_fds"):
            row["fds"] = process.num_fds()
    children = process.children(recursive=True)
    row.update(children=len(children), child_rss_bytes=0, tree_rss_bytes=memory.rss)
    if hasattr(memory, "private"):
        row["tree_private_bytes"] = memory.private
    for child in children:
        try:
            info = child.memory_info()
            row["child_rss_bytes"] += info.rss
            row["tree_rss_bytes"] += info.rss
            if "tree_private_bytes" in row:
                row["tree_private_bytes"] += info.private
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            pass
    return row


def summarize(samples):
    """用后半程四个等样本数区间评估趋势，尽量排除启动、历史填充和重连抖动。"""
    tail = samples[len(samples) // 2:]
    if len(tail) < 4:
        return {}
    metrics = {}
    for key in tail[0]:
        if key == "second":
            continue
        values = [s[key] for s in tail]
        medians = [statistics.median(values[i * len(values) // 4:(i + 1) * len(values) // 4])
                   for i in range(4)]
        metrics[key] = {"peak": max(s[key] for s in samples), "tail_medians": medians,
                        "tail_delta": medians[-1] - medians[0],
                        "tail_rising_each_quarter": all(a < b for a, b in zip(medians, medians[1:]))}
    return metrics


@contextmanager
def stay_awake(enabled):
    """Windows 长测运行期间请求系统保持唤醒，允许熄屏，退出时恢复原状态。"""
    if not enabled or os.name != "nt":
        yield
        return
    import ctypes
    state = ctypes.WinDLL("kernel32", use_last_error=True).SetThreadExecutionState
    state.argtypes = (ctypes.c_uint32,)
    state.restype = ctypes.c_uint32
    previous = state(0x80000001)
    if not previous:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        state(previous | 0x80000000)


def run(executable, seconds, scale, skin, bulk, path, timestamps=False):
    """只监测由本次测试创建的子进程，超时或中断时回收。"""
    env = dict(os.environ, COMMTOOL_TEST_NO_PORTS="1", COMMTOOL_SIMULATE_SERIAL="1",
               COMMTOOL_SIMULATE_HARDWARE="1", COMMTOOL_SERIAL_BACKEND="pyserial",
               COMMTOOL_PYTHON=sys.executable, COMMTOOL_NO_UPDATE="1", QT_SCALE_FACTOR=str(scale),
               COMMTOOL_MIXED_SKIN=skin, COMMTOOL_MIXED_BULK=str(int(bulk)),
               COMMTOOL_MIXED_TIMESTAMPS=str(int(timestamps)), QT_FONT_DPI="96", PYTHONDONTWRITEBYTECODE="1")
    if os.name == "nt":
        env["QT_QPA_PLATFORM"] = "windows:fontengine=gdi"
    elif sys.platform.startswith("linux") and not os.environ.get("DISPLAY"):
        env["QT_QPA_PLATFORM"] = "offscreen"
    isolate = env.get('COMMTOOL_MIXED_PROBE', '') in ('tabs-only', 'serial-only', 'tcp-only', 'udp-only')
    command = [str(executable), str(seconds)]
    samples = []
    start = time.monotonic()
    started = time.time()
    with path.with_suffix(".events.log").open("w+b") as log, path.with_suffix(".memory.jsonl").open(
            "w", encoding="utf-8") as trace:
        proc = subprocess.Popen(command, env=env,
                                stdout=log, stderr=subprocess.STDOUT)
        try:
            process = psutil.Process(proc.pid)
            while proc.poll() is None:
                elapsed = time.monotonic() - start
                if elapsed > seconds + 50:
                    break
                try:
                    samples.append(sample(process, elapsed))
                    print(json.dumps(samples[-1]), file=trace, flush=True)
                    if len(samples) % 60 == 0:
                        print("running", round(elapsed), "s", samples[-1], flush=True)
                except psutil.NoSuchProcess:
                    break
                try:
                    proc.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    pass
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait()
        result = None
        log.seek(0)
        for line in log:
            if isolate and line.startswith(b"BATCH "):
                result = json.loads(line[6:])
                result['probe'] = env['COMMTOOL_MIXED_PROBE']
            elif line.startswith(b"RESULT "):
                result = json.loads(line[7:])
        log.seek(max(0, log.tell() - 3000))
        output = log.read().decode("utf-8", "replace")
    resources = summarize(samples)
    if isolate:
        ok = bool(result and result.get('error') == '' and result['count'] and result['ms'] >= seconds * 1000
                  and proc.returncode == 0 and resources)
    else:
        ok = bool(result and result["ok"] and proc.returncode == 0 and resources
                  and result.get("skin") == skin and abs(result["dpr"] - scale) < .001
                  and result["line_bytes"] == (2048 if bulk else 96)
                  and result.get("timestamps", False) == timestamps
                  and result["duration_ms"] == seconds * 1000)
    return {"ok": ok, "exe": command[0], "seconds": seconds, "started_epoch": started,
            "platform": platform.platform(), "python": platform.python_version(),
            "elapsed_seconds": round(time.monotonic() - start, 3),
            "exit_code": proc.returncode, "failure_log": "" if ok else output[-3000:],
            "test": result, "resources": resources, "samples": samples}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "build/qt6/soak_mixed.exe")
    parser.add_argument("--output", type=Path, default=ROOT / "build/m9-soak.json")
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--bulk", action="store_true", help="每个 10 ms 心跳每路提交 2 KiB")
    parser.add_argument("--skin", choices=("classic", "moonlight", "aurora", "pine", "sunset"), default="classic")
    parser.add_argument("--scale", type=float, choices=(1, 1.25, 1.5, 1.75, 2), default=1)
    parser.add_argument("--isolate", choices=("tabs-only", "serial-only", "tcp-only", "udp-only"),
                        help="隔离测试，只反复切页或重连指定端点，统计次数及内存，不计吞吐")
    parser.add_argument("--timestamps", action="store_true", help="Qt 6 额外测试开启时间戳后的格式数量")
    parser.add_argument("--stay-awake", action="store_true", help="Windows 测试期间阻止自动睡眠，允许熄屏")
    args = parser.parse_args()
    if args.isolate:
        if args.timestamps or args.bulk:
            parser.error("Isolation runs without --bulk or --timestamps")
        os.environ["COMMTOOL_MIXED_PROBE"] = args.isolate
    if not args.exe.is_file() or not 10 <= args.seconds <= 86400:
        parser.error("Provide an existing --exe and --seconds in 10..86400")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with stay_awake(args.stay_awake):
        report = run(args.exe.resolve(), args.seconds, args.scale, args.skin, args.bulk,
                     args.output, args.timestamps)
    args.output.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({k: v for k, v in report.items() if k not in ("samples", "test")}, indent=2))
    print(args.output)
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
