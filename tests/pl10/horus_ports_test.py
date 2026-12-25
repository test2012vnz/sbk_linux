"""Exercise the Horus metadata-only Runtime over authenticated Unix IPC and HTTPS."""
import json
import os
from pathlib import Path
import signal
import ssl
import subprocess
import sys
import tempfile
import time
from urllib.error import URLError
from urllib.request import urlopen

from https_test import Gateway
from p3_ports_test import deny_privileges
from p3_production_ports_test import Daemon, ip, link, peer, ports, reject, runtime_inputs, setup_links

API = "/api/v4/hardware/capabilities"
UART = "/dev/ttyS0"


def inputs(root, source, count, low_memory):
    hardware, endpoint = runtime_inputs(root, source, count, low_memory)
    settings = json.loads(endpoint.read_text())
    settings["schema_version"] = 2
    endpoint.write_text(json.dumps(settings))
    inventory = json.loads(hardware.read_text())
    template = inventory["rs485_ports"][0]
    inventory["rs485_ports"] = [
        {**template, "id": "serial_present", "device": UART, "required": True},
        {**template, "id": "serial_absent", "device": "/dev/absent_horus_uart"},
        {**template, "id": "serial_wrong", "device": "/dev/null"},
    ]
    hardware.write_text(json.dumps(inventory))
    return hardware, endpoint


def wait_for(gateway, cookie, expected, timeout=8):
    deadline = time.monotonic() + timeout
    status, report = None, None
    while time.monotonic() < deadline:
        status, headers, report = gateway.request(API, cookie=cookie)
        assert headers["cache-control"] == "no-store" and report["schema_version"] == 4
        if expected(status, report):
            return report["snapshot"]
        time.sleep(0.5)
    raise AssertionError((status, report))


def present(snapshot):
    rows = ports(snapshot)
    node = rows["serial_present"]
    assert node["node_present"] and node["identity_verified"] and node["status_usable"]
    assert node["admin_up"] is None and node["carrier"] == "unknown"
    assert rows["serial_absent"]["node_present"] is False and not rows["serial_absent"]["identity_verified"]
    assert rows["serial_wrong"]["node_present"] is None and not rows["serial_wrong"]["status_usable"]
    assert rows["serial_wrong"]["status_reason"] == "resource_unavailable"
    assert snapshot["source"] == "production_uart"
    assert snapshot["provenance"] == {"simulated": False, "resources_verified": False, "ready_for_control": False}
    assert "/dev/" not in json.dumps(snapshot) and link("booteth0")["address"] not in json.dumps(snapshot)
    return rows


