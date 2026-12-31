"""Headless, one-operation adapter for the original Bleak and J-Link drivers.

Qt starts this script in isolated mode and supplies only the bundled transport
package. Each active probe owns a separate process, so the driver runs in its
local-thread mode. Driver callbacks may run on the BLE loop or the RTT thread.
"""
import base64
import json
import os
import sys
import threading
import time
from types import SimpleNamespace


class DriverObject:
    """Only the lifetime methods used by the original non-visual drivers."""

    def __init__(self, parent=None):
        pass

    def deleteLater(self):
        pass


class Callback:
    """One driver instance per process and one subscriber per event."""

    def __init__(self, *types):
        self.callback = None

    def connect(self, callback):
        self.callback = callback

    def emit(self, *args):
        if self.callback is not None:
            self.callback(*args)


sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from transport import ble_io, ble_uuid, rtt_io

SIMULATED = os.environ.get("COMMTOOL_SIMULATE_HARDWARE") == "1"
SIM_PROBES = ["920000001", "920000002"]
output_lock = threading.Lock()


def publish(event, **data):
    line = json.dumps(dict(data, event=event), ensure_ascii=False, allow_nan=False)
    with output_lock:
        sys.stdout.write(line + "\n")
        sys.stdout.flush()


def failed(token):
    text = str(token)
    if text == ble_io.ERR_CONNECT:
        text = ble_io.ERR_GONE
    publish("error", reason=rtt_io.ERROR_I18N.get(text, ble_io.ERROR_I18N.get(text, text)))


def advertisement(address, name, rssi, uuids, snapshot):
    snap = snapshot or {}
    raw, rebuilt = ble_uuid.format_raw_hex(snap, uuids)
    maker = [ble_uuid.format_company(cid) + "  " + (ble_uuid.format_hex_spaced(hx) or "-")
             for cid, hx in snap.get("manufacturer") or []]
    service = [(ble_uuid.short_uuid(uid) or uid) + "  " + (ble_uuid.format_hex_spaced(hx) or "-")
               for uid, hx in snap.get("service_data") or []]
    flags = snap.get("flags")
    appearance = snap.get("appearance")
    publish("device", address=address, name=name, rssi=rssi,
            rssiText=ble_uuid.format_rssi_cell(rssi, "-"),
            uid=ble_uuid.format_adv_uuids(uuids), uuids=ble_uuid.format_adv_uuids_full(uuids),
            count=len(ble_uuid.merge_uuid_lists(uuids)),
            manufacturer=maker, mfr=ble_uuid.format_mfr_preview(snap),
            service=service, raw=raw, rebuilt=rebuilt, flags=flags,
            flagKeys=ble_uuid.adv_flag_keys(flags) if flags is not None else [],
            appearance=ble_uuid.appearance_label(appearance) if appearance is not None else "",
            kind=snap.get("advertisement_type") or "", connectable=snap.get("connectable"),
            power=snap.get("tx_power"), extra=ble_uuid.search_blob_for_adv(snap))


def scan():
    scanner = None
    cache = {}

    def update(address, name, rssi, uuids, snapshot):
        old_name, old_rssi, old_ids, old_snap = cache.get(address, ("", None, [], {}))
        snap = ble_uuid.merge_adv_snapshots(old_snap, snapshot)
        data = (ble_uuid.sanitize_ble_name(name) or old_name or ble_uuid.adv_local_name(None, None, snap),
                old_rssi if rssi is None else rssi, ble_uuid.merge_uuid_lists(old_ids, uuids), snap)
        cache[address] = data
        advertisement(address, *data)

    if SIMULATED:
        update("02:00:00:00:00:01", "UART Demo", -53, ["fff0"],
                      dict(connectable=True, tx_power=2, flags=6,
                           manufacturer=[[76, "0102"]], service_data=[["fff0", "AABB"]]))
        update("02:00:00:00:00:01", "", None, [], {})
        update("02:00:00:00:00:02", "Sensor", -90, ["180f"],
               dict(connectable=False, flags=4, manufacturer=[]))
        update("02:00:00:00:00:03", "", -60, [], {})
    else:
        scanner = ble_io.BleScanner()
        scanner.device_found.connect(update)
        scanner.scan_error.connect(failed)
        scanner.start()
    for _ in sys.stdin:
        break
    if scanner is not None:
        scanner.stop()
        ble_io.shutdown_loop()


