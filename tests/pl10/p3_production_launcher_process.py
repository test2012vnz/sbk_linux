"""Exercise the installed production supervisor, credentials, IPC, and HTTPS."""

import ctypes
import json
import os
from pathlib import Path
import runpy
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from p3_production_ports_test import API, ip, link, ports, runtime_inputs, setup_links, wait_for
from p3_split_uid_test import (IPC_GROUP, MANAGER, OUTSIDER, RUNTIME, SplitGateway,
                              check_permissions, firefox, proc_identity, run_probe)

SUPERVISOR = "libexec/sbk-edge/sbk-edge-supervisor.py"
PROVISIONER = "libexec/sbk-edge/sbk-edge-provision.py"
RUNTIME_BINARY = "bin/sbk-edge-runtime-production"
MANAGER_BINARY = "bin/sbk-edge-manager-web"


def write_json(path, value):
    path.write_text(json.dumps(value))
    path.chmod(0o600)


def provision(root, source, install, lab, count, *, web_page=None, gateway_type=SplitGateway,
              lan=None, low_memory=None):
    if low_memory is None:
        low_memory = count == 2
    deployed = root / "deployment"
    deployed.mkdir(mode=0o755)
    seed = root / "seed"
    seed.mkdir(mode=0o700)
    host, interface = lan or ("127.0.0.1", None)
    gateway = gateway_type(seed, install / MANAGER_BINARY, lab, source, "", low_memory=low_memory,
                           ttl=90, idle=60, host=host, lan_interface=interface, start_runtime=False,
                           production_ports=True, web_page=web_page)
    hardware, ipc_config = runtime_inputs(root, source, count, low_memory)
    ipc = json.loads(ipc_config.read_text())
    rpc = deployed / "rpc"
    manager = deployed / "manager"
    keys = manager / "keys"
    ipc.update(endpoint_directory=str(rpc), secret_key_file=str(deployed / "runtime/keys/server.secret"),
               manager_public_key_file=str(deployed / "runtime/keys/allowed.public"))
    write_json(ipc_config, ipc)
    gateway.settings["runtime"].update(endpoint_directory=str(rpc), secret_key_file=str(keys / "allowed.secret"),
                                       public_key_file=str(keys / "allowed.public"), server_key_file=str(keys / "server.public"))
    for name in ("tls_cert_file", "tls_key_file", "auth_file", "web_file"):
        gateway.settings[name] = str(manager / Path(gateway.settings[name]).name)
    write_json(gateway.config, gateway.settings)

    directories = (
        ("runtime", RUNTIME, IPC_GROUP, 0o700), ("runtime/keys", RUNTIME, IPC_GROUP, 0o700),
        ("rpc", RUNTIME, IPC_GROUP, 0o750), ("manager", MANAGER, MANAGER, 0o700),
        ("manager/keys", MANAGER, MANAGER, 0o700), ("manager/probe-keys", MANAGER, MANAGER, 0o700),
        ("manager/work", MANAGER, MANAGER, 0o700),
        ("peer-keys", OUTSIDER, OUTSIDER, 0o700), ("status", 0, 0, 0o700),
    )
    entries = [dict(kind="directory", path=name, uid=uid, gid=gid, mode=mode)
               for name, uid, gid, mode in directories]
    for parent, uid, gid, inputs in (
        ("runtime", RUNTIME, IPC_GROUP, [hardware, ipc_config]),
        ("runtime/keys", RUNTIME, IPC_GROUP, [seed / "keys" / name for name in ("server.secret", "allowed.public")]),
        ("manager", MANAGER, MANAGER, [seed / name for name in ("service.json", "tls.key", "tls.pem", "ca.pem", "users.json", "web.html")]),
        ("manager/keys", MANAGER, MANAGER, [seed / "keys" / name for name in ("allowed.secret", "allowed.public", "server.public")]),
        ("manager/probe-keys", MANAGER, MANAGER, [seed / "keys" / name for name in ("allowed.secret", "allowed.public", "server.public", "wrong-server.public")]),
        ("peer-keys", OUTSIDER, OUTSIDER, [seed / "keys" / name for name in ("unknown.secret", "unknown.public", "server.public")]),
    ):
        for file in inputs:
            entries.append(dict(kind="file", path=f"{parent}/{file.name}", source=str(file), uid=uid, gid=gid,
                                mode=0o644 if file.name in ("tls.pem", "ca.pem", "web.html") else 0o600,
                                policy="immutable"))
    manifest = root / "manifest.json"
    write_json(manifest, dict(schema_version=1, root=str(deployed), entries=entries))
    for run in range(2):
        result = subprocess.check_output([sys.executable, "-I", "-B", install / PROVISIONER, manifest], timeout=10)
        assert json.loads(result)["event"] == "provisioned"
        if run == 0:
            identity = (deployed / "identity.json").read_bytes()
        else:
            assert (deployed / "identity.json").read_bytes() == identity
    shutil.rmtree(seed)
    gateway.root = manager

    status = deployed / "status/services.json"
    deployment_file = root / "production.json"
    write_json(deployment_file, {
        "schema_version": 1, "status_file": str(status),
        "services": [
            {"id": "runtime", "command": [str(install / RUNTIME_BINARY), "--hardware-config",
                                         str(deployed / "runtime/hardware.json"), "--ipc-config",
                                         str(deployed / "runtime/runtime-ipc.json")],
             "credentials": {"uid": RUNTIME, "gid": IPC_GROUP}},
            {"id": "manager-web", "command": [str(install / MANAGER_BINARY), "--config", str(manager / "service.json")],
             "credentials": {"uid": MANAGER, "gid": MANAGER, "groups": [IPC_GROUP]}},
        ],
    })
    return gateway, deployed, status, [sys.executable, "-I", "-B", install / SUPERVISOR,
                                      "--run-production-ports", deployment_file]


