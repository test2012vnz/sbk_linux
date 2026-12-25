#!/usr/bin/env python3
"""Drive the Horus Web OTA endpoints over LAN HTTPS in isolated VMware guests."""

import argparse
from contextlib import ExitStack
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import shutil
import socket
import ssl
import subprocess
import time
from urllib.parse import urlsplit
import uuid

from check_compact_vmware import DISK_BYTES, initramfs, ntp_fixture


LAN = "10.0.3.15"
ORIGIN = f"https://{LAN}"
OTA = "/api/v1/ota/"
SESSION = "/api/v1/auth/session"
SCENARIOS = {
    "confirm": (("web-install", "A 0 1 0"), ("web-trial", "B 1 1 1"), ("web-confirmed", "B 0 2 0")),
    "rollback": (("web-rollback-install", "A 0 1 0"), ("web-rollback-trial-1", "B 1 1 1"),
                 ("web-rollback-trial-2", "B 1 1 0"), ("web-rolled-back", "A 0 1 0")),
}


class Https(http.client.HTTPSConnection):
    def connect(self):
        self.sock = self._context.wrap_socket(socket.create_connection(("127.0.0.1", self.port), self.timeout),
                                             server_hostname=LAN)


class Web:
    def __init__(self, port, certificate, account_file):
        self.context = ssl.create_default_context(cafile=str(certificate))
        self.port = port
        self.accounts = json.loads(account_file.read_bytes())
        self.cookie = ""

    def request(self, method, path, body=None, *, origin=ORIGIN, headers=None):
        connection = Https(LAN, self.port, context=self.context, timeout=15)
        fields = {"Host": LAN, "Cookie": self.cookie, **(headers or {})}
        if origin is not None:
            fields["Origin"] = origin
        try:
            connection.request(method, path, body=body, headers=fields)
            response = connection.getresponse()
            payload = response.read(32769)
            if response.getheader("Set-Cookie"):
                cookie = response.getheader("Set-Cookie")
                assert all(attribute.lower() in cookie.lower() for attribute in ("Secure", "HttpOnly", "SameSite=Strict"))
                self.cookie = cookie.split(";", 1)[0]
            return response.status, payload
        finally:
            connection.close()

    def login(self, user="admin"):
        self.cookie = ""
        body = json.dumps({"username": user, "password": self.accounts[user]})
        for attempt in range(5):
            reply = self.request("POST", SESSION, body, headers={"Content-Type": "application/json"})
            if reply[0] == 200:
                break
            assert attempt < 4 and reply[0] in (429, 503, 504), reply
            time.sleep(2)
        assert self.cookie.startswith("__Host-sbk_session=")

    def upload(self, job, data, *, origin=ORIGIN, digest=None):
        return self.request("POST", OTA + "upload", data, origin=origin,
            headers={"Content-Type": "application/octet-stream", "X-OTA-Job": job,
                     "X-OTA-SHA256": digest or hashlib.sha256(data).hexdigest()})

    def status(self, job):
        status, body = self.request("GET", OTA + "status", origin=None, headers={"X-OTA-Job": job})
        payload = json.loads(body)
        return status, payload.get("state", payload.get("error"))

    def wait(self, job, expected, seconds=55):
        return until(lambda: self.status(job) == (200, expected), seconds, expected)


def until(check, seconds, label):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            if check():
                return True
        except (OSError, http.client.HTTPException):
            pass
        time.sleep(0.75)
    raise TimeoutError(label)


def free_ports(count):
    with ExitStack() as sockets:
        ports = []
        for _ in range(count):
            probe = sockets.enter_context(socket.socket())
            probe.bind(("127.0.0.1", 0))
            ports.append(probe.getsockname()[1])
        return ports


def wait_shutdown(vm, log, seconds, *, allow_install_failure=False):
    deadline = time.monotonic() + seconds
    while vm.poll() is None:
        if not allow_install_failure and re.search(rb'"state":\s*"install_failed"', log.read_bytes()):
            raise RuntimeError(f"Install stopped, see {log}")
        if time.monotonic() >= deadline:
            raise TimeoutError(f"Guest shutdown, see {log}")
        time.sleep(1)
    assert vm.returncode == 0


def expect_unreachable(request, label):
    try:
        request()
    except (ConnectionError, TimeoutError, ssl.SSLEOFError, http.client.RemoteDisconnected):
        return
    raise AssertionError(f"Web reached through {label}")


