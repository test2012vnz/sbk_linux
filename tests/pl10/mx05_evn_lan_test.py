"""Production Runtime reads Modbus registers and serves MX05 over a separate LAN peer."""

from contextlib import closing, contextmanager
import ctypes
import json
import os
from pathlib import Path
import shutil
import socketserver
import sqlite3
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
from urllib.error import URLError
from urllib.request import urlopen

from https_lan_test import link_pair, net_id, network
from mx05_production_launcher_test import OWNER, OWNER_BINARY, alarm_flow, provision_mx05
from mx05_web_test import ACK, CURRENT, current
from p3_production_launcher_process import MANAGER_BINARY, PROVISIONER, RUNTIME_BINARY, SUPERVISOR, rejected, write_json
from p3_production_ports_test import setup_links
from p3_split_uid_test import IPC_GROUP, SplitGateway


LAN = "192.0.2.1"
PEER = "192.0.2.2"
CLONE_NEWNET = 0x40000000


@contextmanager
def enter_network(pid):
    kernel = ctypes.CDLL(None, use_errno=True)
    with open("/proc/thread-self/ns/net", "rb") as previous, open(f"/proc/{pid}/ns/net", "rb") as target:
        if kernel.setns(target.fileno(), CLONE_NEWNET) != 0:
            raise OSError(ctypes.get_errno(), "enter LAN client network")
        try:
            yield
        finally:
            if kernel.setns(previous.fileno(), CLONE_NEWNET) != 0:
                raise OSError(ctypes.get_errno(), "restore server network")


class LanClient(SplitGateway):
    def request(self, *args, **kwargs):
        with enter_network(self.peer_pid):
            return super().request(*args, **kwargs)


class InverterRequest(socketserver.StreamRequestHandler):
    def handle(self):
        self.request.settimeout(3)
        try:
            while header := self.rfile.read(7):
                assert len(header) == 7
                transaction, protocol, length, unit = struct.unpack(">HHHB", header)
                assert (protocol, length, unit) == (0, 6, 1)
                function, address, count = struct.unpack(">BHH", self.rfile.read(5))
                assert function == 4
                if self.server.unavailable.is_set():
                    pdu = bytes((function | 0x80, 4))
                else:
                    assert (address, count) == (5002, 43)
                    self.server.power_read.set()
                    watts = 80_000 if self.server.high.is_set() else 65_000
                    words = [0] * count
                    words[28:30] = [watts >> 16, watts & 0xffff]
                    pdu = bytes((function, 2 * count)) + struct.pack(f">{count}H", *words)
                self.wfile.write(struct.pack(">HHHB", transaction, 0, len(pdu) + 1, unit) + pdu)
        except (TimeoutError, ConnectionError):
            return


@contextmanager
def inverter(pid):
    with enter_network(pid):
        device = socketserver.ThreadingTCPServer((PEER, 0), InverterRequest)
    with device:
        device.high, device.power_read, device.unavailable = (threading.Event() for _ in range(3))
        worker = threading.Thread(target=device.serve_forever)
        worker.start()
        try:
            yield device
        finally:
            device.shutdown()
            worker.join(timeout=4)


def desired_polling(directory, source, port):
    profile = json.loads((source / "configs/device-profiles/sungrow-sg33cx-v1.json").read_text())
    del profile["identity"]  # The TCP v3 profile has its own register layout contract.
    write_json(directory / "inverter.json", profile | {"schema_version": 3, "variant": "mx05-tcp-vmware",
                                                     "protocol": "modbus_tcp", "word_order": "msw_first", "invalid": "none"})
    (directory / "inverter.json").chmod(0o644)
    identity = {"id": profile["profile_id"], "revision": profile["profile_revision"]}
    write_json(directory / "catalog.json", {"schema_version": 1, "profiles": [identity | {
        "path": str(directory / "inverter.json")}]})
    write_json(directory / "desired.json", {"schema_version": 1, "poll_interval_ms": 200,
        "max_age_ms": 800, "max_skew_ms": 400, "tcp_endpoints": [{"id": "inverter", "address": PEER, "port": port}],
        "devices": [{"id": 1, "role": "pv", "profile": identity, "transport": "tcp", "endpoint": "inverter",
                     "unit": 1, "power_point": "ac.active_power.total", "inverted": False}]})
    for filename in ("catalog.json", "desired.json"):
        path = directory / filename
        os.chown(path, 0, IPC_GROUP)
        path.chmod(0o640)