def catalog(request):
    probes_only = request["action"] == "probes"
    hint = request.get("rtt_dll_path") or ""
    if SIMULATED:
        devices = [
            dict(manufacturer="STMicroelectronics", name="STM32H743ZI", core="Cortex-M7",
                 flash=2097152, ram=1048576),
            dict(manufacturer="Nordic", name="nRF52840_xxAA", core="Cortex-M4", flash=1048576,
                 ram=262144),
        ]
        probes = SIM_PROBES
        path = ""
    else:
        if request.get("validate") and not rtt_io.dll_in_directory(hint):
            failed("rtt_dev_driver_bad")
            return
        rtt_io.set_dll_hint(hint)
        probes = rtt_io.list_probes()
        devices = [] if probes_only else rtt_io.list_devices()
        path = "" if probes_only else (rtt_io.find_jlink_dll() or "")
    publish("catalog", probes=probes, devices=[] if probes_only else devices, path=path)


class VirtualProbe:
    """Exercise the same RTT start, read, short-write, timeout and close paths."""

    def __init__(self, scenario):
        self.scenario = scenario
        self.buffer = bytearray()
        self.serial_number = None

    def open(self, serial_no=None):
        if self.scenario == "busy":
            raise RuntimeError(rtt_io.ERR_BUSY)
        if self.scenario == "hang":
            time.sleep(60)
        if self.scenario == "exit":
            os._exit(3)
        self.serial_number = serial_no or SIM_PROBES[0]

    def exec_command(self, command):
        if self.scenario == "legacy-dll" and command == "InhibitConnectRetries = 1":
            return -1
        return 0

    def set_tif(self, interface):
        assert interface in ("SWD", "JTAG")

    def connect(self, device, speed, verbose):
        assert device and 5 <= speed <= 50000

    def rtt_start(self, address):
        pass

    def rtt_read(self, channel, size):
        if self.scenario == "wait":
            raise RuntimeError(rtt_io.ERR_NO_RTT)
        data = self.buffer[:size]
        del self.buffer[:size]
        return data

    def rtt_write(self, channel, data):
        if self.scenario == "drop":
            os._exit(4)
        if self.scenario == "receive":
            self.buffer.extend(b"up")
            raise RuntimeError("down buffer unavailable")
        self.buffer.extend(data[:127])
        return min(127, len(data))

    def rtt_get_num_down_buffers(self):
        return 0 if self.scenario == "receive" else 1

    def rtt_stop(self):
        pass

    def close(self):
        if self.scenario == "slow-close":
            time.sleep(.3)


class VirtualGatt:
    """20-byte MTU payload and notifications through BleConn's asynchronous loop."""

    mtu_size = 23

    def __init__(self, address, disconnected_callback, scenario):
        self.drop = disconnected_callback
        self.scenario = scenario
        self.services = [SimpleNamespace(uuid="fff0", characteristics=[
            SimpleNamespace(uuid="fff2", properties=["write", "write-without-response"],
                            max_write_without_response_size=20),
            SimpleNamespace(uuid="fff1", properties=["notify"]),
        ])]

    async def connect(self, timeout):
        if self.scenario == "off":
            raise RuntimeError("Bluetooth is turned off")

    async def start_notify(self, char, callback):
        self.notify = callback

    async def write_gatt_char(self, char, data, response):
        assert len(data) <= 20
        if self.scenario == "drop":
            self.drop(self)
        else:
            self.notify(char, data)

    async def stop_notify(self, char):
        pass

    async def disconnect(self):
        pass


class AttachOnlyRtt(rtt_io.RttConn):
    """Prevent the DLL from falling back to connect-under-reset."""

    def _open_probe(self, jlink, pylink_mod):
        super()._open_probe(jlink, pylink_mod)
        try:
            result = jlink.exec_command("InhibitConnectRetries = 1")
        except Exception as exc:
            raise RuntimeError("rtt_err_attach_only") from exc
        if result != 0:
            raise RuntimeError("rtt_err_attach_only")


