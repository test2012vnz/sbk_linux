#!/usr/bin/env python3
"""Check the signed compact MX05 cohort across an eMMC model reboot."""

import argparse
from contextlib import contextmanager
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socketserver
import sqlite3
import struct
import subprocess
import tempfile
from threading import Event, Thread

from check_compact_vmware import DISK_BYTES, REPO, initramfs, ntp_fixture
from check_web_ota_vmware import OTA, Web, expect_unreachable, free_ports, until


CURRENT = "/api/v1/alarms/current"
ACK = "/api/v1/alarms/ack"
HEADERS = {"Content-Type": "application/json"}
BOOT = re.compile(r"\bHORUS_MX05_BOOT ([0-9a-f-]+) ([0-9a-f-]+) ([0-9:]+)$", re.M)
RAM = re.compile(r"\bHORUS_MX05_RAM (\d+) (\d+) (\d+)$", re.M)


class Modbus(socketserver.StreamRequestHandler):
    def handle(self):
        self.connection.settimeout(5)
        try:
            while header := self.rfile.read(7):
                transaction, protocol, length, unit = struct.unpack("!HHHB", header)
                if (protocol, length) != (0, 6) or unit not in (1, 2) or self.rfile.read(5) != b"\x04\x0f\xa0\x00\x02":
                    return
                power_w = 1_250 if unit == 1 else 80_000
                self.wfile.write(struct.pack("!HHHBBBi", transaction, 0, 7, unit, 4, 4, power_w))
        except (OSError, struct.error):
            return


class Control(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/state":
            self.send_error(404)
            return
        state = b"poweroff" if self.server.poweroff.is_set() else b"running"
        self.send_response(200)
        self.send_header("Content-Length", str(len(state)))
        self.end_headers()
        self.wfile.write(state)

    def log_message(self, format, *args):
        pass


class Meter(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True


@contextmanager
def serve(server):
    thread = Thread(target=server.serve_forever)
    with server:
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()


def media(work, control_port):
    tree = work / "sd"
    settings = tree / "mx05"
    settings.mkdir(mode=0o700, parents=True)
    cert = settings / "tls.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
                    "-subj", "/CN=Horus MX05 VMware", "-addext", "subjectAltName=IP:10.0.3.15",
                    "-keyout", settings / "tls.key", "-out", cert],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15)
    accounts = work / "accounts.json"
    users = {account: secrets.token_urlsafe(24) for account in ("admin", "second", "viewer")}
    accounts.write_text(json.dumps(users))
    records = []
    for account, password in users.items():
        salt = secrets.token_bytes(16)
        digest = hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 600000)
        records.append({"id": account, "role": "viewer" if account == "viewer" else "admin",
                        "disabled": False, "salt_hex": salt.hex(), "password_hash_hex": digest.hex()})
    (settings / "users.json").write_text(json.dumps({"schema_version": 1, "users": records}))
    (settings / "control-port").write_text(f"{control_port}\n")
    disk = work / "sd.img"
    subprocess.run(["mke2fs", "-q", "-t", "ext4", "-F", "-d", tree, disk, "8M"], check=True, timeout=15)
    return disk, cert, accounts


def boot_fixture(args, work, ntp):
    fixture = argparse.Namespace(output=work, busybox=args.busybox)
    image = initramfs(fixture, ntp, "web-mx05")
    root = work / "initramfs"
    shutil.copyfile(REPO / "tests/integration/horus_mx05_guest.sh", root / "guest.sh")
    names = ["."] + [str(path.relative_to(root)) for path in sorted(root.rglob("*"))]
    with image.open("wb") as output:
        subprocess.run(["cpio", "--quiet", "--null", "--owner=0:0", "-o", "-H", "newc"], cwd=root,
                       input=("\0".join(names) + "\0").encode(), stdout=output, check=True, timeout=15)
    return image


@contextmanager
def boot(args, image, disk, slot, sd, log):
    lan, wan = free_ports(2)
    root = f"/dev/mmcblk0p{5 if slot == 'A' else 7}"
    cmd = [args.qemu, "-machine", "virt,gic-version=3", "-cpu", "cortex-a57", "-m", "256", "-smp", "4",
           "-nodefaults", "-nographic", "-monitor", "none", "-serial", "stdio", "-no-reboot",
           "-kernel", args.kernel, "-initrd", image,
           "-append", f"console=ttyAMA0 root={root} rootfstype=squashfs ro rdinit=/init "
                      f"sbk.slot={slot} sbk.trial=0 systemd.journald.forward_to_console=1",
           "-drive", f"if=none,id=flash,format=raw,file={disk}",
           "-device", "virtio-blk-device,drive=flash,serial=SBK-HORUS-LAB",
           "-drive", f"if=none,id=fixture,format=raw,readonly=on,file={sd}",
           "-device", "virtio-blk-device,drive=fixture,serial=SBK-HORUS-SD",
           "-netdev", f"user,id=wan,hostfwd=tcp:127.0.0.1:{wan}-:443",
           "-device", "virtio-net-device,netdev=wan,mac=52:54:00:70:00:01",
           "-netdev", f"user,id=lan,net=10.0.3.0/24,host=10.0.3.2,dhcpstart=10.0.3.15,"
                      f"hostfwd=tcp:127.0.0.1:{lan}-10.0.3.15:443",
           "-device", "virtio-net-device,netdev=lan,mac=52:54:00:70:00:02"]
    with log.open("xb") as out, subprocess.Popen(
            cmd, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT) as vm:
        try:
            yield vm, lan, wan
        finally:
            if vm.poll() is None:
                vm.kill()
                vm.wait(timeout=10)


