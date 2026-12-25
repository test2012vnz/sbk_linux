"""P3 process fixture. Run inside a disposable netns and an independent devpts."""
import ctypes
import json
import os
from pathlib import Path
import pty
import select
import signal
import stat
import subprocess
import sys
import tempfile
import time

from https_test import Gateway

API = "/api/v2/hardware/capabilities"
TOKEN_PATHS = ("/proc/self/ns/net", "/dev/pts")


def token(path):
    info = os.stat(path)
    return f"{info.st_dev}:{info.st_ino}"


def deny_privileges():
    # Drop all capability sets in the child, including ambient ones.
    libc = ctypes.CDLL(None, use_errno=True)
    assert libc.prctl(38, 1, 0, 0, 0) == 0  # PR_SET_NO_NEW_PRIVS
    assert libc.prctl(47, 4, 0, 0, 0) == 0  # PR_CAP_AMBIENT_CLEAR_ALL
    header = (ctypes.c_uint32 * 2)(0x20080522, 0)
    data = (ctypes.c_uint32 * 6)()
    assert libc.capset(header, data) == 0


def ip(*args):
    return subprocess.check_output([os.environ.get("P3_IP", "ip"), *args], text=True, timeout=3)


def create_link(i):
    ip("link", "add", f"p3eth{i}", "type", "veth", "peer", "name", f"p3peer{i}")
    ip("link", "set", f"p3eth{i}", "up")
    ip("link", "set", f"p3peer{i}", "up")


def profile(source, serial, ethernet):
    base = json.loads((source / "tests/fixtures/config/site/lab-2eth.hardware.json").read_text())
    base["profile_id"] = "p3-vmware"
    base["resource_limits"] = {"max_configured_devices": 32, "max_tcp_connections": 16, "max_pending_control_requests": 32}
    base["rs485_ports"] = [
        {"id": f"p3_serial{i}", "device": tty, "adapter": "linux_termios", "required": True,
         "direction": {"backend": "kernel_rs485", "rts_active_high": True}}
        for i, tty in reversed(list(enumerate(serial)))
    ]
    base["ethernet_ports"] = []
    for i in reversed(range(ethernet)):
        link = json.loads(ip("-j", "link", "show", f"p3eth{i}"))[0]
        base["ethernet_ports"].append({"id": f"p3_eth{i}", "required": True,
                                       "match": {"name": link["ifname"]} if i % 2 == 0 else {"mac_address": link["address"]}})
    return base


def runtime_args(runtime, root, document, capacity):
    hardware = root / "p3-hardware.json"
    hardware.write_text(json.dumps(document))
    return [runtime, root / "rpc", root / "keys", hardware, *map(token, TOKEN_PATHS), capacity]


class Observer:
    def __init__(self, args):
        self.process = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                        text=True, preexec_fn=deny_privileges)
        try:
            assert select.select([self.process.stdout], [], [], 4)[0], "Observer startup deadline"
            assert self.process.stdout.readline().strip() == "p3_listening", self.process.stderr.read()
            status = Path(f"/proc/{self.process.pid}/status").read_text()
            assert "CapEff:	0000000000000000" in status and "CapAmb:	0000000000000000" in status
        except BaseException:
            if self.process.poll() is None:
                self.process.kill()
            self.process.communicate(timeout=4)
            raise

    def close(self):
        if self.process.poll() is None:
            self.process.stdin.close()
        try:
            assert self.process.wait(timeout=4) == 0
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait(timeout=4)
            for stream in (self.process.stdin, self.process.stdout, self.process.stderr):
                stream.close()


def rejected(args, reason):
    result = subprocess.run(args, capture_output=True, text=True, timeout=4, preexec_fn=deny_privileges)
    assert result.returncode == 1 and "p3_listening" not in result.stdout and reason in result.stderr, result.stderr
    assert "/dev/" not in result.stderr and ":" not in result.stderr


def wait_for(gateway, cookie, predicate, timeout=8):
    began = time.monotonic()
    code = 0
    data = None
    while time.monotonic() - began < timeout:
        code, headers, data = gateway.request(API, cookie=cookie)
        assert headers["cache-control"] == "no-store" and data["schema_version"] == 2
        if predicate(code, data):
            return data["snapshot"], time.monotonic() - began
        time.sleep(0.16)
    raise AssertionError((code, data))


