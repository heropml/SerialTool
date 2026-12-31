"""pySerial 串口适配进程。标准输入输出仅传输长度前缀帧，退出时关闭端口。"""
import json
import os
import struct
import sys
import threading

PREFIX = struct.Struct(">II")
MAX_HEADER = 16 * 1024
MAX_PAYLOAD = 4 * 1024 * 1024
writer = threading.Lock()
stopping = threading.Event()
changing = threading.Event()


def emit(op, payload=b"", **fields):
    """串行化读取线程和命令线程，防止两个输出帧交错。"""
    header = json.dumps(dict(op=op, **fields), ensure_ascii=False).encode("utf-8")
    packet = PREFIX.pack(len(header) + len(payload), len(header)) + header + payload
    with writer:
        remaining = memoryview(packet)
        while remaining:
            size = os.write(sys.stdout.fileno(), remaining)
            if not size:
                raise BrokenPipeError("pySerial response pipe closed")
            remaining = remaining[size:]


def message():
    """读取一条命令，拒绝长度错误和未完整交付的命令。"""
    data = sys.stdin.buffer.read(PREFIX.size)
    if not data:
        return {}, b""
    length, size = PREFIX.unpack(data)
    if not 0 < size <= MAX_HEADER or not 0 <= length - size <= MAX_PAYLOAD:
        raise ValueError("Invalid pySerial request length")
    frame = sys.stdin.buffer.read(length)
    if len(frame) != length:
        raise EOFError("Incomplete pySerial request")
    return json.loads(frame[:size]), frame[size:]


def receive(port):
    """先阻塞读取首字节，再合并同次驱动缓冲中的后续数据。"""
    while not stopping.is_set():
        try:
            pending = min(port.in_waiting, 65536)
            data = port.read(pending or 1)
            if not data:
                continue
            try:
                if not pending and not stopping.is_set():
                    rest = min(port.in_waiting, 65535)
                    if rest:
                        data += port.read(rest)
            finally:
                if not stopping.is_set():
                    emit("rx", data)
        except (OSError, ValueError, TypeError) as error:
            if changing.is_set():
                continue
            if not stopping.is_set():
                emit("failed", reason=str(error))
            return


def apply(port, fields):
    """切换流控前先取消旧模式，防止驱动短暂收到两种互斥模式。"""
    if port.rtscts and not fields["rtscts"]:
        port.rtscts = False
    if port.xonxoff and not fields["xonxoff"]:
        port.xonxoff = False
    port.apply_settings(fields)


def reconfigure(port, fields):
    """驱动拒绝后完整恢复已知配置，恢复失败则交由主循环报错并退出。"""
    previous = {key: getattr(port, key) for key in fields}
    changing.set()
    try:
        try:
            apply(port, fields)
        except (OSError, ValueError, TypeError, OverflowError) as error:
            apply(port, previous)
            emit("configured", reason=str(error) or "Serial parameters rejected")
        else:
            emit("configured")
    finally:
        changing.clear()


def dispatch(port, header, data):
    op = header["op"]
    if op == "send" and port.port == "loop://":
        # 回环没有外部输入。单线程按驱动队列容量分批写入再读回，
        # 避免读写线程逐字节竞争。回传内容只取自驱动，不复制请求充当应答。
        chunk = min(4096, port.buffer_size)
        for pos in range(0, len(data), chunk):
            block = data[pos:pos + chunk]
            if port.in_waiting or port.write(block) != len(block):
                raise OSError("Incomplete loop write")
            reply = port.read(len(block))
            if len(reply) != len(block):
                raise OSError("Incomplete loop read")
            emit("rx", reply, size=len(block))
    elif op == "send":
        accepted = port.write(data)
        if accepted != len(data):
            raise OSError("Incomplete serial write")
        emit("sent", size=accepted)
    elif op == "configure":
        reconfigure(port, header["settings"])
    elif op == "lines":
        state = {}
        for key, attr in (("cts", "cts"), ("dsr", "dsr"), ("ri", "ri"), ("dcd", "cd")):
            try:
                state[key] = bool(getattr(port, attr))
            except (AttributeError, OSError, ValueError):
                state[key] = None
        emit("lines", lines=state)
    elif op in ("break", "dtr", "rts"):
        try:
            if op != "rts" or not port.rtscts:
                setattr(port, "break_condition" if op == "break" else op, header["on"])
        except (OSError, ValueError) as error:
            emit("warning", reason=str(error))
    else:
        raise ValueError("Unknown pySerial command")


def run():
    import serial

    header, _ = message()
    if header.get("op") != "open":
        raise ValueError("Missing serial port configuration")
    name = header["port"]
    settings = dict(header["settings"], timeout=0.05, write_timeout=2.0)
    if name == "loop://":
        # 与原版相同，回环写入不按波特率模拟超时。只读取已经入队的字节。
        settings.update(timeout=0, write_timeout=None)
        port = serial.serial_for_url(name, do_not_open=True, **settings)
    else:
        port = serial.Serial(port=None, **settings)
        port.port = name
    port.dtr = header["dtr"]
    if not port.rtscts:
        port.rts = header["rts"]
    port.open()
    reader = None if name == "loop://" else threading.Thread(target=receive, args=(port,), daemon=True)
    try:
        emit("open")
        if reader:
            reader.start()
        while True:
            header, data = message()
            if not header:
                return
            dispatch(port, header, data)
    finally:
        stopping.set()
        try:
            if reader and reader.is_alive():
                try:
                    port.cancel_read()
                except (AttributeError, OSError, NotImplementedError):
                    pass
                reader.join(timeout=0.15)
        finally:
            port.close()


if __name__ == "__main__":
    try:
        run()
    except Exception as error:
        emit("failed", reason=str(error)[:2000] or type(error).__name__)