def make_rtt(fields, scenario):
    address = rtt_io.parse_address_spec(fields.get("rtt_address"))
    speed = rtt_io.parse_speed(fields.get("rtt_speed"))
    channel = rtt_io.normalize_channel(fields.get("rtt_channel", 0))
    if address is None:
        raise ValueError("rtt_err_bad_address")
    if speed is None:
        raise ValueError("rtt_err_bad_speed")
    if channel is None:
        raise ValueError("rtt_err_bad_channel")
    if not (fields.get("rtt_device") or "").strip():
        raise ValueError("rtt_err_no_device")
    reset = str(fields.get("rtt_reset", False)).strip().lower() in ("true", "1", "yes")
    connection_type = rtt_io.RttConn if reset else AttachOnlyRtt
    conn = connection_type(fields["rtt_device"], speed, fields.get("rtt_interface", "SWD"),
                          address[0], channel, serial_no=fields.get("rtt_probe"),
                          reset_on_open=reset, search_size=address[1])
    rtt_io.set_dll_hint(fields.get("rtt_dll_path") or "")
    rtt_io._LAST_SUCCESSFUL_PROBE = fields.get("previous") or ""
    if SIMULATED:
        conn.pylink_module = SimpleNamespace()
        conn.jlink_factory = lambda: VirtualProbe(scenario)
        rtt_io.RTT_HINT_S = .04
    else:
        # The Qt parent already isolates this driver, so avoid a second process.
        conn.pylink_module = rtt_io._import_pylink()
    conn.notice_occurred.connect(
        lambda token: publish("notice", reason=rtt_io.NOTICE_I18N.get(token, token)))
    return conn


def make_ble(fields, scenario):
    address = fields.get("ble_address") or ""
    if not ble_uuid.is_valid_address(address):
        raise ValueError("ble_err_no_address")
    uuids = [fields.get("ble_" + name + "_uuid") or "" for name in ("service", "write", "notify")]
    if any(not ble_uuid.normalize_uuid(value) for value in uuids[1:]) or (uuids[0] and not ble_uuid.normalize_uuid(uuids[0])):
        raise ValueError("ble_err_bad_uuid")
    conn = ble_io.BleConn(address, *uuids, write_mode=fields.get("ble_write_mode", "auto"))
    if SIMULATED:
        ble_io._allow_non_windows = True
        conn.client_factory = lambda *args, **kw: VirtualGatt(*args, scenario=scenario, **kw)
    return conn


def run_link(fields):
    is_rtt = fields.get("net_proto") == "RTT"
    scenario = os.environ.get("COMMTOOL_HARDWARE_CASE", "") if SIMULATED else ""
    conn = make_rtt(fields, scenario) if is_rtt else make_ble(fields, scenario)
    acknowledgements = threading.Event()
    accepted = 0

    def acknowledge():
        sent = 0
        while not acknowledgements.wait(.01):
            submitted = accepted
            if sent < submitted:
                with conn._lock:
                    pending = conn._queued
                count = submitted - pending
                if count > sent:
                    publish("ack", bytes=count - sent)
                    sent = count

    def state(opened):
        if opened:
            if is_rtt:
                publish("open", endpoint=conn.device, probe=conn.probe_serial,
                        control_block_seen=conn.control_block_seen)
            else:
                publish("open", endpoint=conn.address, mtu=conn.mtu)

    conn.data_received.connect(lambda data: publish("rx", data=base64.b64encode(data).decode("ascii")))
    conn.error_occurred.connect(failed)
    conn.state_changed.connect(state)
    if is_rtt:
        conn.control_block_found.connect(lambda: publish("rtt_ready"))
    if not conn.open():
        return
    reporter = threading.Thread(target=acknowledge, daemon=True)
    reporter.start()
    try:
        for line in sys.stdin:
            data = base64.b64decode(line.strip(), validate=True)
            if conn.send(data) != len(data):
                failed("net_send_failed")
                break
            accepted += len(data)
    finally:
        acknowledgements.set()
        conn.close()
        reporter.join(.2)
        if is_rtt:
            thread = conn._thread
            if thread is not None:
                thread.join(2)
        else:
            ble_io.shutdown_loop()


def main():
    request = json.loads(sys.stdin.readline())
    if not SIMULATED and os.environ.get("COMMTOOL_TEST_NO_PORTS") == "1":
        raise RuntimeError("Hardware access disabled")
    action = request.get("action")
    if action == "scan":
        scan()
    elif action in ("catalog", "probes"):
        catalog(request)
    elif action == "open":
        run_link(request)
    else:
        raise ValueError("Unknown hardware operation")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        failed(str(exc) or type(exc).__name__)