def plain_request(port, method="GET", path="/", *, host=LAN, length=None):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    headers = {"Host": host}
    if length is not None:
        headers["Content-Length"] = str(length)
    try:
        # When a body length is supplied, only send headers to verify the server responds early.
        connection.request(method, path, headers=headers)
        reply = connection.getresponse()
        assert not reply.getheader("Set-Cookie") and reply.read(1) == b""
        return reply.status, reply.getheader("Location")
    finally:
        connection.close()


def check_redirect(web, lan_port, wan_port):
    status, location = plain_request(lan_port)
    assert status == 302 and location == ORIGIN + "/"
    assert plain_request(lan_port, "HEAD") == (302, location)
    assert plain_request(lan_port, path=OTA + "status?test=1", host="elsewhere.invalid") == (302, location)
    assert plain_request(lan_port, "GET", length=16) == (400, None)
    for route in (SESSION, OTA + "upload", OTA + "install"):
        assert plain_request(lan_port, "POST", route, length=32768) == (405, None)
    expect_unreachable(lambda: plain_request(wan_port), "WAN TCP 80")
    assert web.request("GET", urlsplit(location).path)[0] == 200
    print(f"WEB_HTTP_REDIRECT lan=80 destination={location} get=302 head=302 body=400 post=405 wan_denied=yes", flush=True)


def negative(client, wan, legacy, bundle, wrong_layout):
    assert client.upload(uuid.uuid4().hex, b"test")[0] == 401
    client.login("viewer")
    assert client.upload(uuid.uuid4().hex, b"test")[0] == 403
    assert client.request("POST", OTA + "install", headers={"X-OTA-Job": uuid.uuid4().hex})[0] == 403
    client.login()
    assert client.upload(uuid.uuid4().hex, b"test", origin="https://elsewhere.invalid")[0] == 403
    assert client.request("POST", OTA + "install", origin="https://elsewhere.invalid",
                          headers={"X-OTA-Job": uuid.uuid4().hex})[0] == 403
    expect_unreachable(lambda: wan.request("GET", "/"), "WAN TCP 443")
    expect_unreachable(lambda: legacy.request("GET", "/"), "LAN TCP 8443")
    print("WEB_HTTPS_PORT lan=443 wan_denied=yes old_8443_denied=yes no_port_origin=yes", flush=True)
    time.sleep(2)
    assert client.upload(uuid.uuid4().hex, b"test", digest="f" * 64)[0] == 422

    interrupted = uuid.uuid4().hex
    with socket.create_connection(("127.0.0.1", client.port), timeout=5) as transport:
        with client.context.wrap_socket(transport, server_hostname=LAN) as tls:
            headers = (f"POST {OTA}upload HTTP/1.1\r\nHost: {LAN}\r\nOrigin: {ORIGIN}\r\n"
                       f"Cookie: {client.cookie}\r\nContent-Type: application/octet-stream\r\n"
                       f"X-OTA-Job: {interrupted}\r\nX-OTA-SHA256: {hashlib.sha256(bundle).hexdigest()}\r\n"
                       f"Content-Length: {len(bundle)}\r\n\r\n")
            tls.sendall(headers.encode() + bundle[:8192])
    time.sleep(6)
    assert client.status(interrupted) == (404, "missing")
    for payload in (b"unsigned RAUC fixture", wrong_layout):
        job = uuid.uuid4().hex
        assert client.upload(job, payload)[0] == 201
        client.wait(job, "verification_failed")
        time.sleep(2)
    print("WEB_DENIED anonymous viewer origin WAN hash interrupted signature layout", flush=True)


def select(args, disk):
    return subprocess.check_output([args.selector, disk], timeout=10, text=True).strip()


def observe_connector_flush(log, *, healthy, observation_ms=125_000):
    first = None
    last = None
    prefix = '{"event":"service_output","service":"connector","data":'
    decoder = json.JSONDecoder()

    def elapsed():
        nonlocal first, last
        for line in log.read_text(errors="replace").splitlines():
            start = line.find(prefix)
            if start < 0 or '"archive_ready"' not in line:
                continue
            try:
                report = decoder.raw_decode(line[start:])[0]["data"]
                checks = report["checks"]
            except (KeyError, ValueError):
                continue
            if not all(checks.values()) and first is None:
                continue
            if first is None:
                first = report["sampled_ms"]
            if healthy and checks["archive_ready"] is not True:
                raise RuntimeError(f"Archive lost health in {log.stem}")
            if report["sampled_ms"] - first >= observation_ms:
                last = report
                return True
        return False

    until(elapsed, max(190, observation_ms / 1000 + 35), "Connector health through its archive flush")
    print("WEB_ARCHIVE_FLUSH", json.dumps({"phase": log.stem, "first_ms": first,
          "last_ms": last["sampled_ms"], "sequence": last["sequence"], "checks": last["checks"]}, sort_keys=True), flush=True)


