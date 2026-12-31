"""Run deterministic business comparisons against a trusted v2 source checkout."""
import argparse
from collections import Counter
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import sys
import time

from differential import read, serial_replay, write

TYPES = "u8 i8 u16le u16be i16le i16be u32le u32be i32le i32be f32le f32be".split()
FUNCTIONS = (1, 2, 3, 4, 5, 6, 8, 11, 15, 16, 17, 22, 23, 43)


def wrap(body, variant, tid=7):
    if variant == "tcp":
        return struct.pack(">HHH", tid, 0, len(body)) + body
    if variant == "ascii":
        return b":" + (body + bytes([-sum(body) & 255])).hex().upper().encode() + b"\r\n"
    crc = 65535
    for byte in body:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xa001 if crc & 1 else 0)
    return body + struct.pack("<H", crc)


def slave_cases(rng):
    for mode in ("rtu", "ascii"):
        for fc in FUNCTIONS:
            for i in range(24):
                n = i + 1
                pdu = struct.pack(">BBHH", 1, fc, i % 4, n)
                if fc in (11, 17):
                    pdu = pdu[:2]
                elif fc == 8:
                    pdu = pdu[:2] + struct.pack(">HH", 0, i)
                elif fc == 5:
                    pdu = pdu[:4] + bytes([255 * (i % 2), 0])
                elif fc == 22:
                    pdu += b"\x12\x34"
                elif fc in (15, 16, 23):
                    data = rng.randbytes((n + 7) // 8 if fc == 15 else n * 2)
                    if fc == 23:
                        pdu += pdu[2:6]
                    pdu += bytes([len(data)]) + data
                elif fc == 43:
                    pdu = pdu[:2] + bytes([14, 1 + i % 4, i % 3])
                op = ("valid", "corrupt", "short", "extra", "other", "broadcast")[i // 4]
                if op == "short":
                    pdu = pdu[:-1]
                if op == "extra":
                    pdu += b"\0"
                if op in ("other", "broadcast"):
                    pdu = bytes([2 if op == "other" else 0]) + pdu[1:]
                tx = wrap(pdu, mode)
                if op == "corrupt":
                    tx = tx[:2] + bytes([tx[2] ^ 1]) + tx[3:]
                follow = wrap(bytes.fromhex("010100000008" if fc in (5, 15) else "010300000004"), mode)
                yield [mode, tx.hex(), follow.hex(), fc, op]
        follow = wrap(bytes.fromhex("010300000004"), mode).hex()
        yield [mode, wrap(bytes.fromhex("01080000"), mode).hex(), follow, 8, "empty-echo"]
        for code in (1, 2, 3, 4):
            for target in (3, 127, 255):
                tx = wrap(bytes([1, 43, 14, code, target]), mode)
                yield [mode, tx.hex(), follow, 43, "valid"]


def cases(seed):
    rng = random.Random(seed)
    g = {k: [] for k in ("build", "read", "stream", "master", "slave", "reply", "script", "sequence")}
    for kind in TYPES:
        bits = 8 if kind.endswith("8") else 16 if "16" in kind else 32
        hi = 1 << (bits - kind.startswith("i"))
        lo = -hi if kind.startswith("i") else 0
        values = [lo - 1, lo, hi - 1, hi, "-", "0x0a", "+17", "-0x1", "1_2",
                  "１２", "0xA_B", "0x_F", "1__2", "", "1.99", "1e-60", "-0.0", "3.5e38"]
        values.extend(rng.randint(lo, hi - 1) for _ in range(12))
        for i, v in enumerate(values):
            for cs in (1, 5, 7):
                g["build"].append([["hex", "hex", "aa,55"], ["length", ("u8", "u16be")[i % 2], ""],
                                   ["num", kind, str(v)], ["checksum", cs, ""]])
    for size in (0, 1, 2, 251, 252, 253, 254, 255, 256, 1023):
        for cs in range(10):
            g["build"].append([["length", "u8", ""], ["hex", "hex", rng.randbytes(size).hex()],
                               ["checksum", cs, ""]])
    for kind in TYPES + [k + "x" for k in TYPES] + ["hex1", "hex8", "str6", "u8xx", "hex0", "bad"]:
        for off in (-1, 0, 1, 4, 7, 8, 2147483647):
            g["read"].extend([[rng.randbytes(8).hex(), off, kind] for _ in range(7)])
    for width in (1, 2, 4):
        for big in (True, False):
            for size in [0, 1, 2, 7, 32, 125, 250] + ([8192, 9600] if width > 1 else []):
                for extra in (0, 2 + width):
                    cfg = dict(on=True, header="ab cd", len_off=2, len_width=width,
                               len_be=big, len_extra=extra, max_frame=16384)
                    value = (size + width + 2 - extra).to_bytes(width, "big" if big else "little")
                    pkt = b"\xab\xcd" + value + rng.randbytes(size)
                    feed = b"\0\xab" + pkt + pkt
                    for stride in (1, 3, 23) if size < 256 else (1024, 8300):
                        chunks = [feed[j:j + stride].hex() for j in range(0, len(feed), stride)]
                        g["stream"].append([cfg, chunks, [pkt.hex()] * 2])
    for mode in ("rtu", "ascii", "tcp"):
        for fc in FUNCTIONS:
            for i in range(70):
                n = rng.choice([1, 2, 8, 9, 123, 125, 126, 2000, 2001, 0, -1]) if i >= 30 else 1 + i % 5
                limit = {15: 1968, 16: 123, 23: 121}.get(fc)
                rule = dict(unit=1 if i < 30 else rng.choice([0, 1, 17, 247, 248, 255, 256, -1]),
                            addr=i if i < 30 else rng.choice([0, 1, 65534, 65535, 65536, -1]),
                            func=fc, qty=n, period=100, wval=i % 2 if fc == 5 else 60000 + i,
                            diag_sub=0, write_addr=2, and_mask=0xff0f, or_mask=0x30,
                            read_code=i % 4 + 1, object_id=i % 3)
                if limit:
                    count = i % 10 + 1 if i < 30 else rng.choice([0, 1, limit, limit + 1])
                    rule["wvals"] = [rng.randrange(2 if fc == 15 else 65536) for _ in range(count)]
                if i > 45 and fc in (5, 6, 8):
                    rule["wval"] = rng.choice([-1, 2, 1.5, "0x10", "", 65536])
                g["master"].append([mode, i * 317, rule])
        # 旧配置可只保留单个整数或完整的 FC23 嵌套读写参数。
        for value in (0, 12, 65535):
            g["master"].append([mode, 41, dict(unit=1, func=16, addr=0, wval=value)])
            rw = dict(read_addr=9, read_qty=2, write_addr=7, write_vals=[value])
            g["master"].append([mode, 42, dict(unit=1, func=23, rw=rw)])
    g["slave"] = list(slave_cases(rng))
    for i in range(120):
        raw = b"\xaa" + rng.randbytes(5)
        rule = dict(on=True, match=["AA", "AA ??", "AA", "00"][i % 4], match_hex=True, mode=i % 3,
                    reply=["{r0-2} {seq}", "FE {r1+0x10} {r2^255}", "AB|CD", "FE {r5-1}", "FF", "BB GG"][i % 6],
                    reply_hex=True, cs=i % 10, delay=0)
        if i % 7 == 0:
            rule["match"] = raw.hex()
        if i % 5 == 0:
            rule["cs_segs"] = [dict(start=0, end=-1, algo=5)]
        if i % 11 == 0:
            rule["verify"] = 5
        g["reply"].append([rule, raw.hex()])
    for pattern in [r"^ID=(\d+)", r"ID=(\d+)(?:,([A-Z]+))?", "ID=", "XX"]:
        for text in ("ID=123", "ID=1,TEST", "ID=9\n", "NO"):
            g["reply"].append([dict(on=True, match=pattern, match_hex=False, mode=3,
                                    reply="OK:{1}/{2}", reply_hex=False), text.encode().hex()])
    g["script"] = ["send('中文🙂')", "send('0x41,42 00 FF', hex=True)", "send(bytes(range(256)))",
                   "send([0,127,255])", "send('ABC'); check(expect('AB')==b'AB'); check(recv(50)==b'C')",
                   "send(b'\\x00AB'); check(expect('00 41',hex=True)==b'\\x00A'); send(recv(100))",
                   "for i in range(32):\n send(bytes([i])); check(recv(500)==bytes([i]))",
                   "send('odd',hex=True)", "send('a'); raise ValueError('test')", "check(False)", "recv(-1)",
                   "send('')", "send(b'')", "check(recv(0)==b'')", "if :", "send(hexs('aa bb'))"]
    for spec in ["hex:0:2", "hex:2:4", "hex:6:1", "hex:-1:1", "text", "bad",
                 "modbus:f32le:0", "modbus:u16be:1", "modbus:i8:3", "modbus:hex2:0",
                 "modbus:bad:0", "modbus:u32be:3", "modbus:str2:0"]:
        for cs in (0, 5, 7):
            step = dict(on=True, send="ABCD", send_hex=False, cs=cs, expect="41 42",
                        expect_hex=True, mode=2, timeout=250, delay=0, retry=0, on_timeout="stop")
            g["sequence"].append([dict(step, extract_dsl="x=" + spec),
                                  dict(step, send="result=$" + "{x}", expect="", cs=0)])
    for i in range(10):
        g["sequence"].append([dict(step, send="41 42", send_hex=True, cs=i)])
    for text in ("ID={seq}{r0}", "ID=ok", "ID=ok,TEST"):
        g["reply"].append([dict(on=True, match="^ID=([^,]+)(?:,([A-Z]+))?$", match_hex=False,
                                mode=3, reply="{1}/{2}", reply_hex=False), text.encode().hex()])
    for match, retry in (("AA", 0), ("EE", 1)):
        g["sequence"].append([dict(step, send="AA", send_hex=True, expect=match, retry=retry, timeout=70,
                                   on_timeout="continue"), dict(step, send="ok", expect="", cs=0)])
    return g


def legacy(root, folder, g):
    sys.path.insert(0, str(root / "src"))
    os.environ.pop("QT_PLUGIN_PATH", None)
    try:
        import certifi
    except ImportError:
        from pip._vendor import certifi
        sys.modules["certifi"] = certifi
    import serial
    from PyQt5.QtWidgets import QApplication
    from PyQt5.QtTest import QTest
    from automation.script_console import ScriptWorker
    from main_window import CommTool, PortScannerThread, RttCatalog
    from protocol import binproto, frame_stream
    from modbus import modbus_master as m, modbus_slave as s, modbus_poll_plan as plan

    def forbidden(*args, **kwargs):
        raise RuntimeError("Physical serial disabled")

    serial.Serial.open = forbidden
    app = QApplication([])
    for method in ("_setup_tray", "_auto_update_check", "refresh_ports", "toast", "_info_dlg"):
        setattr(CommTool, method, lambda *a, **kw: None)
    for scanner in (PortScannerThread, RttCatalog):
        scanner.start = lambda *a, **kw: None

    def save(group, result):
        write(folder / ("old-" + group + ".json"), result)
        print(group, len(result), flush=True)

    def wait(condition):
        end = time.monotonic() + 8
        while not condition():
            if time.monotonic() > end:
                raise RuntimeError("Reference timeout")
            QTest.qWait(2)
        app.processEvents()

    def build(rows):
        try:
            return binproto.build_frame(rows, CommTool.compute_checksum).hex()
        except ValueError:
            return ""

    def master(mode, tid, rule):
        r = m.normalize_poll(rule)
        if plan.poll_reject_reason(r, mode):
            return ""
        arg, err = plan.build_poll_arg(r)
        if err:
            return ""
        args = (r["unit"], r["func"], r["addr"], arg)
        try:
            if mode == "tcp":
                return m.build_tcp_request(tid, *args).hex()
            return (m.build_rtu_request if mode == "rtu" else m.build_ascii_request)(*args).hex()
        except ValueError:
            return ""

    save("build", [build(rows) for rows in g["build"]])
    fields = []
    for raw, offset, kind in g["read"]:
        value = binproto.read_field(bytes.fromhex(raw), offset, kind)
        fields.append("" if value is None else str(value))
    save("read", fields)
    streams = []
    for cfg, parts, _ in g["stream"]:
        parser = frame_stream.FrameStreamAssembler.from_cfg(dict(cfg, _header=bytes.fromhex(cfg["header"])))
        streams.append([b.hex() for part in parts for b in parser.feed(bytes.fromhex(part))])
    save("stream", streams)
    save("master", [master(*case) for case in g["master"]])
    outputs = []
    for mode, req, follow, _, _ in g["slave"]:
        bank = s.slave_bank_from_config(dict(on=True, addr=1))
        reply = bank.handle if mode == "rtu" else bank.handle_ascii
        outputs.append([(reply(bytes.fromhex(tx)) or b"").hex() for tx in (req, follow)])
    save("slave", outputs)

    for group in ("reply", "script", "sequence"):
        CommTool._settings_file = staticmethod(lambda profile="": str(folder / (group + ".ini")))
        w = CommTool("")
        w.cb_proto.setCurrentText("Virtual")
        w._update_net_fields()
        w.sw_vconn_loop.setChecked(group != "reply", animate=False)
        assert w.cb_proto.currentText() == "Virtual"
        w.open_conn()
        assert w.conn and w.conn.is_open
        outputs = []
        rx = []
        w.conn.data_received.connect(lambda data: rx.append(data.hex()))
        for case in g[group]:
            rx.clear()
            w.conn.tx_log.clear()
            status = []
            if group == "reply":
                rule, data = case
                w._ar_on = True
                w.active_session()._ar_enabled = True
                w._ar_modbus = {"on": False}
                w._ar_rules = [dict(rule)]
                w._ar_gap = w._ar_seq = 0
                w.conn.inject(bytes.fromhex(data))
                QTest.qWait(35)
            elif group == "script":
                worker = ScriptWorker(case)
                worker.send_requested.connect(w._script_send)
                worker.run_finished.connect(lambda ok, result: status.append(bool(ok)))
                w._script_begin(worker)
                worker.start()
                wait(lambda: status and not worker.isRunning())
                w._script_end(worker)
            else:
                w._seq_start(case, loops=1, stop_on_fail=True)
                wait(lambda: not w._seq_on)
                status = [r.get("status") for r in w._seq_results]
            QTest.qWait(4)
            outputs.append([[b.hex() for b in w.conn.tx_log], list(rx), status])
        save(group, outputs)
        w._shutdown()
        w.deleteLater()
        app.processEvents()

    stream = bytes.fromhex(payloads(folder, "old"))
    write(folder / "old-serial.json", serial_replay(app, stream))


def payloads(folder, version):
    """Concatenate actual wire output in the same group order as the Qt runner."""
    pieces = []
    for name in ("build", "master", "reply", "script", "sequence", "slave"):
        for row in read(folder / f"{version}-{name}.json"):
            if name in ("build", "master"):
                pieces.append(row)
            elif name == "slave":
                pieces.extend(row)
            else:
                pieces.extend(row[0])
    return "".join(pieces)


def slave_expected(case, old):
    mode, req, _, fc, op = case
    initial = bytes.fromhex("01010100" if fc in (5, 15) else "010308" + "00" * 8)
    unchanged = wrap(initial, mode).hex()
    if op in ("other", "corrupt"):
        return ["", unchanged], "ignore"
    if op == "extra":
        return [wrap(bytes([1, fc | 128, 3]), mode).hex(), unchanged], "length"
    if op == "empty-echo":
        return [req, unchanged], "empty-echo"
    if op == "valid" and fc == 43:
        data = bytes.fromhex(req)
        body = data[:-2] if mode == "rtu" else bytes.fromhex(data[1:-2].decode())[:-1]
        code, start = body[3:5]
        if start > 2:
            if code == 4:
                return [wrap(bytes.fromhex("01ab02"), mode).hex(), unchanged], "device-id"
            start = 0
        ids = [start] if code == 4 else list(range(start, 3))
        objects = [b"CommTool", b"Slave", b"1.0"]
        answer = bytes([1, 43, 14, code, 129 if code == 4 else 128 + code, 0, 0, len(ids)])
        answer += b"".join(bytes([i, len(objects[i])]) + objects[i] for i in ids)
        return [wrap(answer, mode).hex(), unchanged], "device-id"
    if op == "broadcast":
        return ["", old[1]], "broadcast"
    return old, ""


def expected(name, case, old):
    if name == "stream":
        return case[2], "complete-frame"
    if name == "master":
        mode, tid, rule = case
        if rule.get("func") == 16 and "wvals" not in rule and rule.get("wval") == 0:
            body = struct.pack(">BBHHBH", rule["unit"], 16, rule["addr"], 1, 2, 0)
            return wrap(body, mode, tid).hex(), "scalar-zero"
        if rule.get("func") == 23 and "rw" in rule:
            rw = rule["rw"]
            body = struct.pack(">BBHHHHBH", rule["unit"], 23, rw["read_addr"], rw["read_qty"],
                               rw["write_addr"], 1, 2, rw["write_vals"][0])
            return wrap(body, mode, tid).hex(), "nested-fc23"
        if rule.get("wvals") == []:
            return "", "empty-write"
        if old:
            raw = bytes.fromhex(old)
            if mode == "tcp":
                body = raw[6:]
            elif mode == "ascii":
                body = bytes.fromhex(raw[1:-2].decode())[:-1]
            else:
                body = raw[:-2]
            if wrap(body, mode, tid) != raw or body[:2] != bytes([rule["unit"], rule["func"]]):
                raise ValueError("Invalid reference request")
    if name == "slave":
        return slave_expected(case, old)
    if name == "reply":
        rule, packet = case
        if rule["mode"] == 3:
            hit = re.search(rule["match"], bytes.fromhex(packet).decode())
            sent = []
            if hit:
                def expand(match):
                    n = int(match[1])
                    return (hit[n] or "") if n <= hit.re.groups else match[0]
                sent.append(re.sub(r"\{([0-9]+)\}", expand, rule["reply"]).encode().hex())
            return [sent, [packet], []], "regex"
    return old, ""


def compare(folder, g):
    errors, intentional = [], []
    for name, items in g.items():
        old, new = (read(folder / f"{v}-{name}.json") for v in ("old", "new"))
        if len(old) != len(new) or len(old) != len(items):
            raise RuntimeError("Missing results: " + name)
        start = len(errors)
        for i, (case, a, b) in enumerate(zip(items, old, new)):
            target, reason = expected(name, case, a)
            if b != target:
                errors.append([name, i, "unexpected result"])
            elif a != b:
                intentional.append([name, i, reason])
            if name in ("script", "sequence") and (b[0] != b[1] or not b[2]):
                errors.append([name, i, "missing status or loopback"])
            if name == "reply" and b[1] != [case[1]]:
                errors.append([name, i, "missing input"])
        print(name, len(items), "failures", len(errors) - start)
    for version in ("old", "new"):
        stream = payloads(folder, version)
        serial = read(folder / (version + "-serial.json"))
        if not stream or serial != [stream, stream]:
            errors.append([version, "serial", "replay failed"])
        print(version, "serial bytes per direction", len(stream) // 2)
    print("expected differences", dict(Counter(row[2] for row in intentional)))
    write(folder / "intentional.json", intentional)
    write(folder / "errors.json", errors)
    return bool(errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--legacy", type=Path, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--seed", type=int, default=35001)
    args = parser.parse_args()
    folder = args.work.resolve()
    folder.mkdir(parents=True, exist_ok=False)
    os.environ.update(COMMTOOL_PYTHON=sys.executable, COMMTOOL_TEST_NO_PORTS="1",
                      COMMTOOL_SIMULATE_SERIAL="1", COMMTOOL_SIMULATE_HARDWARE="1",
                      COMMTOOL_NO_UPDATE="1", QT_QPA_PLATFORM="offscreen")
    g = cases(args.seed)
    write(folder / "cases.json", g)
    env = os.environ.copy()
    legacy(args.legacy.resolve(), folder, g)
    subprocess.run([args.runner.resolve(), folder], check=True, timeout=240, env=env)
    sys.exit(compare(folder, g))


if __name__ == "__main__":
    main()