def lan_checks(gateway):
    with enter_network(gateway.peer_pid):
        try:
            urlopen(gateway.origin + "/web.html", context=ssl.create_default_context(), timeout=3)
        except URLError as error:
            assert isinstance(error.reason, ssl.SSLCertVerificationError)
        else:
            raise AssertionError("HTTPS accepted an unknown CA")
    assert gateway.request(CURRENT)[0] == 401
    operator = gateway.login("operator")
    assert gateway.request(ACK, "POST", operator, {}, {"Origin": "https://192.0.2.99"})[0] == 403
    print(json.dumps({"case": "lan_tls", "address": LAN, "untrusted_ca": "rejected", "wrong_origin": 403}), flush=True)


def main(install, lab, source):
    if os.geteuid() != 0 or os.environ.get("P3_LAUNCHER_TEST") != "1" or not install.is_dir():
        return 77
    os.umask(0o022)
    setup_links()
    with tempfile.TemporaryDirectory(prefix="mx05-evn-", dir="/run") as directory, network() as (peer, enter):
        assert net_id(f"/proc/{peer}/ns/net") != net_id()
        link_pair("mx05peer", PEER, "mx05lan", LAN, peer, enter)
        root = Path(directory)
        root.chmod(0o755)
        target = root / "install"
        for relative in (SUPERVISOR, PROVISIONER, MANAGER_BINARY, RUNTIME_BINARY, OWNER_BINARY):
            output = target / relative
            output.parent.mkdir(parents=True, exist_ok=True, mode=0o755)
            shutil.copyfile(install / relative, output)
            output.chmod(0o755)
        with inverter(peer) as device, tempfile.TemporaryFile() as log:
            gateway, launch, status, database, config = provision_mx05(root, source, target, lab, native=True,
                gateway_type=LanClient, lan=(LAN, "mx05lan"))
            gateway.peer_pid = peer
            desired_polling(config, source, device.server_address[1])
            peer_key = config.parent / "runtime/keys/mx05.public"
            original = peer_key.read_bytes()
            peer_key.write_bytes(b"0" * 40)
            rejected(launch)
            peer_key.write_bytes(original)
            assert not status.exists()

            subprocess.run(["mount", "-t", "tmpfs", "-o", f"size=2m,mode=0700,uid={OWNER},gid={OWNER}", "tmpfs",
                            database.parent], check=True, timeout=5)
            try:
                process = subprocess.Popen(launch, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
                try:
                    before = alarm_flow(process, status, gateway, database, device.high)
                    lan_checks(gateway)
                    assert device.power_read.is_set()
                    reader = gateway.login("reader")
                    active = current(gateway, reader, lambda row: row["production_kw"] == 80)["active"]
                    device.unavailable.set()
                    missing = current(gateway, reader, lambda row: row["source_state"] == "unavailable")
                    assert missing["production_kw"] is None and missing["active"] == active and active["acknowledged"]
                    device.unavailable.clear()
                    restored = current(gateway, reader, lambda row: row["production_kw"] == 80)
                    assert restored["source_state"] == "good" and restored["active"] == active
                    print(json.dumps({"case": "evn_source_recovery", "missing": None, "restored_kw": 80,
                                      "kept_ack": True}), flush=True)
                finally:
                    process.terminate()
                    try:
                        assert process.wait(timeout=15) == 0
                    finally:
                        log.seek(0)
                        print(log.read().decode(), end="", flush=True)
                with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as query:
                    assert query.execute("PRAGMA integrity_check").fetchone() == ("ok",)
                    assert query.execute("SELECT last_id, ack_actor, ack_mono_ms FROM alarm_state").fetchone() == before
                print(json.dumps({"case": "modbus_evn_ack", "power_registers": True,
                                  "occurrence": before[0], "actor": before[1], "ack_mono_ms": before[2],
                                  "sqlite_integrity": "ok"}), flush=True)
            finally:
                subprocess.run(["umount", database.parent], check=True, timeout=5)
    print("MX05_PRODUCTION_EVN_LAN_PASS", flush=True)
    return 0


if __name__ == "__main__":
    arguments = list(map(Path, sys.argv[1:]))
    if len(arguments) == 2:
        arguments.insert(0, Path(os.environ.get("P3_LAUNCHER_INSTALL", "/nonexistent")))
    sys.exit(main(*arguments))
