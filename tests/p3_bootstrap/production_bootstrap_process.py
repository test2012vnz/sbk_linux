"""Exercise the installed daemon against Linux veth in a throwaway namespace."""
import copy
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import tempfile
import time


def ip(*args):
    return subprocess.check_output([os.environ.get("P3_IP", "ip"), *args], text=True, timeout=3)


def link(name):
    return json.loads(ip("-j", "link", "show", name))[0]


def create(i, index=None, address=None):
    name = f"booteth{i}"
    index_args = ("index", str(index)) if index is not None else ()
    ip("link", "add", name, *index_args, "type", "veth", "peer", "name", f"bootpeer{i}")
    if address:
        ip("link", "set", name, "address", address)
    ip("link", "set", name, "up")
    ip("link", "set", f"bootpeer{i}", "up")


def command(binary, *args):
    return ["setpriv", "--bounding-set=-all", "--inh-caps=-all", "--ambient-caps=-all", "--no-new-privs",
            str(binary), *map(str, args)]


class Daemon:
    def __init__(self, binary, path, *args):
        self.process = subprocess.Popen(command(binary, "--hardware-config", path, *args), stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.pending = b""
        self.events = []

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.process.poll() is None:
            self.process.kill()
        self.process.communicate(timeout=4)

    def event(self, received, timeout=3):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if b"\n" in self.pending:
                line, self.pending = self.pending.split(b"\n", 1)
                data = json.loads(line)
                self.events.append(data)
                assert data.get("ready_for_control") is False, data
                if received(data):
                    return data
                continue
            if not select.select([self.process.stdout], [], [], max(0, end - time.monotonic()))[0]:
                break
            chunk = os.read(self.process.stdout.fileno(), 8192)
            if not chunk:
                break
            self.pending += chunk
            assert len(self.pending) <= 64 * 1024
        raise AssertionError(self.events)

    def ready(self):
        result = self.event(lambda value: value["event"] == "production_bootstrap_ready")
        status = Path(f"/proc/{self.process.pid}/status").read_text()
        for label in ("CapEff", "CapPrm", "CapAmb", "CapBnd"):
            assert f"{label}:\t0000000000000000" in status
        assert result["bootstrap_ready"]
        return result

    def stop(self, sig=signal.SIGTERM, reason=None):
        began = time.monotonic()
        if sig:
            self.process.send_signal(sig)
        result = self.event(lambda value: value["event"] == "production_bootstrap_stopped")
        assert time.monotonic() - began <= 2.0
        assert result["cleanup_complete"] and not result["bootstrap_ready"]
        assert self.process.wait(timeout=2) == (1 if reason else 0)
        if reason:
            assert reason == result["reason"], result
        return result


def rows(event):
    return {port["id"]: port for port in event["ports"]}


def reject(binary, *args, reason, detail=None, resource=None):
    proc = subprocess.run(command(binary, *args), capture_output=True, text=True, timeout=4)
    data = [json.loads(event) for event in proc.stdout.splitlines()]
    assert proc.returncode != 0 and len(data) == 1 and data[0]["reason"] == reason, (proc.returncode, data)
    assert not data[0].get("bootstrap_ready")
    if detail:
        assert data[0]["detail"] == detail, data
    if resource:
        assert data[0]["resource_id"] == resource, data
    for secret in ("/dev/", "/tmp/", "booteth", "bootpeer"):
        assert secret not in proc.stdout and secret not in proc.stderr


def check_acquire_handoff(helper):
    process = subprocess.Popen(command(helper), stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
    try:
        assert select.select([process.stdout], [], [], 3)[0]
        assert process.stdout.readline().strip() == b"binding_resolved"
        original = link("booteth0")
        ip("link", "del", "booteth0")
        create(0, original["ifindex"], original["address"])
        assert link("booteth0")["ifindex"] == original["ifindex"]
        process.communicate(b"replaced\n", timeout=4)
        assert process.returncode == 0
        print("production backend: replaced interface rejected between resolve and acquire", flush=True)
    finally:
        if process.poll() is None:
            process.kill()
            process.communicate(timeout=4)


def main(binary, source, acquire_helper=None):
    assert os.geteuid() != 0
    current = os.stat("/proc/self/ns/net")
    assert f"{current.st_dev}:{current.st_ino}" != os.environ["P3_OUTSIDE_NETNS"]
    assert {row["ifname"] for row in json.loads(ip("-j", "link", "show"))} == {"lo"}
    create(0)
    create(1)
    if acquire_helper:
        check_acquire_handoff(acquire_helper)
    base = json.loads((source / "tests/fixtures/config/site/lab-2eth.hardware.json").read_text())
    base.update(environment="production", profile_id="p3-bootstrap-vmware", rs485_ports=[])
    base["ethernet_ports"] = [
        {"id": "eth_primary", "required": True, "match": {"name": "booteth0"}},
        {"id": "eth_secondary", "required": True, "match": {"mac_address": link("booteth1")["address"]}},
    ]
    with tempfile.TemporaryDirectory(prefix="p3-bootstrap-") as directory:
        root = Path(directory)
        config = root / "hardware.json"

        def write(data):
            config.write_text(json.dumps(data, sort_keys=True))
            return config

        reject(binary, "--run-lab", reason="invalid_arguments")
        write(dict(base, ethernet_ports=base["ethernet_ports"][:1]))
        with Daemon(binary, config) as daemon:
            first = daemon.ready()
            assert first["lifecycle"] == "running"
            assert rows(first)["eth_primary"]["carrier"] == "up"
            assert link("booteth0")["address"] not in json.dumps(first)
            daemon.stop(signal.SIGINT)

        data = copy.deepcopy(base)
        data["ethernet_ports"].append({"id": "eth_optional", "required": False, "match": {"name": "missing42"}})
        data["rs485_ports"].append({"id": "serial_optional", "required": False, "device": "/dev/null",
            "adapter": "linux_termios", "direction": {"backend": "kernel_rs485", "rts_active_high": True}})
        write(data)
        with Daemon(binary, config) as daemon:
            ready = daemon.ready()
            ports = rows(ready)
            assert ready["lifecycle"] == "degraded" and ready["runtime_epoch"] != first["runtime_epoch"]
            assert len(ports) == 4 and ports["eth_optional"]["reason"] == "resource_not_found"
            assert ports["serial_optional"]["reason"] == "adapter_not_supported"
            assert all(ports[port]["identity_verified"] for port in ("eth_primary", "eth_secondary"))
            ip("link", "set", "bootpeer0", "down")
            assert "UP" in link("booteth0")["flags"] and "LOWER_UP" not in link("booteth0")["flags"]
            down = daemon.event(lambda event: event["event"] == "production_bootstrap_status" and
                                rows(event)["eth_primary"]["carrier"] == "down")
            assert rows(down)["eth_primary"]["admin_up"] and rows(down)["eth_secondary"]["carrier"] == "up"
            assert down["runtime_epoch"] == ready["runtime_epoch"] and down["status_revision"] > ready["status_revision"]
            ip("link", "set", "bootpeer0", "up")
            daemon.event(lambda event: event["event"] == "production_bootstrap_status" and
                         rows(event)["eth_primary"]["carrier"] == "up")
            original = link("booteth0")
            ip("link", "del", "booteth0")
            create(0, original["ifindex"], original["address"])
            stopped = daemon.stop(sig=None, reason="worker_failed")
            assert stopped["resource_id"] == "eth_primary"
        with Daemon(binary, config) as daemon:
            assert daemon.ready()["runtime_epoch"] != ready["runtime_epoch"]
            daemon.stop()

        data = copy.deepcopy(base)
        data["ethernet_ports"][0]["match"] = {"name": "missing42"}
        reject(binary, "--hardware-config", write(data), reason="resolution_failed",
               detail="resource_not_found", resource="eth_primary")
        data = copy.deepcopy(base)
        data["ethernet_ports"].append({"id": "duplicate_optional", "required": False,
            "match": {"mac_address": link("booteth0")["address"]}})
        reject(binary, "--hardware-config", write(data), reason="resolution_failed", detail="physical_resource_conflict")
        data = copy.deepcopy(base)
        data["rs485_ports"].append({"id": "serial_required", "required": True, "device": "/dev/null",
            "adapter": "linux_termios", "direction": {"backend": "kernel_rs485", "rts_active_high": True}})
        reject(binary, "--hardware-config", write(data), reason="resolution_failed",
               detail="adapter_not_supported", resource="serial_required")
        data["environment"] = "lab"
        reject(binary, "--hardware-config", write(data), reason="profile_failed")
        data["environment"] = "production"
        data["rs485_ports"][0].update(adapter="mock_rs485", direction={"backend": "mock"})
        reject(binary, "--hardware-config", write(data), reason="startup_input_rejected")
        write(base)
        symlink = root / "link.json"
        symlink.symlink_to(config)
        reject(binary, "--hardware-config", symlink, reason="startup_input_rejected")
        config.chmod(0o666)
        reject(binary, "--hardware-config", config, reason="startup_input_rejected")
        config.chmod(0o600)
        with Daemon(binary, config) as daemon:
            daemon.ready()
            replacement = root / "replacement.json"
            replacement.write_bytes(config.read_bytes())
            replacement.replace(config)
            daemon.stop(sig=None, reason="hardware_input_changed")
    print("production bootstrap: native 1/2 Ethernet, required/optional, identity, config, signals and restart passed", flush=True)


if __name__ == "__main__":
    os.umask(0o077)
    main(*map(Path, sys.argv[1:]))