def ports(snapshot):
    return {port["id"]: port for port in snapshot["ports"]}


def invalidate(gateway, cookie, id_, timeout=3):
    return wait_for(gateway, cookie, lambda code, data: code == 200 and
                    ports(data["snapshot"])[id_]["availability"] == "unavailable", timeout)


def check_peers(lab_cli, root):
    # The legacy query client remains a real CURVE peer. Even the allowed key
    # cannot receive a Linux observation without negotiating the new feature.
    for peer, pin, error in (("allowed", "server", "unsupported_feature"), ("denied", "server", "forbidden"),
                             ("unknown", "server", None), ("allowed", "wrong-server", None)):
        result = subprocess.run([lab_cli, "query", root / "rpc", root / "keys", peer, "snapshot", "350", pin],
                                capture_output=True, text=True, timeout=4, preexec_fn=deny_privileges)
        answer = json.loads(result.stdout)
        assert "resources" not in answer and "kind" not in answer, answer
        if error:
            assert answer.get("error") == error, answer
        else:
            assert result.returncode == 2 and "failure" in answer, answer
    print("IPC legacy negotiation, denied/unknown keys and wrong server pin OK", flush=True)


def check_startup(runtime, root, document, first_serial):
    standard = "standard"
    serial = document["rs485_ports"][-1]
    original = serial["device"]
    serial["device"] = "/dev/pts/9999999"
    rejected(runtime_args(runtime, root, document, standard), "p3_required_resource_unavailable p3_serial0")
    serial["device"] = "/dev/null"
    rejected(runtime_args(runtime, root, document, standard), "p3_selector_unsupported p3_serial0")
    serial["device"] = original
    os.chmod(original, 0)
    try:
        rejected(runtime_args(runtime, root, document, standard), "p3_required_resource_unavailable p3_serial0")
    finally:
        os.fchmod(first_serial, stat.S_IRUSR | stat.S_IWUSR)
    duplicate = dict(document["ethernet_ports"][-1], id="p3_alias", required=False)
    duplicate["match"] = {"mac_address": json.loads(ip("-j", "link", "show", "p3eth0"))[0]["address"]}
    document["ethernet_ports"].append(duplicate)
    try:
        rejected(runtime_args(runtime, root, document, standard), "p3_duplicate_resource p3_alias")
    finally:
        document["ethernet_ports"].pop()
    args = runtime_args(runtime, root, document, standard)
    args[4] = "0:0"
    rejected(args, "p3_lab_scope_invalid")


