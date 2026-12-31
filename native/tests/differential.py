"""Offline comparison against a trusted CommTool 2 checkout (PyQt5 installed).

Build differential_runner, put Qt 6 on PATH and run
python -B native/tests/differential.py --legacy <checkout> --runner <exe> --work <new-dir>
Only synthetic files, Virtual and pySerial loop:// are used.
"""
import argparse
import itertools
import json
import os
from pathlib import Path
import random
import subprocess
import sys
import time

CODECS = ["auto", "utf-8", "gb2312", "gbk", "gb18030", "big5", "ascii", "latin-1"]
KEYS = "net_proto send_text tx_hex encoding checksum_idx append_newline append_nl_mode wrap rx_hex numview numview_type max_lines packet_timeout period_ms ser_baud".split()


def write(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def generate(seed):
    rng = random.Random(seed)
    wire = []
    for codec, nl, cs in itertools.product(CODECS, range(4), range(10)):
        for raw in ("", "OK\r\n", "a\0b", "串口測試", "€￥·—～", "é®ÿΩあ", "🙂𠀀",
                    "".join(chr(rng.randrange(32, 0xd800)) for _ in range(23))):
            wire.append([raw, False, nl, cs, codec])
    for i in range(4096):
        raw = rng.randbytes(rng.choice([1, 2, 3, 7, 16, 32, 63]))
        sep = rng.choice([" ", "\r\n", ",", ":", "-", ";", "\t", "/*注*/", "//x\n", "#x\n", ""])
        text = sep.join(rng.choice(["", "0x", "0X"]) + f"{b:02X}" for b in raw)
        pos = rng.randrange(len(text) + 1)
        bad = rng.choice(["", "", "", "G", "F", "/*", " ", "\v", "　", "\0", "#"])
        wire.append([text[:pos] + bad + text[pos:], True, i % 4, (i // 4) % 10, "auto"])
    for size in (255, 256, 4095, 4096, 65536):
        wire.append([rng.randbytes(size).hex(), True, 0, 5, "auto"])

    cases = []
    edge = [-1, 0, 1, 2, 9, 10, 2.75, 4294967297, "", " 2 ", "bad", "1.0", None]
    for i in range(48):
        valid = i < 20
        number = lambda x: x if valid else rng.choice(edge)
        flag = lambda: rng.choice([True, False] if valid else [True, False, "true", "false", "0", "1"])
        cases.append(dict(net_proto="Virtual", send_text="41 42" if i % 2 else f"测试{i}🙂",
                          tx_hex=bool(i % 2), encoding=CODECS[(i // 2) % len(CODECS)],
                          checksum_idx=number(i % 10), append_newline=flag(), append_nl_mode=number(i % 3),
                          wrap=flag(), rx_hex=flag(), numview=flag(), numview_type=number(i % 4),
                          max_lines=number(5000), packet_timeout=number(25),
                          period_ms=str(number(500)), ser_baud=str(number(115200))))
    # Include every non-surrogate BMP character, without changing the seeded cases above.
    bmp = "".join(chr(i) for i in range(65536) if i < 0xd800 or i >= 0xe000)
    for codec in CODECS[2:6]:
        for start in range(0, len(bmp), 512):
            wire.append([bmp[start:start + 512], False, 0, 0, codec])
    return dict(seed=seed, wire=wire, profiles=cases, keys=KEYS,
                tabs=[[i % 3, rng.randbytes(i % 31 + 1).hex()] for i in range(180)])


def edge_cases(seed):
    """Rotate drop ownership and verify explicit off values independently of v2."""
    cases = generate(seed)
    cases["wire"] = [["00 ff 01", True, 1, 5, "auto"], ["测🙂", False, 2, 3, "gb2312"],
                     ["#", True, 0, 0, "auto"]]
    cases["tabs"] = [[(i + n // 30) % 3, text] for n, (i, text) in enumerate(cases["tabs"])]
    base = dict(net_proto="Virtual", send_text="41 42", encoding="utf-8", tx_hex=False,
                append_newline=False, checksum_idx=0, wrap=True, rx_hex=False, numview=False,
                numview_type=0, append_nl_mode=0, period_ms="200", ser_baud="115200",
                max_lines="1000", packet_timeout="20")
    cases["profiles"] = [dict(base, **{key: "off"})
                         for key in ("tx_hex", "append_newline", "numview", "rx_hex", "wrap")]
    return cases


def serial_replay(app, stream):
    import serial
    # The original driver calls serial.Serial directly. Replace only the
    # constructor, keep SerialConn's real writer, reader thread and signals.
    from transport.serial_io import SerialConn
    from unittest.mock import patch

    def loop_only(port, **options):
        if port != "loop://":
            raise RuntimeError("Unexpected serial endpoint")
        return serial.serial_for_url("loop://", **options)

    received = bytearray()
    link = SerialConn("loop://", 115200, 8, "N", 1)
    link.data_received.connect(received.extend)
    with patch.object(serial, "Serial", loop_only):
        try:
            if not link.open():
                raise RuntimeError("loop:// failed")
            for start in range(0, len(stream), 1024):
                block = stream[start:start + 1024]
                if link.send(block) != len(block):
                    raise RuntimeError("short serial write")
                app.processEvents()
            end = time.monotonic() + 20
            while len(received) < len(stream) and time.monotonic() < end:
                app.processEvents()
                time.sleep(.002)
        finally:
            link.close()
    if not stream or received != stream:
        raise RuntimeError("serial loop mismatch")
    return [stream.hex(), received.hex()]


def legacy_run(root, folder, phase):
    os.environ.pop("QT_PLUGIN_PATH", None)
    sys.path.insert(0, str(root / "src"))
    try:
        import certifi
    except ImportError:
        from pip._vendor import certifi
        sys.modules["certifi"] = certifi
    import serial
    from PyQt5.QtCore import QCoreApplication, QEvent
    from PyQt5.QtWidgets import QApplication, QFileDialog
    from main_window import CommTool, PortScannerThread, RttCatalog

    def forbidden(*args, **kwargs):
        raise RuntimeError("Physical serial disabled")

    serial.Serial.open = forbidden
    app = QApplication([])
    for method in ("_setup_tray", "_auto_update_check", "refresh_ports", "toast", "_info_dlg"):
        setattr(CommTool, method, lambda *args, **kwargs: None)
    for scanner in (PortScannerThread, RttCatalog):
        scanner.start = lambda *args, **kwargs: None

    def window(label):
        path = str(folder / f"old-{label}.ini")
        CommTool._settings_file = staticmethod(lambda profile="": path)
        return CommTool("")

    def destroy(w):
        w._shutdown()
        w.deleteLater()
        app.processEvents()
        QCoreApplication.sendPostedEvents(None, QEvent.DeferredDelete)

    def connect(w):
        w.cb_proto.setCurrentText("Virtual")
        w._update_net_fields()
        w.sw_vconn_loop.setChecked(True, animate=False)
        assert w.cb_proto.currentText() == "Virtual"
        w.open_conn()
        assert w.conn and w.conn.is_open

    def transmit(w, fn, after=None):
        conn = w.conn
        conn.tx_log.clear()
        rx = []
        conn.data_received.connect(rx.append)
        fn()
        if after:
            after()
        app.processEvents()
        conn.data_received.disconnect(rx.append)
        assert conn.tx_log == rx and len(rx) <= 1
        return [b"".join(conn.tx_log).hex(), b"".join(rx).hex()]

    tests = read(folder / "cases.json")
    if phase == "save":
        w = window("wire")
        connect(w)
        wire = []
        for raw, hex_mode, nl, cs, codec in tests["wire"]:
            wire.append(transmit(w, lambda: w._send_text(raw, hex_mode, nl, cs,
                                 encoding=codec, notify_ui=False)))
        write(folder / "old-wire.json", wire)
        destroy(w)

        stream = bytes.fromhex("".join(tx for tx, rx in wire))
        write(folder / "old-serial.json", serial_replay(app, stream))

        w = window("tabs")
        sessions = []
        for i in range(3):
            if i:
                w.add_session(activate=True)
            connect(w)
            sessions.append(w.active_session())
        records = []
        for j, (i, text) in enumerate(tests["tabs"]):
            w.switch_session(sessions[i].id)
            assert w.active_session() is sessions[i]
            if j % 30 == 0:
                assert w.conn.simulate_link_drop()
                app.processEvents()
                w.switch_session(sessions[(i + 1) % 3].id)
                end = time.monotonic() + 4
                while not (sessions[i].conn and sessions[i].conn.is_open):
                    if time.monotonic() > end:
                        raise RuntimeError("retry timeout")
                    app.processEvents()
                    time.sleep(.005)
                w.switch_session(sessions[i].id)
            before = [s.rx_bytes for s in sessions]
            pair = transmit(w, lambda: w._send_text(text, True, 0, 0),
                            lambda: w.switch_session(sessions[(i + 1) % 3].id))
            app.processEvents()
            records.append([pair, [s.rx_bytes - b for s, b in zip(sessions, before)]])
        write(folder / "old-tabs.json", records)
        destroy(w)

    records = []
    for i, values in enumerate(tests["profiles"]):
        w = window(i)
        if phase == "save":
            src = folder / f"in-{i}.json"
            QFileDialog.getOpenFileName = staticmethod(lambda *a: (str(src), ""))
            w.import_config()
        dst = folder / f"old-{phase}-{i}.json"
        QFileDialog.getSaveFileName = staticmethod(lambda *a: (str(dst), ""))
        w.export_config()
        state = read(dst)["settings"]
        assert not w.conn and not w.rx_bytes and not w.tx_bytes
        connect(w)
        conn = w.conn
        QFileDialog.getOpenFileName = QFileDialog.getSaveFileName = staticmethod(lambda *a: ("", ""))
        w.import_config()
        w.export_config()
        assert w.conn is conn and conn.is_open and w.txt_send.toPlainText() == values["send_text"], i
        pair = transmit(w, w._on_send_clicked)
        assert pair[0], i
        records.append([pair, {k: state.get(k) for k in KEYS}])
        w.close_conn()
        destroy(w)
    write(folder / f"old-{phase}.json", records)


def compare(folder):
    cases = read(folder / "cases.json")
    errors = []
    for group in ("wire", "serial", "tabs", "save", "restore"):
        old, new = (read(folder / f"{v}-{group}.json") for v in ("old", "new"))
        expected = 2 if group == "serial" else len(cases.get(group, cases["profiles"]))
        if len(old) != expected or len(new) != expected:
            raise RuntimeError(f"{group} missing records, expected {expected}, got {len(old)} and {len(new)}")
        if group == "serial":
            print("serial bytes per direction", len(old[0]) // 2)
        if group == "wire":
            print("accepted", sum(bool(tx) for tx, rx in old), "rejected", sum(not tx for tx, rx in old))
        if group == "tabs":
            for (owner, text), (pair, counts) in zip(cases["tabs"], new):
                expected_counts = [0, 0, 0]
                expected_counts[owner] = len(text) // 2
                if pair != [text, text] or counts != expected_counts:
                    raise RuntimeError("Lost or misdirected tab traffic")
        if group in ("save", "restore"):
            for options, (pair, state) in zip(cases["profiles"], new):
                for key in options:
                    if options[key] == "off" and (state.get(key) is not False or pair != ["3431203432"] * 2):
                        raise RuntimeError("Unsafe setting on " + group + ": " + key)
        diffs = [dict(group=group, index=i, old=a, new=b)
                 for i, (a, b) in enumerate(zip(old, new)) if a != b]
        print(group, expected, "different", len(diffs))
        errors.extend(diffs)
    write(folder / "differences.json", errors)
    return bool(errors)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--legacy", type=Path, required=True)
    parser.add_argument("--runner", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--seed", type=int, default=34001)
    parser.add_argument("--edges", action="store_true", help="rotate reconnects and check explicit off switches")
    parser.add_argument("--phase", choices=["all", "save", "restore"], default="all")
    args = parser.parse_args()
    if not __debug__:
        parser.error("Run without -O to enable reference checks")
    folder = args.work.resolve()
    os.environ.update(QT_QPA_PLATFORM="offscreen", COMMTOOL_TEST_NO_PORTS="1",
                      COMMTOOL_NO_UPDATE="1", COMMTOOL_SIMULATE_HARDWARE="1",
                      COMMTOOL_SIMULATE_SERIAL="1")
    os.environ["COMMTOOL_PYTHON"] = sys.executable
    if args.phase != "all":
        legacy_run(args.legacy.resolve(), folder, args.phase)
        return
    folder.mkdir(parents=True, exist_ok=False)
    cases = edge_cases(args.seed) if args.edges else generate(args.seed)
    write(folder / "cases.json", cases)
    for i, profile in enumerate(cases["profiles"]):
        write(folder / f"in-{i}.json", {"settings": profile})
    for phase in ("save", "restore"):
        with subprocess.Popen([sys.executable, "-B", __file__, *sys.argv[1:], "--phase", phase]) as old:
            try:
                subprocess.run([args.runner.resolve(), folder, phase], check=True, timeout=300)
                if old.wait(timeout=300):
                    raise RuntimeError("Reference failed: " + phase)
            finally:
                if old.poll() is None:
                    old.kill()
    sys.exit(compare(folder))


if __name__ == "__main__":
    main()
