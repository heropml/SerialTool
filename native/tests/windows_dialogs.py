"""Windows 原生文件框验收。仅操作本次创建的测试进程，所有文件均在临时目录中。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import time

import win32con as c
import win32gui as w
import win32process as wp


def windows(pid):
    result = []
    def collect(h, _):
        if wp.GetWindowThreadProcessId(h)[1] == pid and w.IsWindowVisible(h) and w.GetClassName(h) == "#32770":
            result.append(h)
    w.EnumWindows(collect, None)
    return result


def children(h):
    result = []
    def collect(child, _):
        if w.IsWindowVisible(child):
            result.append((child, w.GetClassName(child), w.GetDlgCtrlID(child)))
    w.EnumChildWindows(h, collect, None)
    return result


def drive(process, folder):
    request = folder / "request"
    step, deadline, seen = None, time.monotonic()+45, []
    while process.poll() is None:
        time.sleep(.05)
        if time.monotonic() > deadline:
            raise TimeoutError((step, [(w.GetWindowText(h),children(h)[:4]) for h in windows(process.pid)]))
        if not step:
            if not request.exists():
                continue
            msg = request.read_text(encoding="utf-8")
            if msg.count("|") != 2:
                continue
            tag, mode, name = msg.split("|")
            request.unlink()
            if name and (folder/name).resolve().parent != folder:
                raise ValueError("File outside the temporary test directory")
            print(tag, mode, flush=True)
            step, deadline = "choose", time.monotonic()+25
        dialogs = windows(process.pid)
        if not dialogs:
            continue
        if step == "choose":
            dialog = dialogs[0]
            controls = children(dialog)
            edits = [h for h,kind,num in controls if kind == "Edit" and num in (1001,1148)]
            if (mode != "cancel" and not edits) or not {1,2}.issubset(n for _,k,n in controls if k == "Button"):
                continue
            time.sleep(.12)
            title = w.GetWindowText(dialog)
            print("opened", dialog, title, flush=True)
            if mode == "cancel":
                w.PostMessage(dialog, c.WM_COMMAND, 2, 0)
            else:
                target = str(folder/name)
                w.SendMessage(edits[0], c.WM_SETTEXT, 0, target)
                time.sleep(.06)
                w.PostMessage(dialog, c.WM_COMMAND, 1, 0)
            if mode in ("decline","bad"):
                step = "alert"
                continue
        elif step == "alert":
            other = [h for h in dialogs if h != dialog and w.IsWindowEnabled(h)]
            if not other:
                continue
            message = other[0]
            code = 7 if mode == "decline" else 1
            labels = ("否", "no") if mode == "decline" else ("确定", "確定", "ok")
            buttons = [h for h,k,n in children(message) if k == "Button" and
                       (n == code or w.GetWindowText(h).replace("&","").lower().startswith(labels))]
            if not buttons:
                raise RuntimeError((w.GetWindowText(message),[w.GetWindowText(h) for h,k,n in children(message) if k=="Button"]))
            print("alert",w.GetWindowText(message),code,flush=True)
            w.PostMessage(buttons[0], c.BM_CLICK, 0, 0)
            step = "back"
            continue
        else:
            if dialog not in dialogs or not w.IsWindowEnabled(dialog):
                continue
            w.PostMessage(dialog, c.WM_COMMAND, 2, 0)
        for _ in range(100):
            if dialog not in windows(process.pid):
                break
            time.sleep(.03)
        seen.append((tag,mode,title))
        print("verified", seen[-1], flush=True)
        step, deadline = None, time.monotonic()+40
    if process.returncode or step or request.exists():
        raise RuntimeError((process.returncode, step, len(seen)))
    print("total", len(seen), "unique", len(set(x[0] for x in seen)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="CommTool-") as temp:
        folder = Path(temp).resolve()
        env = dict(os.environ, COMMTOOL_NATIVE_CASES=str(folder), COMMTOOL_NO_UPDATE="1",
                   COMMTOOL_TEST_NO_PORTS="1", COMMTOOL_SIMULATE_SERIAL="1",
                   COMMTOOL_SIMULATE_HARDWARE="1", QT_QPA_PLATFORM="windows")
        cmd = [str(args.exe.resolve()), "nativeFiles", "-o", str(folder/"qt.log")+",txt"]
        process = subprocess.Popen(cmd, cwd=temp, env=env)
        try:
            drive(process, folder)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            if (folder/"qt.log").exists():
                print((folder/"qt.log").read_text(encoding="utf-8", errors="replace")[-1500:])