def run_phase(args, port, disk, phase, expected, job, negative_cases, *, selection=None):
    observed = selection or select(args, disk)
    assert observed == expected, (phase, observed, expected)
    slot, trial, _, _ = observed.split()
    alternate = int(trial == "1")
    device = f"/dev/mmcblk{alternate}p{5 if slot == 'A' else 7}"
    lan_port, wan_port, legacy_port, lan_http, wan_http = free_ports(5)
    require_quota_health = getattr(args, "require_archive_quota_health", False)
    watch_source = (getattr(args, "observe_archive_flush", False) or require_quota_health) and phase == "web-install"
    watch_target = phase.endswith("-quota-watch") and phase.startswith(("web-confirmed", "web-rolled-back"))
    terminal = "confirmed" if phase.startswith("web-confirmed") else "rolled_back" if phase.startswith("web-rolled-back") else None
    observation_ms = 190_000 if phase.endswith("-r29-quota-watch") else (155_000 if require_quota_health else 125_000)
    watch_logging = " systemd.journald.forward_to_console=1" if watch_source or watch_target else ""
    command = [args.qemu, "-machine", "virt,gic-version=3", "-cpu", "cortex-a57", "-m", "256", "-smp", "4",
               "-nodefaults", "-nographic", "-monitor", "none", "-serial", "stdio", "-no-reboot",
               "-kernel", args.kernel, "-initrd", initramfs(args, port, phase),
               "-append", f"console=ttyAMA0 root={device} rootfstype=squashfs ro rdinit=/init "
                          f"sbk.slot={slot} sbk.trial={trial} virtio_blk.horus_alt_probe={alternate}{watch_logging}",
               "-drive", f"if=none,id=flash,format=raw,file={disk}",
               "-device", "virtio-blk-device,drive=flash,serial=SBK-HORUS-LAB",
               "-drive", f"if=none,id=bundles,format=raw,readonly=on,file={args.bundles}",
               "-device", "virtio-blk-device,drive=bundles,serial=SBK-HORUS-SD",
               "-netdev", f"user,id=wan,hostfwd=tcp:127.0.0.1:{wan_port}-:443,"
                          f"hostfwd=tcp:127.0.0.1:{wan_http}-:80",
               "-device", "virtio-net-device,netdev=wan,mac=52:54:00:70:00:01",
               "-netdev", f"user,id=lan,net=10.0.3.0/24,host=10.0.3.2,dhcpstart=10.0.3.15,"
                          f"hostfwd=tcp:127.0.0.1:{lan_port}-10.0.3.15:443,"
                          f"hostfwd=tcp:127.0.0.1:{lan_http}-10.0.3.15:80,"
                          f"hostfwd=tcp:127.0.0.1:{legacy_port}-10.0.3.15:8443",
               "-device", "virtio-net-device,netdev=lan,mac=52:54:00:70:00:02"]
    log = args.output / (phase + ".serial.log")
    archive_refusal = phase in ("web-archive-quota-install", "web-archive-quota-recover-install")
    root_recovery = phase == "web-r29-root-recovery-install"
    web = Web(lan_port, args.certificate, args.accounts)
    with log.open("xb") as serial, subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=serial, stderr=subprocess.STDOUT) as vm:
        try:
            if phase.endswith("install"):
                until(lambda: web.request("GET", "/")[0] == 200, 160, "LAN Web page")
                status, body = web.request("GET", "/")
                assert status == 200 and b'C\xe1\xba\xadp nh\xe1\xba\xadt Horus' in body
                bundle = args.b1.read_bytes()
                if negative_cases:
                    check_redirect(web, lan_http, wan_http)
                    wan = Web(wan_port, args.certificate, args.accounts)
                    legacy = Web(legacy_port, args.certificate, args.accounts)
                    negative(web, wan, legacy, bundle, args.wrong_layout.read_bytes())
                else:
                    web.login()
                uploaded = web.upload(job, bundle)
                assert uploaded[0] == 201, uploaded
                web.wait(job, "verified")
                time.sleep(2)
                duplicate = web.upload(job, bundle)
                assert duplicate[0] == 201, duplicate
                assert web.status(job) == (200, "verified")
                time.sleep(2)
                if archive_refusal:
                    until(lambda: b"HORUS_WEB_ARCHIVE_UNREADY " in log.read_bytes(), 200,
                          "Connector archive health before requesting install")
                if watch_source:
                    observe_connector_flush(log, healthy=True, observation_ms=observation_ms)
                installed = web.request("POST", OTA + "install", headers={"X-OTA-Job": job})
                assert installed[0] == 202, installed
                print("WEB_B1 verified duplicate install_requested", flush=True)
                if archive_refusal:
                    web.wait(job, "install_failed", 85)
                    print(f"WEB_RECEIPT web-archive-quota-install {job} install_failed", flush=True)
            elif terminal:
                until(lambda: web.request("GET", "/")[0] == 200, 140, "LAN post-reboot")
                web.login()
                web.wait(job, terminal, 110)
                print(f"WEB_RECEIPT {phase} {job}", flush=True)
                if watch_target:
                    observe_connector_flush(log, healthy=require_quota_health, observation_ms=observation_ms)
            wait_shutdown(vm, log, 240 if phase.endswith("install") else 165,
                          allow_install_failure=archive_refusal or root_recovery)
        except BaseException:
            vm.kill()
            raise
    serial = log.read_text(errors="replace")
    assert "HORUS_WEB_GUEST_READY" in serial and not re.search(r"HORUS_PHASE_RESULT .* [1-9]", serial), log
    if terminal:
        assert "HORUS_WEB_RUNTIME_QUIESCED" in serial and f"HORUS_PHASE_RESULT {phase} 0" in serial, log
        if require_quota_health:
            assert not re.search(r'"archive_ready"\s*:\s*false', serial), log
    if archive_refusal:
        assert "HORUS_WEB_ARCHIVE_UNREADY " in serial and f"HORUS_PHASE_RESULT {phase} 0" in serial, log
    samples = re.findall(r"HORUS_(?:WEB_)?MEMORY_KIB (\d+) (\d+) (\d+)", serial)
    assert samples and all(int(free) * 4 >= int(total) and int(swap) == 0 for total, free, swap in samples), log
    assert not re.search(r"out of memory|oom-kill|Killed process [0-9]+", serial, re.I), log
    print(phase, observed, "memory_kib", min(int(sample[1]) for sample in samples), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("qemu", "kernel", "selector", "busybox", "disk", "bundles", "b1", "wrong-layout",
                  "certificate", "accounts", "output"):
        parser.add_argument("--" + field, required=True, type=Path)
    parser.add_argument("--scenario", action="append", choices=tuple(SCENARIOS))
    args = parser.parse_args()
    assert args.disk.stat().st_size == DISK_BYTES
    args.output.mkdir(mode=0o700)
    armed = args.output / "armed.img"
    armed_job = None
    with ntp_fixture() as port:
        for scenario in args.scenario or SCENARIOS:
            disk = args.output / (scenario + ".img")
            snapshot = armed_job is not None and scenario == "rollback"
            shutil.copyfile(armed if snapshot else args.disk, disk)
            os.chmod(disk, 0o600)
            job = armed_job if snapshot else uuid.uuid4().hex
            if snapshot:
                print(f"WEB_ROLLBACK_SNAPSHOT {job}", flush=True)
            for phase, expected in SCENARIOS[scenario]:
                if snapshot and phase == "web-rollback-install":
                    continue
                selection = None
                if phase == "web-confirmed":
                    selection = select(args, disk)
                    if selection == "B 1 1 0":
                        run_phase(args, port, disk, "web-trial-2", selection, job, False, selection=selection)
                        selection = select(args, disk)
                run_phase(args, port, disk, phase, expected, job, scenario == "confirm", selection=selection)
                if phase == "web-install":
                    shutil.copyfile(disk, armed)
                    os.chmod(armed, 0o600)
                    armed_job = job
                    print(f"WEB_ARMED_SNAPSHOT {job}", flush=True)


if __name__ == "__main__":
    main()