def status(web, check):
    view = {}

    def matches():
        code, body = web.request("GET", CURRENT)
        if code == 200:
            view.update(json.loads(body))
            return check(view)
        return False

    until(matches, 45, "MX05 alarm state")
    return view


def wait_web(vm, web, log):
    def ready():
        if vm.poll() is not None:
            raise RuntimeError(f"QEMU exited with {vm.returncode}, see {log}")
        serial = log.read_text(errors="replace").replace("\r", "")
        if "HORUS_MX05_FIXTURE_FAILED" in serial:
            raise RuntimeError(f"Horus guest fixture failed, see {log}")
        # The listener becomes reachable while the remaining ARM64 services
        # are still starting under TCG. Wait for the guest's sampling window
        # before exercising the password KDF on its bounded worker.
        return BOOT.search(serial) and len(RAM.findall(serial)) >= 10 and web.request("GET", "/")[0] == 200

    until(ready, 160, f"Horus HTTPS readiness in {log}")


def token(view):
    return json.dumps({"manager_epoch": view["manager_epoch"],
                       "rule_id": view["active"]["rule_id"], "occurrence_id": view["active"]["occurrence_id"]})


def stop_clean(vm, control):
    control.poweroff.set()
    if vm.wait(timeout=45) != 0:
        raise RuntimeError("QEMU clean poweroff failed")
    control.poweroff.clear()


def serial_receipt(log):
    text = log.read_text(errors="replace").replace("\r", "")
    boot_id, partuuid, device = BOOT.findall(text)[0]
    samples = [tuple(map(int, row)) for row in RAM.findall(text)]
    if (not samples or any(swap for _, _, swap in samples) or
            re.search(r"Out of memory|oom-kill|Killed process [0-9]+|HORUS_MX05_FIXTURE_FAILED", text, re.I)):
        raise RuntimeError(f"Invalid memory or boot evidence in {log}")
    return {"boot_id": boot_id, "partuuid": partuuid, "device": device, "mem_total_kib": samples[0][0],
            "mem_available_low_kib": min(row[1] for row in samples), "swap_kib": 0, "oom": 0}


def checkpoint(work, disk):
    table = json.loads(subprocess.check_output(["sfdisk", "--json", disk], timeout=10))["partitiontable"]
    part = table["partitions"][7]
    if (table["label"], table["sectorsize"], part["name"], part["start"], part["size"]) != (
            "gpt", 512, "userdata", 0x42000, 0x12000):
        raise ValueError("Unexpected userdata layout")
    with tempfile.TemporaryDirectory(prefix="checkpoint-", dir=work) as folder:
        root = Path(folder)
        partition = root / "userdata.ext4"
        with disk.open("rb") as raw:
            raw.seek(part["start"] * table["sectorsize"])
            data = raw.read(part["size"] * table["sectorsize"])
        partition.write_bytes(data)
        checked = subprocess.run(["e2fsck", "-p", partition], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, timeout=20)
        if checked.returncode not in (0, 1):
            raise RuntimeError(checked.stdout)
        db = root / "alarms.db"
        for suffix in ("", "-journal"):
            subprocess.run(["debugfs", "-R", f"dump /horus-mx05/store/alarms.db{suffix} {db}{suffix}", partition],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True, timeout=10)
        if not db.is_file():
            raise ValueError("MX05 database absent on eMMC")
        with sqlite3.connect(db) as sql:
            assert sql.execute("PRAGMA integrity_check").fetchall() == [("ok",)]
            row = sql.execute("SELECT last_id, ack_actor, ack_mono_ms FROM alarm_state WHERE singleton = 1").fetchone()
        assert row is not None and row[1] == 23 and row[2] > 0, row
        return {"occurrence": row[0], "actor": row[1], "ack_mono_ms": row[2], "partition_uuid": part["uuid"].lower()}