def rejected(command):
    result = subprocess.run(command, capture_output=True, timeout=4)
    assert result.returncode == 1 and not result.stdout, (result.returncode, result.stdout, result.stderr)
    assert json.loads(result.stderr)["event"] == "production_supervision_failed"


def bad_inputs(command, status, install, deployed):
    path = command[-1]
    path.chmod(0o666)
    rejected(command)
    path.chmod(0o600)
    alias = path.parent / "alias.json"
    alias.symlink_to(path)
    rejected([*command[:-1], alias])
    for item, bad, normal in ((install / MANAGER_BINARY, 0o777, 0o755),
                              (deployed / "rpc", 0o770, 0o750),
                              (deployed / "manager/keys/allowed.secret", 0o640, 0o600)):
        item.chmod(bad)
        rejected(command)
        item.chmod(normal)
    assert not status.exists() and not (deployed / "rpc/query.sock").exists()
    print("production CLI rejected writable/symlink deployment and invalid binary, vault, and IPC modes", flush=True)


def no_privileged_child(command, status):
    with tempfile.TemporaryFile() as log:
        process = subprocess.Popen([sys.executable, "-B", __file__, "no-setpcap", *command[3:]],
                                   stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        try:
            for name in ("runtime", "manager-web"):
                state = await_state(process, status, name, lambda item: item["last_exit"] == 126)
                assert state["pid"] is None and not state["ready"]
        finally:
            process.terminate()
            assert process.wait(timeout=15) == 0
        log.seek(0)
        events = [json.loads(line)["event"] for line in log]
        assert events.count("service_start_failed") == 2 and "service_started" not in events
    print("credential setup failure prevented both execs", flush=True)


def run_without_setpcap():
    kernel = ctypes.CDLL(None, use_errno=True)
    header = (ctypes.c_uint32 * 2)(0x20080522, 0)
    caps = (ctypes.c_uint32 * 6)()
    assert kernel.capget(header, caps) == 0
    for field in range(3):
        caps[field] &= ~(1 << 8)
    assert kernel.capset(header, caps) == 0
    sys.argv = sys.argv[2:]
    runpy.run_path(sys.argv[0], run_name="__main__")


def await_state(process, status, name, accepts, timeout=12):
    until = time.monotonic() + timeout
    state = None
    while time.monotonic() < until and process.poll() is None:
        if status.exists():
            state = json.loads(status.read_text())["services"][name]
            if accepts(state):
                return state
        time.sleep(0.05)
    raise AssertionError((name, process.poll(), state))


def assert_parent(process, state, uid, shared=False):
    pid = state["pid"]
    identifiers = dict(line.split(":", 1) for line in Path(f"/proc/{pid}/status").read_text().splitlines() if ":" in line)
    assert int(identifiers["PPid"]) == process.pid
    return proc_identity(pid, uid, shared)


def wait_https(gateway):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        try:
            assert gateway.request(API)[0] == 401
            return
        except ConnectionRefusedError:
            time.sleep(0.1)
    raise AssertionError("Manager HTTPS did not start")


def flow(process, status, gateway, deployed, runtime, manager, count, browser_options):
    cookie = gateway.login("operator")
    assert gateway.request(API, cookie=gateway.login("denied"))[0] == 403
    browser = firefox(gateway, deployed, *browser_options) if browser_options else None
    try:
        epoch = runtime["status"]["runtime_epoch"]
        snap, _ = wait_for(gateway, cookie, lambda code, _: code == 200)
        rows = ports(snap)
        assert snap["source"] == "production_runtime" and snap["identity"]["runtime_epoch"] == epoch
        assert snap["provenance"]["ready_for_control"] is False
        assert sum(row["identity_verified"] for row in rows.values()) == count
        begins = time.monotonic()
        ip("link", "set", "bootpeer0", "down")
        assert "UP" in link("booteth0")["flags"] and "LOWER_UP" not in link("booteth0")["flags"]
        if browser:
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Quản trị bật · Carrier mất link')", 3)
            print(f"Firefox {count} Ethernet carrier_s={time.monotonic() - begins:.3f}", flush=True)
        down, _ = wait_for(gateway, cookie, lambda code, doc: code == 200 and
                           ports(doc["snapshot"])["eth_primary"]["carrier"] == "down", 3)
        assert ports(down)["eth_primary"]["admin_up"] and ports(down)["eth_primary"]["identity_verified"]
        if count == 2:
            assert ports(down)["eth_secondary"]["carrier"] == "up"
            os.kill(runtime["pid"], signal.SIGSTOP)
            ip("link", "set", "booteth0", "down")
            ip("link", "set", "booteth0", "name", "heldeth0")
            os.kill(runtime["pid"], signal.SIGKILL)
            assert (deployed / "rpc/query.sock").is_socket()
            wait_for(gateway, cookie, lambda code, _: code == 503, 5)
            if browser:
                browser.wait("return !document.querySelector('#gwBody')?.textContent.includes('eth_primary')", 3)
            ip("link", "set", "heldeth0", "name", "booteth0")
            ip("link", "set", "booteth0", "up")
        else:
            os.kill(runtime["pid"], signal.SIGTERM)
        reopened = await_state(process, status, "runtime", lambda item: item["ready"] and
                               item["status"]["runtime_epoch"] != epoch)
        assert_parent(process, reopened, RUNTIME)
        assert reopened["pid"] != runtime["pid"] and reopened["restarts"] > runtime["restarts"]
        current, recovery = wait_for(gateway, cookie, lambda code, doc: code == 200 and
                                     doc["snapshot"]["identity"]["runtime_epoch"] == reopened["status"]["runtime_epoch"])
        assert current["identity"]["profile_hash"] == snap["identity"]["profile_hash"]
        assert json.loads(status.read_text())["services"]["manager-web"]["pid"] == manager["pid"]
        if browser:
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')", 3)
        print(f"supervised Runtime restart {count} Ethernet recovery_s={recovery:.3f} manager_pid_unchanged=true", flush=True)
        if count == 2:
            os.kill(manager["pid"], signal.SIGTERM)
            web = await_state(process, status, "manager-web", lambda item: item["pid"] not in (None, manager["pid"]) and
                              item["status"].get("started"))
            assert_parent(process, web, MANAGER, shared=True)
            wait_https(gateway)
            assert gateway.request(API, cookie=cookie)[0] == 401
            if browser:
                browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')")
                browser.login("reader", gateway.users["reader"])
                browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')")
            print("supervised Manager restart invalidated the old session", flush=True)
    finally:
        if browser:
            browser.close()


def exercise(root, source, install, lab, count, permissions_only, browser_options):
    case = root / f"eth{count}"
    case.mkdir(mode=0o755)
    gateway, deployed, status, command = provision(case, source, install, lab, count)
    if count == 1:
        bad_inputs(command, status, install, deployed)
        no_privileged_child(command, status)
    with (case / "supervisor.log").open("w+b") as log:
        process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        observed_pids = set()
        try:
            runtime = await_state(process, status, "runtime", lambda item: item["ready"])
            manager = await_state(process, status, "manager-web", lambda item: item["status"].get("started"))
            observed_pids.update((runtime["pid"], manager["pid"]))
            print(json.dumps({"supervisor": process.pid, "runtime": assert_parent(process, runtime, RUNTIME),
                              "manager": assert_parent(process, manager, MANAGER, shared=True), "ethernet": count}), flush=True)
            assert not manager["ready"]
            wait_https(gateway)
            assert (deployed / "manager/work/uploads/tmp").is_dir()
            if count == 1:
                rejected(command)
                assert run_probe(RUNTIME, False, "clock", root) == run_probe(MANAGER, True, "clock", root)
                check_permissions(root, lab, deployed / "rpc", deployed / "runtime/keys", deployed / "manager/keys",
                                  deployed / "manager/probe-keys", deployed / "peer-keys")
            if not permissions_only:
                flow(process, status, gateway, deployed, runtime, manager, count, browser_options)
        finally:
            if process.poll() is None:
                process.terminate()
            try:
                result = process.wait(timeout=15)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=3)
                raise
            finally:
                log.seek(0)
                for entry in log.read().decode().splitlines():
                    event = json.loads(entry)
                    if event.get("event") == "service_started":
                        observed_pids.add(event["pid"])
                    assert "Error 13 creating path" not in entry
                    print(entry, flush=True)
            assert result == 0
            assert all(not Path(f"/proc/{pid}").exists() for pid in observed_pids)
            assert not (deployed / "rpc/query.sock").exists()
            assert all(not state["ready"] and state["pid"] is None
                       for state in json.loads(status.read_text())["services"].values())


