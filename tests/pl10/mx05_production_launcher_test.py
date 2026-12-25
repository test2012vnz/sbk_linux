"""Test installed production MX05 with a separate lab EVN IPC publisher."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import shutil
import signal
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from mx05_web_test import ACK, CURRENT, current, filled_alarm_volume, token
from p3_production_launcher_process import (MANAGER_BINARY, PROVISIONER, RUNTIME_BINARY, SUPERVISOR,
                                          await_state, provision, rejected, wait_https, write_json)
from p3_production_ports_test import setup_links
from p3_split_uid_test import CAPABILITIES, IPC_GROUP, MANAGER, RUNTIME, credentials, metadata
from runtime_polling_test import cleanup, command, event


OWNER = 23103
OWNER_BINARY = "bin/sbk-edge-manager-config"


def provision_mx05(root, source, install, lab, *, native=False, **network):
    html = root / "test.html"
    html.write_text("<!doctype html><title>Installed MX05 API test</title>")
    gateway, deployed, status, launch = provision(root, source, install, lab, 1, web_page=html,
                                                  low_memory=True if native else None, **network)
    alarm = deployed / "alarm"
    alarm.mkdir(mode=0o755)
    index = root / "mx05-provision.json"
    seed = root / "mx05-key-seed"
    seed.mkdir(mode=0o700)
    for directory in (seed / "evn", seed / "alarm"):
        directory.mkdir(mode=0o700)
        if directory.name == "alarm" or not native:
            subprocess.run([lab, "keys", directory], check=True, capture_output=True, timeout=5)
    subprocess.run([lab, "telemetry-key", seed / "evn"], check=True, capture_output=True, timeout=5)
    table = []
    for name, uid, gid, mode in (("evn/rpc", RUNTIME, IPC_GROUP, 0o750), ("evn/keys", RUNTIME, IPC_GROUP, 0o700),
                                 ("alarm/rpc", OWNER, OWNER, 0o750), ("alarm/keys", OWNER, OWNER, 0o700),
                                 ("alarm/state", OWNER, OWNER, 0o700), ("manager/alarm-keys", MANAGER, MANAGER, 0o700)):
        (deployed / name).parent.mkdir(mode=0o755, exist_ok=True)
        table.append(dict(kind="directory", path=name, uid=uid, gid=gid, mode=mode))

    def copy(folder, filename, input_path, uid, gid):
        name = f"{folder}/{filename}"
        table.append(dict(kind="file", path=name, source=str(input_path), uid=uid, gid=gid,
                          mode=0o600, policy="immutable"))
        return str(deployed / name)

    if native:
        peer_key = copy("runtime/keys", "mx05.public", seed / "evn/connector.public", RUNTIME, IPC_GROUP)
    else:
        for name in ("server.secret", "connector.public", "allowed.public", "denied.public"):
            copy("evn/keys", name, seed / "evn" / name, RUNTIME, IPC_GROUP)
    telemetry = {"endpoint_directory": str(deployed / ("rpc" if native else "evn/rpc"))}
    web_client = {"endpoint_directory": str(alarm / "rpc")}
    for field, key, web_key in (("secret_key_file", "connector.secret", "allowed.secret"),
                                ("public_key_file", "connector.public", "allowed.public"),
                                ("server_key_file", "server.public", "server.public")):
        key_source = deployed / "manager/keys/server.public" if native and field == "server_key_file" else seed / "evn" / key
        telemetry[field] = copy("alarm/keys", f"evn-{key}", key_source, OWNER, OWNER)
        web_client[field] = copy("manager/alarm-keys", web_key, seed / "alarm" / web_key, MANAGER, MANAGER)
    server = {"endpoint_directory": web_client["endpoint_directory"],
              "secret_key_file": copy("alarm/keys", "server.secret", seed / "alarm/server.secret", OWNER, OWNER),
              "web_public_key_file": copy("alarm/keys", "web.public", seed / "alarm/allowed.public", OWNER, OWNER)}
    write_json(index, {"schema_version": 1, "root": str(deployed), "entries": table})
    for _ in range(2):
        subprocess.run([sys.executable, "-I", "-B", install / PROVISIONER, index], check=True, capture_output=True, timeout=5)
    shutil.rmtree(seed)
    if native:
        runtime_ipc = deployed / "runtime/runtime-ipc.json"
        write_json(runtime_ipc, json.loads(runtime_ipc.read_text()) | {"telemetry_public_key_file": peer_key,
                   "polling_catalog_file": str(deployed / "evn/catalog.json"),
                   "polling_config_file": str(deployed / "evn/desired.json"), "polling_revision": 17})

    settings = deployed / "manager/service.json"
    write_json(settings, json.loads(settings.read_text()) | {"mx05": web_client})
    owner_settings = alarm / "production.json"
    database = alarm / "state/alarms.db"
    write_json(owner_settings, {"schema_version": 1, "ipc": server,
                               "mx05": {"store": str(database), "telemetry": telemetry,
                                        "web_actors": {"operator": 12, "admin": 23}}})
    os.chown(owner_settings, 0, OWNER)
    owner_settings.chmod(0o640)
    authority = Path(launch[-1])
    manifest = json.loads(authority.read_text())
    manifest["services"][1]["credentials"]["groups"].append(OWNER)
    manifest["services"].append({"id": "manager-config", "command": [str(install / OWNER_BINARY),
                                  "--mx05-config", str(owner_settings)], "credentials": {
                                      "uid": OWNER, "gid": OWNER, "groups": [IPC_GROUP]}})
    write_json(authority, manifest)
    return gateway, launch, status, database, deployed / "evn"


@contextmanager
def publish_evn(lab, evn, source):
    local_lab = evn.parent / "fixture-publisher"
    shutil.copyfile(lab, local_lab)
    local_lab.chmod(0o755)
    hardware = evn / "lab.hardware.json"
    shutil.copyfile(source / "configs/lab/lab-2rs485-2eth.hardware.json", hardware)
    hardware.chmod(0o644)
    process = subprocess.Popen([*credentials(RUNTIME), local_lab, "serve-256mib-telemetry", evn / "rpc",
                                evn / "keys", hardware], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, bufsize=0)
    stop, high = threading.Event(), threading.Event()

    def publish():
        sequence = 0
        while not stop.is_set():
            sequence += 1
            now = time.monotonic_ns()
            fields = [[0, None, None, None] for _ in range(12)]
            fields[1] = [1, 80 if high.is_set() else 65, now, now]  # EVN production kW
            snapshot = {"epoch": [2] + [0] * 15, "site_revision": 1, "sequence": sequence,
                        "captured_ns": now, "max_age_ms": 800, "max_skew_ms": 0, "fields": fields,
                        "limit": [0, None, None, None], "fault": False, "enable_applied": False}
            assert command(process, "telemetry " + json.dumps(snapshot), "telemetry_offered")["published"]
            stop.wait(0.10)

    try:
        event(process, "listening")
        assert command(process, "start", "runtime_started")["started"]
        with ThreadPoolExecutor(max_workers=1) as worker:
            result = worker.submit(publish)
            try:
                yield high
            finally:
                stop.set()
                result.result(timeout=6)
    finally:
        cleanup(process)


def check_identity(pid, uid, groups):
    data = dict(line.split(":", 1) for line in Path(f"/proc/{pid}/status").read_text().splitlines() if ":" in line)
    assert data["Uid"].split() == data["Gid"].split() == [str(uid)] * 4
    assert set(map(int, data["Groups"].split())) == set(groups)
    assert all(int(data[field], 16) == 0 for field in CAPABILITIES)
    assert data["NoNewPrivs"].strip() == "1"


def alarm_flow(launcher, status, gateway, database, high):
    owner = await_state(launcher, status, "manager-config", lambda item: item["status"].get("mx05_ready"))
    web = await_state(launcher, status, "manager-web", lambda item: item["status"].get("started"))
    runtime = await_state(launcher, status, "runtime", lambda item: item["ready"])
    check_identity(owner["pid"], OWNER, [IPC_GROUP])
    check_identity(web["pid"], MANAGER, [IPC_GROUP, OWNER])
    wait_https(gateway)
    assert gateway.request(CURRENT)[0] == 401
    reader, operator, admin = (gateway.login(user) for user in ("reader", "operator", "admin"))
    assert current(gateway, reader, lambda row: row["production_kw"] == 65)["active"] is None
    high.set()
    first = current(gateway, reader, lambda row: row["active"] is not None)
    first_token = token(first)
    assert gateway.request(ACK, "POST", reader, first_token)[0] == 403
    probe = subprocess.check_output(["setpriv", f"--reuid={MANAGER}", f"--regid={MANAGER}",
                                    f"--groups={IPC_GROUP},{OWNER}", "--no-new-privs", sys.executable, "-B",
                                    Path(__file__).with_name("p3_split_uid_test.py"), "probe", "read", database],
                                    text=True, timeout=5)
    assert probe.strip() == "EACCES"
    metadata(database, OWNER, OWNER, 0o600)
    with filled_alarm_volume(database.parent):
        code, _, body = gateway.request(ACK, "POST", operator, first_token)
        assert code == 503 and body["error"]["code"] == "manager_unavailable"
        assert current(gateway, reader)["active"] == first["active"]
        print(json.dumps({"case": "store_full", "http": code, "free_blocks": os.statvfs(database.parent).f_bavail}), flush=True)
    with ThreadPoolExecutor(max_workers=2) as workers:
        calls = [workers.submit(gateway.request, ACK, "POST", cookie, first_token) for cookie in (operator, admin)]
        outcomes = [item.result()[2]["result"] for item in calls]
    assert sorted(outcomes) == ["acknowledged", "already_acknowledged"]
    actor = 12 if outcomes[0] == "acknowledged" else 23
    with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as query:
        before = query.execute("SELECT last_id, ack_actor, ack_mono_ms FROM alarm_state").fetchone()
    assert before[:2] == (first_token["occurrence_id"], actor) and before[2] > 0

    for stop in (signal.SIGTERM, signal.SIGKILL):
        os.kill(owner["pid"], stop)
        new_owner = await_state(launcher, status, "manager-config", lambda item: item["status"].get("mx05_ready") and
                                item["pid"] != owner["pid"] and item["restarts"] > owner["restarts"])
        check_identity(new_owner["pid"], OWNER, [IPC_GROUP])
        after = current(gateway, reader, lambda row: row["manager_epoch"] != first_token["manager_epoch"])
        assert after["active"] == first["active"] | {"acknowledged": True}
        assert gateway.request(ACK, "POST", admin, first_token)[0] == 409
        time.sleep(0.55)
        assert gateway.request(ACK, "POST", admin, token(after))[::2] == (200, {"result": "already_acknowledged"})
        running = json.loads(status.read_text())["services"]
        assert running["runtime"]["pid"] == runtime["pid"] and running["manager-web"]["pid"] == web["pid"]
        print(json.dumps({"case": "manager_restart", "signal": stop.name, "old_pid": owner["pid"],
                          "pid": new_owner["pid"], "occurrence": before[0], "actor": actor, "stale": 409,
                          "duplicate": 200, "runtime_pid": runtime["pid"], "web_pid": web["pid"]}), flush=True)
        owner = new_owner
    return before


def main(install, lab, source):
    if os.geteuid() != 0 or os.environ.get("P3_LAUNCHER_TEST") != "1" or not install.is_dir():
        return 77
    os.umask(0o022)
    setup_links()
    with tempfile.TemporaryDirectory(prefix="mx05-launcher-", dir="/run") as directory:
        root = Path(directory)
        root.chmod(0o755)
        target = root / "install"
        for relative in (SUPERVISOR, PROVISIONER, MANAGER_BINARY, RUNTIME_BINARY, OWNER_BINARY):
            output = target / relative
            output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(install / relative, output)
            output.chmod(0o755)
        gateway, launch, status, database, evn = provision_mx05(root, source, target, lab)
        database.parent.chmod(0o750)
        rejected(launch)
        database.parent.chmod(0o700)
        database.symlink_to(evn / "lab.hardware.json")
        rejected(launch)
        database.unlink()
        subprocess.run(["mount", "-t", "tmpfs", "-o", f"size=2m,mode=0700,uid={OWNER},gid={OWNER}", "tmpfs",
                        database.parent], check=True, timeout=5)
        try:
            with publish_evn(lab, evn, source) as high, tempfile.TemporaryFile() as log:
                process = subprocess.Popen(launch, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
                try:
                    before = alarm_flow(process, status, gateway, database, high)
                finally:
                    if process.poll() is None:
                        process.terminate()
                    try:
                        assert process.wait(timeout=15) == 0
                    finally:
                        log.seek(0)
                        print(log.read().decode(), end="", flush=True)
                with closing(sqlite3.connect(database.as_uri() + "?mode=ro", uri=True)) as query:
                    assert query.execute("PRAGMA integrity_check").fetchone() == ("ok",)
                    assert query.execute("SELECT last_id, ack_actor, ack_mono_ms FROM alarm_state").fetchone() == before
                print(json.dumps({"case": "sqlite_readback", "occurrence": before[0], "actor": before[1],
                                  "ack_mono_ms": before[2], "integrity": "ok"}), flush=True)
                assert all(state["pid"] is None for state in json.loads(status.read_text())["services"].values())
        finally:
            subprocess.run(["umount", database.parent], check=True, timeout=5)
    print("MX05_PRODUCTION_LAUNCHER_PASS", flush=True)
    return 0


if __name__ == "__main__":
    arguments = list(map(Path, sys.argv[1:]))
    if len(arguments) == 2:
        arguments.insert(0, Path(os.environ.get("P3_LAUNCHER_INSTALL", "/nonexistent")))
    sys.exit(main(*arguments))
