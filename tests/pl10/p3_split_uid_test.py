"""Exercise the staged production Runtime and PL10 with distinct native Linux UIDs."""
import errno
import json
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time

from https_test import Gateway
from p3_ports_browser import Browser
from p3_production_ports_test import API, Daemon, ip, link, ports, runtime_inputs, setup_links, wait_for


RUNTIME, MANAGER, OUTSIDER, IPC_GROUP = 23101, 23102, 23103, 23110
CAPABILITIES = ("CapInh", "CapPrm", "CapEff", "CapBnd", "CapAmb")
DENIED = (errno.EACCES, errno.EPERM)


def credentials(uid, shared=False):
    gid = IPC_GROUP if uid == RUNTIME else uid
    return ["setpriv", f"--reuid={uid}", f"--regid={gid}",
            f"--groups={IPC_GROUP}" if shared else "--clear-groups",
            "--bounding-set=-all", "--inh-caps=-all", "--ambient-caps=-all", "--no-new-privs"]


def proc_identity(pid, uid, shared=False):
    status = dict(line.split(":", 1) for line in Path(f"/proc/{pid}/status").read_text().splitlines() if ":" in line)
    gid = IPC_GROUP if uid == RUNTIME else uid
    assert list(map(int, status["Uid"].split())) == [uid] * 4
    assert list(map(int, status["Gid"].split())) == [gid] * 4
    assert status["Groups"].split() == ([str(IPC_GROUP)] if shared else [])
    assert all(int(status[field], 16) == 0 for field in CAPABILITIES)
    assert status["NoNewPrivs"].strip() == "1"
    return {"uid": uid, "gid": gid, "supplementary_group": IPC_GROUP if shared else None,
            "capabilities_empty": True, "no_new_privileges": True}


def metadata(path, uid, gid, mode):
    info = path.lstat()
    assert (info.st_uid, info.st_gid, stat.S_IMODE(info.st_mode)) == (uid, gid, mode), path.name
    return info


def deny(action):
    try:
        action()
    except OSError as error:
        assert error.errno in DENIED, error.errno
        return errno.errorcode[error.errno]
    raise AssertionError("operation unexpectedly succeeded")


def kernel_probe(operation, path):
    if operation == "read":
        print(deny(lambda: path.read_bytes()))
    elif operation == "connect":
        with socket.socket(socket.AF_UNIX) as client:
            print(deny(lambda: client.connect(str(path))))
    elif operation == "write":
        print(deny(lambda: path.write_bytes(b"test")))
    elif operation == "unlink":
        print(deny(path.unlink))
    elif operation == "rename":
        print(deny(lambda: path.rename(path.with_name("renamed.sock"))))
    elif operation == "clock":
        value = Path("/proc/self/ns/time").stat()
        print(f"{value.st_dev}:{value.st_ino}")
    else:
        raise AssertionError(operation)


def run_probe(uid, shared, operation, path):
    return subprocess.check_output([*credentials(uid, shared), sys.executable, "-B", __file__,
                                    "probe", operation, str(path)], text=True, timeout=4).strip()


class SplitGateway(Gateway):
    # Defer service launch until the fixture has assigned DAC ownership.
    def start_web(self):
        pass

    def start(self):
        super().start_web()
        self.identity = proc_identity(self.manager.pid, MANAGER, shared=True)


