"""控制台单次运行的 CPython 兼容进程。仅运行用户主动启动的受信脚本。

每次 API 调用等待主进程确认，收流、会话和超时由主进程管理。独立进程允许
停止死循环，不能限制脚本权限。脚本标准输出和错误流不参与管道协议。
"""
import json
import math
import os
import re
import struct
import sys
import time
import traceback


def _pipe():
    reader = os.fdopen(os.dup(0), "rb")
    writer = os.fdopen(os.dup(1), "wb")
    with open(os.devnull, "rb+") as dev:
        os.dup2(dev.fileno(), 0)
        os.dup2(dev.fileno(), 1)
    return reader, writer


_reader, _writer = _pipe()
_serial = 0
_MAX_BUF = 1 << 20
_rest = b""
_passed = _failed = 0


def _rpc(op, payload=b"", **fields):
    global _serial
    _serial += 1
    msg = dict(v=1, id=_serial, op=op, passed=_passed, failed=_failed, **fields)
    header = json.dumps(msg).encode("ascii")
    if len(payload) > _MAX_BUF:
        raise ValueError("script payload exceeds 1 MiB")
    _writer.write(struct.pack(">II", len(header) + len(payload), len(header)))
    _writer.write(header)
    _writer.write(payload)
    _writer.flush()
    length, hlen = struct.unpack(">II", _reader.read(8))
    if hlen > 4096 or not (0 <= length - hlen <= _MAX_BUF):
        raise ValueError("invalid script frame")
    reply = json.loads(_reader.read(hlen))
    if any(reply.get(k) != msg[k] for k in ("v", "id", "op")):
        raise ValueError("invalid script reply")
    result = _reader.read(length - hlen)
    if len(result) != length - hlen:
        raise EOFError("missing script response")
    return result


def hexs(text):
    text = re.sub(r"0x|[\s,]", "", str(text), flags=re.I)
    if len(text) % 2:
        raise ValueError("hex 长度必须为偶数: %s" % text)
    return bytes.fromhex(text)


def _bytes(data, hex_mode):
    if isinstance(data, (bytes, bytearray)):
        return bytes(data)
    return hexs(data) if hex_mode else str(data).encode("utf-8")


def _timeout(ms):
    if ms is None or ms < 0 or not math.isfinite(ms):
        raise ValueError("timeout 不能为负：%r" % (ms,))
    return ms


def send(data, hex=False):
    payload = _bytes(data, hex)
    return len(payload) if payload and _rpc("send", payload) == b"1" else 0


def recv(timeout=1000):
    global _rest
    _timeout(timeout)
    if _rest:
        out, _rest = _rest, b""
        return out
    return _rpc("recv", timeout=math.ceil(timeout))


def expect(pattern, timeout=1000, hex=False):
    global _rest
    pattern = _bytes(pattern, hex)
    if not pattern:
        raise ValueError("expect 的 pattern 不能为空")
    if len(pattern) > _MAX_BUF:
        raise ValueError("expect pattern exceeds 1 MiB")
    deadline = time.monotonic() + _timeout(timeout) / 1000
    start = 0
    final_read = False
    while True:
        # 先检查新块与上一次尾部的交界，再淘汰旧数据，避免丢掉刚收全的匹配。
        idx = _rest.find(pattern, start)
        if idx >= 0:
            end = idx + len(pattern)
            out, _rest = _rest[:end], _rest[end:]
            return out
        if len(_rest) > _MAX_BUF:
            _rest = _rest[-_MAX_BUF:]
            _rpc("truncated")
        remaining = max(0, math.ceil((deadline - time.monotonic()) * 1000))
        if final_read:
            return None
        # 到期允许最后一次非阻塞读取已排队的数据，持续输入不能无限延长等待。
        final_read = not remaining
        chunk = _rpc("recv", timeout=remaining, snapshot=final_read)
        if not chunk:
            if final_read:
                return None
            deadline = 0
            continue
        start = max(0, len(_rest) - len(pattern) + 1)
        _rest += chunk


def sleep(ms):
    time.sleep(_timeout(ms) / 1000)


def log(*args):
    text = " ".join(str(a) for a in args)
    _rpc("log", text[:65536].encode("utf-8", errors="replace"))


def check(cond, msg=""):
    global _passed, _failed
    ok = bool(cond)
    if ok:
        _passed += 1
    else:
        _failed += 1
    log("  %s %s" % ("✓" if ok else "✗", msg or "check"))
    return ok


def main():
    if os.name == "posix":
        os.setsid()
    code = _rpc("ready").decode("utf-8")
    api = dict(__name__="__commtool_script__", send=send, recv=recv, expect=expect,
               sleep=sleep, log=log, check=check, hexs=hexs)
    try:
        exec(compile(code, "<script>", "exec"), api)
        result = "checks" if _failed else "ok"
    except SyntaxError as err:
        log("语法错误 第 %s 行: %s" % (err.lineno, err.msg))
        result = "error"
    except BaseException:
        log(traceback.format_exc(limit=6).rstrip())
        result = "error"
    _rpc("done", result.encode("ascii"))


main()