def main(install, lab, source):
    if os.geteuid() != 0 or os.environ.get("P3_LAUNCHER_TEST") != "1" or not install.is_dir():
        print("requires the installed prefix in an isolated, opt-in Linux fixture")
        return 77
    assert lab.is_file()
    permissions_only = os.environ.get("P3_LAUNCHER_PHASE") == "permissions"
    driver, certutil = os.environ.get("P3_GECKODRIVER_URL"), os.environ.get("P3_CERTUTIL")
    assert bool(driver) == bool(certutil)
    if driver:
        assert driver.startswith("http://127.0.0.1:")
    browser_options = (Path(certutil), driver) if driver else None
    assert os.environ.get("P3_OUTSIDE_NETNS")
    with tempfile.TemporaryDirectory(prefix="p3-launcher-", dir=os.environ["P3_LAUNCHER_FIXTURE_ROOT"]) as directory:
        root = Path(directory)
        root.chmod(0o755)
        target = root / "install"
        for relative in (SUPERVISOR, PROVISIONER, MANAGER_BINARY, RUNTIME_BINARY):
            copied = target / relative
            copied.parent.mkdir(parents=True, exist_ok=True, mode=0o755)
            shutil.copyfile(install / relative, copied)
            copied.chmod(0o755)
        for count in ((1,) if permissions_only else (1, 2)):
            setup_links()
            try:
                exercise(root, source, target, lab, count, permissions_only, browser_options)
            finally:
                for name in ("bootpeer0", "bootpeer1"):
                    ip("link", "delete", name)
    print("production launch fixture teardown complete", flush=True)
    return 0


if __name__ == "__main__":
    os.umask(0o022)
    if sys.argv[1] == "no-setpcap":
        run_without_setpcap()
        sys.exit(0)
    install = Path(os.environ.get("P3_LAUNCHER_INSTALL", "/nonexistent"))
    sys.exit(main(install, *map(Path, sys.argv[1:])))