def test_profile(manager, runtime, keys, source, serial_count, ethernet_count, low_memory, lifecycle):
    handles = [pty.openpty() for _ in range(serial_count)]
    selected = [os.ttyname(slave) for _, slave in handles]
    assert all(stat.S_ISCHR(os.stat(path).st_mode) for path in selected)
    capacity = "low_memory_256_mib" if low_memory else "standard"
    try:
        with tempfile.TemporaryDirectory(prefix="p3-", dir="/tmp") as directory:
            root = Path(directory)
            gateway = Gateway(root, manager, keys, source, "", low_memory=low_memory, ttl=60, idle=30,
                              host="127.0.0.1", start_runtime=False, linux_ports=True, unprivileged=deny_privileges)
            current = None
            try:
                doc = profile(source, selected, ethernet_count)
                if lifecycle:
                    check_startup(runtime, root, doc, handles[0][1])
                    doc["rs485_ports"].append(dict(doc["rs485_ports"][-1], id="p3_optional", required=False,
                                                  device="/dev/pts/9999999"))
                args = runtime_args(runtime, root, doc, capacity)
                assert gateway.request(API)[0] == 401
                cookie = gateway.login()
                assert gateway.request(API, cookie=gateway.login("denied"))[0] == 403
                assert gateway.request(API, "POST", cookie=cookie)[0] == 405
                assert gateway.request(API + "?unexpected=1", cookie=cookie)[0] == 400
                assert gateway.request(cookie=cookie)[0] == 503
                assert gateway.request(API, cookie=cookie)[0] == 503
                current = Observer(args)
                snap, _ = wait_for(gateway, cookie, lambda code, _: code == 200)
                assert snap["source"] == "linux_observer"
                assert list(snap["provenance"].values()) == [False, False, False]
                rows = ports(snap)
                assert len(rows) == serial_count + ethernet_count + int(lifecycle)
                for i in range(serial_count):
                    assert rows[f"p3_serial{i}"]["node_present"] is True
                    assert rows[f"p3_serial{i}"]["health"] == "not_started"
                for i in range(ethernet_count):
                    link = json.loads(ip("-j", "link", "show", f"p3eth{i}"))[0]
                    assert rows[f"p3_eth{i}"]["admin_up"] == ("UP" in link["flags"])
                    assert rows[f"p3_eth{i}"]["carrier"] == ("up" if "LOWER_UP" in link["flags"] else "down")
                    assert link["address"] not in json.dumps(snap)
                assert all(path not in json.dumps(snap) for path in selected)
                print(f"topology RS485={serial_count} Ethernet={ethernet_count} capacity={capacity} OK", flush=True)
                if serial_count == ethernet_count == 1:
                    check_peers(keys, root)
                if lifecycle:
                    assert rows["p3_optional"]["node_present"] is False
                    ip("link", "set", "p3peer0", "down")
                    down, latency = wait_for(gateway, cookie, lambda code, data: code == 200 and
                        ports(data["snapshot"])["p3_eth0"]["carrier"] == "down", 3)
                    assert ports(down)["p3_eth0"]["admin_up"]
                    assert down["identity"] == snap["identity"]
                    assert int(down["status_revision"]) > int(snap["status_revision"])
                    ip("link", "set", "p3peer0", "up")
                    wait_for(gateway, cookie, lambda code, data: code == 200 and
                             ports(data["snapshot"])["p3_eth0"]["carrier"] == "up", 3)
                    ip("link", "del", "p3eth0")
                    create_link(0)
                    invalidate(gateway, cookie, "p3_eth0")
                    old_master, old_slave = handles[0]
                    original_node = os.ttyname(old_slave)
                    os.close(old_slave)
                    os.close(old_master)
                    handles[0] = pty.openpty()
                    assert os.ttyname(handles[0][1]) == original_node
                    invalidate(gateway, cookie, "p3_serial0")
                    current.process.send_signal(signal.SIGSTOP)
                    try:
                        wait_for(gateway, cookie, lambda code, data: code == 503 and
                                 data["error"]["code"] == "snapshot_stale", 3)
                    finally:
                        current.process.send_signal(signal.SIGCONT)
                    current.close()
                    current = None
                    time.sleep(1.1)
                    assert gateway.request(API, cookie=cookie)[0] == 503
                    current = Observer(args)
                    recovered, recovery = wait_for(gateway, cookie, lambda code, data: code == 200 and
                        data["snapshot"]["identity"]["runtime_epoch"] != snap["identity"]["runtime_epoch"])
                    assert ports(recovered)["p3_eth0"]["carrier"] == "up"
                    assert ports(recovered)["p3_serial0"]["node_present"]
                    print(f"lifecycle replacement/stale/restart OK carrier_s={latency:.3f} recovery_s={recovery:.3f}", flush=True)
            finally:
                if current:
                    current.close()
                gateway.close()
    finally:
        for master, slave in handles:
            os.close(master)
            os.close(slave)


def main(manager, runtime, keys, source):
    expected = os.environ["P3_OUTSIDE_NETNS"]
    assert expected != token(TOKEN_PATHS[0]) and os.environ["P3_OUTSIDE_DEVPTS"] != token(TOKEN_PATHS[1])
    assert os.geteuid() != 0
    assert {row["ifname"] for row in json.loads(ip("-j", "link", "show"))} == {"lo"}
    ip("link", "set", "lo", "up")
    for i in range(4):
        create_link(i)
    for serial, ethernet, low, lifecycle in [(1, 1, False, False), (2, 2, False, True), (3, 4, False, False), (2, 2, True, False)]:
        test_profile(manager, runtime, keys, source, serial, ethernet, low, lifecycle)


if __name__ == "__main__":
    os.umask(0o077)
    main(*map(Path, sys.argv[1:]))