class SplitDaemon(Daemon):
    def __init__(self, runtime, hardware, endpoint):
        self.process = subprocess.Popen([*credentials(RUNTIME), runtime, "--hardware-config", hardware,
                                         "--ipc-config", endpoint], stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.pending = b""
        self.events = []


def runtime_worker(runtime, source, root, count, low_memory):
    setup_links()
    hardware, endpoint = runtime_inputs(root, source, count, low_memory)
    config = json.loads(endpoint.read_text())
    config.update(endpoint_directory=str(root / "rpc"), secret_key_file=str(root / "runtime/keys/server.secret"),
                  manager_public_key_file=str(root / "runtime/keys/allowed.public"))
    endpoint.write_text(json.dumps(config))
    for file in (hardware, endpoint):
        destination = root / "runtime" / file.name
        file.rename(destination)
        os.chown(destination, RUNTIME, IPC_GROUP)
        destination.chmod(0o600)
    hardware = root / "runtime" / hardware.name
    endpoint = root / "runtime" / endpoint.name

    daemon = None
    try:
        for action in sys.stdin:
            action = action.strip()
            if action == "start":
                assert daemon is None
                daemon = SplitDaemon(runtime, hardware, endpoint)
                ready = daemon.ready()
                print(json.dumps({"epoch": ready["runtime_epoch"], "identity": proc_identity(daemon.process.pid, RUNTIME),
                                  "time_namespace": run_probe(RUNTIME, False, "clock", root)}), flush=True)
            elif action in ("up", "down"):
                ip("link", "set", "bootpeer0", action)
                print(json.dumps({"flags": link("booteth0")["flags"]}), flush=True)
            elif action == "addresses":
                print(json.dumps([link(f"booteth{i}")["address"] for i in range(count)]), flush=True)
            elif action in ("kill", "stop"):
                assert daemon is not None
                if action == "kill":
                    daemon.process.kill()
                    assert daemon.process.wait(timeout=3) == -signal.SIGKILL
                else:
                    daemon.stop()
                daemon.__exit__()
                daemon = None
                query = root / "rpc/query.sock"
                print(json.dumps({"socket_retained": query.is_socket()}), flush=True)
            else:
                raise AssertionError("unexpected worker action")
    finally:
        if daemon:
            daemon.__exit__()


class Worker:
    def __init__(self, *command):
        self.process = subprocess.Popen(["unshare", "--net", sys.executable, "-B", __file__, "worker", *map(str, command)],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def __enter__(self):
        return self

    def call(self, action):
        self.process.stdin.write(action + "\n")
        self.process.stdin.flush()
        assert select.select([self.process.stdout], [], [], 5)[0], f"Runtime worker timeout in {action}"
        return json.loads(self.process.stdout.readline())

    def __exit__(self, *_):
        self.process.stdin.close()
        try:
            assert self.process.wait(timeout=6) == 0
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait(timeout=3)
            self.process.stdout.close()


def private_directory(path, uid, gid, mode=0o700):
    path.mkdir(mode=0o700)
    os.chown(path, uid, gid)
    path.chmod(mode)
    return path


def key(source, target, uid, gid):
    shutil.copyfile(source, target)
    os.chown(target, uid, gid)
    target.chmod(0o600)
    assert metadata(target, uid, gid, 0o600).st_nlink == 1


def provision(root, gateway):
    manager = gateway.root
    seed = manager / "keys"
    runtime = private_directory(root / "runtime", RUNTIME, IPC_GROUP)
    runtime_keys = private_directory(runtime / "keys", RUNTIME, IPC_GROUP)
    endpoint = private_directory(root / "rpc", RUNTIME, IPC_GROUP, 0o750)
    outsider = private_directory(root / "peer-keys", OUTSIDER, OUTSIDER)
    probes = private_directory(manager / "probe-keys", MANAGER, MANAGER)
    for name in ("server.secret", "allowed.public"):
        key(seed / name, runtime_keys / name, RUNTIME, IPC_GROUP)
    for name in ("unknown.secret", "unknown.public", "server.public"):
        key(seed / name, outsider / name, OUTSIDER, OUTSIDER)
    for name in ("allowed.secret", "allowed.public", "server.public", "wrong-server.public"):
        key(seed / name, probes / name, MANAGER, MANAGER)
    for path in seed.iterdir():
        if path.name in ("allowed.secret", "allowed.public", "server.public"):
            os.chown(path, MANAGER, MANAGER)
            metadata(path, MANAGER, MANAGER, 0o600)
        else:
            path.unlink()
    gateway.settings["runtime"]["endpoint_directory"] = str(endpoint)
    gateway.config.write_text(json.dumps(gateway.settings))
    (manager / "ca.key").unlink()
    (manager / "rpc").rmdir()
    for path in (manager, seed, gateway.config, manager / "tls.key", manager / "tls.pem",
                 manager / "web.html", manager / "users.json"):
        os.chown(path, MANAGER, MANAGER)
    metadata(seed, MANAGER, MANAGER, 0o700)
    metadata(runtime_keys, RUNTIME, IPC_GROUP, 0o700)
    gateway.manager_command = [*credentials(MANAGER, shared=True), *gateway.manager_command]
    return endpoint, runtime_keys, seed, probes, outsider


def query(lab, endpoint, vault, uid, shared, name="allowed", pin="server"):
    result = subprocess.run([*credentials(uid, shared), lab, "query-production", endpoint,
                             vault, name, "snapshot", "350", pin], capture_output=True, text=True, timeout=4)
    return json.loads(result.stdout)


def check_permissions(root, lab, endpoint, runtime, manager, probes, outsider):
    query_path, lock = endpoint / "query.sock", endpoint / ".query.lock"
    assert stat.S_ISSOCK(metadata(query_path, RUNTIME, IPC_GROUP, 0o660).st_mode)
    assert stat.S_ISREG(metadata(lock, RUNTIME, IPC_GROUP, 0o600).st_mode)
    assert not (endpoint / "status.sock").exists()
    denied = {
        "manager_runtime_private_key": run_probe(MANAGER, True, "read", runtime / "server.secret"),
        "runtime_manager_private_key": run_probe(RUNTIME, False, "read", manager / "allowed.secret"),
        "runtime_manager_tls_key": run_probe(RUNTIME, False, "read", manager.parent / "tls.key"),
        "outsider_connect": run_probe(OUTSIDER, False, "connect", query_path),
        "manager_create_entry": run_probe(MANAGER, True, "write", endpoint / "new"),
        "manager_unlink_socket": run_probe(MANAGER, True, "unlink", query_path),
        "manager_rename_socket": run_probe(MANAGER, True, "rename", query_path),
        "manager_write_lock": run_probe(MANAGER, True, "write", lock),
        "manager_unlink_lock": run_probe(MANAGER, True, "unlink", lock),
    }
    assert set(denied.values()) <= {"EACCES", "EPERM"}
    print(json.dumps({"unix_denials": denied, "socket_mode": "0660", "directory_mode": "0750",
                      "lock_mode": "0600"}), flush=True)
    accepted = query(lab, endpoint, manager, MANAGER, True)
    assert accepted["minor"] == 3 and accepted["production_ports"] is True
    assert "failure" in query(lab, endpoint, outsider, OUTSIDER, True, name="unknown")
    assert "failure" in query(lab, endpoint, probes, MANAGER, True, pin="wrong-server")
    bad_mode = private_directory(root / "bad-mode", RUNTIME, IPC_GROUP, 0o770)
    alias = root / "aliased"
    alias.symlink_to(endpoint, target_is_directory=True)
    for invalid in (alias, bad_mode):
        assert query(lab, invalid, manager, MANAGER, True).get("error") == "lab_failure"
    os.chown(probes / "allowed.public", 0, MANAGER)
    assert query(lab, endpoint, probes, MANAGER, True).get("error") == "lab_failure"
    print("CURVE accepted minor 3; unknown group member key, wrong pin, endpoint alias/mode and key owner rejected",
          flush=True)


def firefox(gateway, root, certutil, url):
    browser = Browser(url, root, gateway.root / "ca.pem", certutil)
    try:
        browser.call(browser.session + "/url", {"url": gateway.origin + "/web.html#gw-ports-production"})
        browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')")
        browser.login("denied", gateway.users["denied"])
        browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('không có quyền')")
        browser.login("reader", gateway.users["reader"])
        browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')")
        return browser
    except BaseException:
        browser.close()
        raise


def test_case(manager, runtime, lab, source, count, permission_only, browser_options):
    low_memory = count == 2
    with tempfile.TemporaryDirectory(prefix="p3id-", dir="/tmp") as directory:
        root = Path(directory)
        root.chmod(0o755)
        web = root / "manager"
        web.mkdir(mode=0o700)
        gateway = SplitGateway(web, manager, lab, source, "", low_memory=low_memory, ttl=90, idle=60,
                               host="127.0.0.1", start_runtime=False, production_ports=True)
        endpoint, runtime_vault, manager_vault, probes, outsider = provision(root, gateway)
        with Worker(runtime, source, root, count, int(low_memory)) as worker:
            initial = worker.call("start")
            gateway.start()
            browser = None
            try:
                assert initial["time_namespace"] == run_probe(MANAGER, True, "clock", root)
                print(json.dumps({"runtime": initial["identity"], "manager": gateway.identity,
                                  "time_namespace_shared": True, "ethernet": count}), flush=True)
                if count == 1:
                    check_permissions(root, lab, endpoint, runtime_vault, manager_vault, probes, outsider)
                if permission_only:
                    assert not worker.call("stop")["socket_retained"]
                    return
                assert gateway.request(API)[0] == 401
                assert gateway.request(API, cookie=gateway.login("denied"))[0] == 403
                if browser_options:
                    browser = firefox(gateway, root, *browser_options)
                # Firefox and API probes use independent login sessions.
                cookie = gateway.login("operator")
                snap, _ = wait_for(gateway, cookie, lambda status, _: status == 200)
                assert snap["source"] == "production_runtime" and snap["identity"]["runtime_epoch"] == initial["epoch"]
                assert snap["provenance"]["ready_for_control"] is False
                rows = ports(snap)
                assert sum(row["identity_verified"] for row in rows.values()) == count
                assert all(address not in json.dumps(snap) for address in worker.call("addresses"))
                began = time.monotonic()
                flags = worker.call("down")["flags"]
                assert "UP" in flags and "LOWER_UP" not in flags
                if browser:
                    browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Quản trị bật · Carrier mất link')", 3)
                    print(f"Firefox {count} Ethernet carrier_s={time.monotonic() - began:.3f}", flush=True)
                down, _ = wait_for(gateway, cookie, lambda status, payload: status == 200 and
                                   ports(payload["snapshot"])["eth_primary"]["carrier"] == "down", 3)
                assert ports(down)["eth_primary"]["admin_up"] and ports(down)["eth_primary"]["identity_verified"]
                if count == 2:
                    assert ports(down)["eth_secondary"]["carrier"] == "up"
                stopped = worker.call("kill" if low_memory else "stop")
                assert stopped["socket_retained"] is low_memory
                wait_for(gateway, cookie, lambda status, _: status == 503, 3)
                if browser:
                    browser.wait("return !document.querySelector('#gwBody')?.textContent.includes('eth_primary')", 3)
                reopened = worker.call("start")
                assert reopened["epoch"] != initial["epoch"]
                current, recovery = wait_for(gateway, cookie, lambda status, payload: status == 200 and
                                             payload["snapshot"]["identity"]["runtime_epoch"] == reopened["epoch"])
                assert current["identity"]["profile_hash"] == snap["identity"]["profile_hash"]
                if browser:
                    browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')", 3)
                print(f"HTTPS {count} Ethernet low_memory={low_memory} recovery_s={recovery:.3f}", flush=True)
                if low_memory:
                    gateway.close()
                    gateway.start()
                    assert gateway.request(API, cookie=cookie)[0] == 401
                    if browser:
                        browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')")
                        browser.login("reader", gateway.users["reader"])
                        browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')")
                    print("Manager restart invalidated prior Web session", flush=True)
                assert not worker.call("stop")["socket_retained"]
            finally:
                try:
                    if browser:
                        browser.close()
                finally:
                    gateway.close()


def main(manager, runtime, lab, source):
    if os.geteuid() != 0 or os.environ.get("P3_SPLIT_UID_TEST") != "1":
        print("requires opt-in root launcher in a disposable VMware fixture")
        return 77
    info = Path("/proc/self/ns/net").stat()
    os.environ["P3_OUTSIDE_NETNS"] = f"{info.st_dev}:{info.st_ino}"
    permission_only = os.environ.get("P3_SPLIT_UID_PHASE") == "permissions"
    driver, certutil = os.environ.get("P3_GECKODRIVER_URL"), os.environ.get("P3_CERTUTIL")
    assert bool(driver) == bool(certutil)
    if driver:
        assert driver.startswith("http://127.0.0.1:")
    browser_options = (Path(certutil), driver) if driver else None
    for count in ((1,) if permission_only else (1, 2)):
        test_case(manager, runtime, lab, source, count, permission_only, browser_options)
    print("split UID fixture teardown complete", flush=True)
    return 0


if __name__ == "__main__":
    os.umask(0o077)
    if sys.argv[1] == "probe":
        kernel_probe(sys.argv[2], Path(sys.argv[3]))
    elif sys.argv[1] == "worker":
        runtime_worker(*map(Path, sys.argv[2:5]), int(sys.argv[5]), bool(int(sys.argv[6])))
    else:
        sys.exit(main(*map(Path, sys.argv[1:])))