def scenario(args, work, name, image, sd, cert, accounts, control):
    disk = work / f"{name}.img"
    shutil.copyfile(args.emmc, disk)
    selector = subprocess.check_output([args.selector, disk], text=True, timeout=10).strip()
    slot = selector.split()[0]
    assert slot in ("A", "B") and selector.split()[1] == "0", selector
    first_log = args.output / f"{name}-ack.serial.log"
    with serve(Meter(("127.0.0.1", args.meter_port), Modbus)), \
            boot(args, image, disk, slot, sd, first_log) as (vm, lan, wan):
        web = Web(lan, cert, accounts)
        wait_web(vm, web, first_log)
        expect_unreachable(lambda: Web(wan, cert, accounts).request("GET", "/"), "WAN MX05")
        until(lambda: web.login() or True, 45, "Login before ACK")
        raised = status(web, lambda row: row["production_kw"] == 80 and row["active"] is not None)
        old = token(raised)
        assert web.request("POST", ACK, old, headers=HEADERS, origin="https://invalid.example")[0] == 403
        until(lambda: web.login("viewer") or True, 45, "Viewer login")
        assert web.request("POST", ACK, old, headers=HEADERS)[0] == 403
        until(lambda: web.login() or True, 45, "Administrator login")
        code, body = web.request("POST", ACK, old, headers=HEADERS)
        assert code == 200, (code, body)
        ack = status(web, lambda row: row["active"] is not None and row["active"]["acknowledged"])
        print(f"{name}: HTTPS ACK {code}, occurrence {raised['active']['occurrence_id']}", flush=True)
        if name == "cold":
            vm.kill()
            vm.wait(timeout=10)
        else:
            stop_clean(vm, control)
    before = checkpoint(work, disk)
    assert before["occurrence"] == raised["active"]["occurrence_id"]
    second_log = args.output / f"{name}-reboot.serial.log"
    with boot(args, image, disk, slot, sd, second_log) as (vm, lan, _):
        web = Web(lan, cert, accounts)
        wait_web(vm, web, second_log)
        until(lambda: web.login("second") or True, 45, "Login after reboot")
        readback = status(web, lambda row: row["source_state"] == "unavailable" and row["active"] is not None)
        assert readback["manager_epoch"] != ack["manager_epoch"] and readback["active"] == ack["active"]
        assert web.request("POST", ACK, old, headers=HEADERS)[0] == 409
        def duplicate_ack():
            code, payload = web.request("POST", ACK, token(readback), headers=HEADERS)
            if code == 429:
                return False
            assert code == 200 and "already_acknowledged" in json.loads(payload).values(), (code, payload)
            return True

        until(duplicate_ack, 10, "Duplicate ACK after rate limit")
        duplicate = 200
        stop_clean(vm, control)
    after = checkpoint(work, disk)
    assert before == after
    assert subprocess.check_output([args.selector, disk], text=True, timeout=10).strip() == selector
    boot_a, boot_b = serial_receipt(first_log), serial_receipt(second_log)
    assert boot_a["boot_id"] != boot_b["boot_id"]
    assert boot_a["partuuid"] == boot_b["partuuid"] == after["partition_uuid"]
    print(f"{name}: readback after reboot, unchanged occurrence, actor and ACK time", flush=True)
    return {"selector": selector, "ack_http": code, "stale_http": 409, "duplicate_http": duplicate,
            "old_manager_epoch": ack["manager_epoch"], "new_manager_epoch": readback["manager_epoch"],
            "checkpoint": after, "boot": boot_a, "reboot": boot_b}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("emmc", "qemu", "kernel", "busybox", "selector", "output"):
        parser.add_argument("--" + field, required=True, type=Path)
    parser.add_argument("--meter-port", type=int, default=15020)
    parser.add_argument("--scenario", action="append", choices=("clean", "cold"))
    args = parser.parse_args()
    os.umask(0o077)
    args.emmc = args.emmc.resolve(strict=True)
    assert args.emmc.is_file() and args.emmc.stat().st_size == DISK_BYTES
    args.output.mkdir(mode=0o700)
    results = {}
    for name in args.scenario or ("clean", "cold"):
        with tempfile.TemporaryDirectory(prefix=f"mx05-{name}-", dir=args.output) as directory:
            work = Path(directory)
            with serve(ThreadingHTTPServer(("127.0.0.1", 0), Control)) as control, ntp_fixture() as ntp:
                control.poweroff = Event()
                sd, cert, accounts = media(work, control.server_port)
                image = boot_fixture(args, work, ntp)
                # Stop offering Modbus before the second boot. A stored ACK must
                # be visible before any new good sample enters the lifecycle.
                results[name] = scenario(args, work, name, image, sd, cert, accounts, control)
        (args.output / "receipt.json").write_text(json.dumps(results, indent=2) + "\n")


if __name__ == "__main__":
    main()
