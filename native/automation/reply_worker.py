"""CommTool reply(frame, ctx) worker. Scripts require the user's trust."""

import json
import os
import re
import struct
import sys
import types
from functools import reduce
from operator import xor


def own_group():
    """Reap ordinary child processes when the supervisor kills this worker."""
    if os.name == "nt":
        import ctypes
        import ctypes.wintypes as wt
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.CreateJobObjectW.restype = wt.HANDLE
        kernel.SetInformationJobObject.argtypes = (wt.HANDLE, wt.INT, wt.LPVOID, wt.DWORD)
        kernel.AssignProcessToJobObject.argtypes = (wt.HANDLE, wt.HANDLE)
        job = kernel.CreateJobObjectW(None, None)
        # JOBOBJECT_EXTENDED_LIMIT_INFORMATION, LimitFlags after two LARGE_INTEGERs.
        info = ctypes.create_string_buffer(144 if ctypes.sizeof(wt.HANDLE) == 8 else 112)
        struct.pack_into("<I", info, 16, 0x2000)
        if not (job and kernel.SetInformationJobObject(job, 9, info, len(info))
                and kernel.AssignProcessToJobObject(job, -1)):
            raise ctypes.WinError(ctypes.get_last_error())
    else:
        import signal
        os.setsid()
        read, write = os.pipe()
        if os.fork() == 0:
            os.close(write)
            for fd in (0, 1, 2):
                os.close(fd)
            os.read(read, 1)
            os.killpg(os.getpgrp(), signal.SIGKILL)
            os._exit(0)
        os.close(read)


def reply(request, code):
    ctx = types.SimpleNamespace(
        state=request["state"], seq=request["seq"], hits=request["hits"],
        crc=crc_impl,
        crc16=lambda d: crc_impl(d, 16, 0x8005, 0xFFFF, True, True, byteorder="little"),
        crc8=lambda d: crc_impl(d, 8, 0x07, 0),
        sum8=lambda d: bytes([sum(bytes(d)) & 255]),
        xor8=lambda d: bytes([reduce(xor, bytes(d), 0)]),
        hexbytes=lambda s: bytes.fromhex(re.sub("[^a-fA-F0-9]", "", re.sub("0[xX]", "", str(s)))),
        tohex=lambda d: bytes(d).hex(" ").upper())
    scope = {}
    exec(code, scope)
    fn = scope.get("reply")
    if not callable(fn):
        raise ValueError("脚本须定义 reply(frame, ctx) 函数")
    parts = fn(bytes.fromhex(request["data"]), ctx)
    if parts is None:
        return []
    if isinstance(parts, (bytes, bytearray, str)):
        parts = [parts]
    if not isinstance(parts, (list, tuple)):
        raise TypeError("reply 返回类型须 bytes / str / list / None")
    result = []
    size = 2
    for item in parts:
        if isinstance(item, str):
            item = item.encode(request["codec"], errors="replace")
        if not isinstance(item, (bytes, bytearray)):
            raise TypeError("reply 返回 list 内含非 bytes / str 元素")
        if item:
            size += len(item) * 2 + 3
            if size > 1048576:
                raise ValueError("Reply too large")
            result.append(item.hex())
    return result


def main():
    own_group()
    reader = os.fdopen(os.dup(0), "rb")
    writer = os.fdopen(os.dup(1), "wb")
    with open(os.devnull, "r+b") as null:
        os.dup2(null.fileno(), 0)
        os.dup2(null.fileno(), 1)
    while prefix := reader.read(8):
        total, header_len = struct.unpack(">II", prefix)
        if not 0 < header_len <= 4096 or not 0 <= total - header_len <= 1048576:
            return
        header = json.loads(reader.read(header_len))
        data = reader.read(total - header_len)
        payload = b""
        if header["op"] == "hello":
            header["op"] = "ready"
        else:
            try:
                request = json.loads(data)
                try:
                    code = compile(request["script"], "<ar-script>", "exec")
                except Exception:
                    payload = b'{"compileFailed":true}'
                    raise
                payload = json.dumps(reply(request, code), separators=(",", ":")).encode()
            except BaseException as exc:
                header["error"] = ("%s: %s" % (type(exc).__name__, exc))[:500]
        body = json.dumps(header, ensure_ascii=False).encode()
        writer.write(struct.pack(">II", len(body) + len(payload), len(body)) + body + payload)
        writer.flush()


if __name__ == "__main__":
    main()