def test_case(manager, runtime, key_helper, source, count):
    with tempfile.TemporaryDirectory(prefix="horus-p-") as directory:
        root = Path(directory)
        low_memory = count == 2
        gateway = Gateway(root, manager, key_helper, source, "", low_memory=low_memory, ttl=90, idle=60,
                          host="127.0.0.1", start_runtime=False, production_uart=True,
                          shared_endpoint=low_memory, unprivileged=deny_privileges)
        try:
            assert gateway.request(API)[0] == 401
            cookie = gateway.login()
            assert gateway.request(API, cookie=gateway.login("denied"))[0] == 403
            assert gateway.request("/api/v3/hardware/capabilities", cookie=cookie)[0] == 503
            try:
                urlopen(gateway.origin + "/web.html", timeout=3)
            except URLError as error:
                assert isinstance(error.reason, ssl.SSLCertVerificationError)
            else:
                raise AssertionError("Untrusted CA was accepted")
            hardware, endpoint = inputs(root, source, count, low_memory)
            original = json.loads(hardware.read_text())
            absent = json.loads(hardware.read_text())
            absent["rs485_ports"][0]["device"] = "/dev/absent_horus_required"
            hardware.write_text(json.dumps(absent))
            reject(runtime, "--hardware-config", hardware, "--ipc-config", endpoint,
                   reason="resolution_failed", detail="resource_not_found", resource="serial_present")
            absent["rs485_ports"][0]["device"] = "/dev/null"
            absent["rs485_ports"].pop()
            hardware.write_text(json.dumps(absent))
            reject(runtime, "--hardware-config", hardware, "--ipc-config", endpoint,
                   reason="resolution_failed", detail="resource_unavailable", resource="serial_present")
            absent["rs485_ports"][0]["device"] = UART
            absent["rs485_ports"][1]["device"] = UART
            hardware.write_text(json.dumps(absent))
            reject(runtime, "--hardware-config", hardware, "--ipc-config", endpoint, reason="startup_input_rejected")
            hardware.write_text(json.dumps(original))
            wait_for(gateway, cookie, lambda status, _: status == 503)
            with Daemon(runtime, hardware, "--ipc-config", endpoint) as daemon:
                ready = daemon.ready()
                ready_uart = next(port for port in ready["ports"] if port["id"] == "serial_present")
                assert ready_uart["identity_verified"] and ready_uart["node_present"] is True
                snapshot = wait_for(gateway, cookie, lambda status, _: status == 200)
                rows = present(snapshot)
                assert snapshot["identity"]["runtime_epoch"] == ready["runtime_epoch"]
                assert rows["eth_primary"]["carrier"] == "up" and rows["eth_primary"]["identity_verified"]
                if count == 1:
                    accepted = peer(key_helper, root, "query-production-uart")
                    assert accepted.get("minor") == 4 and accepted["production_ports"] is True, accepted
                    for mode in ("query", "query-linux", "query-production"):
                        assert peer(key_helper, root, mode)["error"] in ("unsupported_feature", "unsupported_version")
                    for name, pin in (("unknown", "server"), ("allowed", "wrong-server")):
                        assert "failure" in peer(key_helper, root, "query-production-uart", name, pin)
                if count == 2:
                    assert rows["eth_secondary"]["carrier"] == "up"
                    began = time.monotonic()
                    ip("link", "set", "bootpeer0", "down")
                    down = wait_for(gateway, cookie, lambda status, result: status == 200 and
                                    ports(result["snapshot"])["eth_primary"]["carrier"] == "down", 4)
                    print(f"v4 carrier latency_s={time.monotonic() - began:.3f}", flush=True)
                    assert ports(down)["eth_primary"]["admin_up"] and ports(down)["eth_secondary"]["carrier"] == "up"
                    present(down)
                    ip("link", "set", "bootpeer0", "up")
                    subprocess.run(["mount", "--bind", "/dev/null", UART], check=True, timeout=2)
                    try:
                        daemon.stop(sig=None, reason="worker_failed")
                        wait_for(gateway, cookie, lambda status, _: status == 503, 4)
                    finally:
                        subprocess.run(["umount", UART], check=True, timeout=2)
                else:
                    daemon.stop()
            with Daemon(runtime, hardware, "--ipc-config", endpoint) as daemon:
                daemon.ready()
                recovered = wait_for(gateway, cookie, lambda status, result: status == 200 and
                                     result["snapshot"]["identity"]["runtime_epoch"] != snapshot["identity"]["runtime_epoch"])
                assert recovered["identity"]["profile_hash"] == snapshot["identity"]["profile_hash"]
                present(recovered)
                daemon.process.send_signal(signal.SIGSTOP)
                try:
                    time.sleep(1.05)
                    wait_for(gateway, cookie, lambda status, _: status == 503, 3)
                finally:
                    daemon.process.kill()
                    daemon.process.wait(timeout=3)
            print(f"v4 HTTPS, {count} Ethernet, UART metadata, epoch restart and stale loss: PASS", flush=True)
        finally:
            gateway.close()


if __name__ == "__main__":
    os.umask(0o077)
    assert os.major(os.stat(UART).st_rdev) == 4
    assert Path("/sys/class/tty/ttyS0/dev").read_text().strip() == "4:64"
    setup_links()
    ip("link", "set", "lo", "up")
    for ethernet in (1, 2):
        test_case(*map(Path, sys.argv[1:]), ethernet)
