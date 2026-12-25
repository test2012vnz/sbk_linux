"""Horus WAN HTTPS and read-only port IPC on a disposable VMware LAN."""

from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import signal
import ssl
import subprocess
import sys
import tempfile
import time

from capabilities_process_test import line
from horus_ota_http_test import LAN, ORIGIN, login, request
from https_lan_test import link_pair, network, net_id, run_ip
from https_test import openssl


CAPABILITIES = "/api/v2/hardware/capabilities"
WAN = "/api/v2/network/wan"
RUNTIME_UID = 1102


def write_json(path, value):
    path.write_text(json.dumps(value), encoding="utf-8")


@contextmanager
def service(command):
    child = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0, start_new_session=True)
    try:
        yield child
    finally:
        requested = child.poll() is None
        if requested:
            os.killpg(child.pid, signal.SIGTERM)
        try:
            _, diagnostic = child.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            os.killpg(child.pid, signal.SIGKILL)
            child.communicate(timeout=5)
            raise
        assert child.returncode in ((0, -signal.SIGTERM) if requested else (0,)), (
            child.returncode, diagnostic.decode(errors="replace"))


def wait_snapshot(context, cookie, predicate):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        status, _, raw = request(context, "GET", CAPABILITIES, cookie=cookie)
        body = json.loads(raw)
        if predicate(status, body):
            return body
        time.sleep(0.55)
    raise AssertionError((status, body))


def check(rootfs, binaries, source):
    assert os.geteuid() == 0 and net_id() != net_id("/proc/1/ns/net")
    with tempfile.TemporaryDirectory(prefix="horus-wan-reuse-", dir="/run") as name, network() as (pid, enter):
        root = Path(name)
        root.chmod(0o755)
        area = Path("/mnt")
        keys = root / "keys"
        rpc = root / "rpc"
        web = root / "web"
        page = root / "page"
        for directory in (keys, rpc, web, page):
            directory.mkdir(mode=0o700)
        rpc.chmod(0o750)
        os.chown(rpc, RUNTIME_UID, RUNTIME_UID)
        page.chmod(0o755)
        (page / "horus-ota.html").write_text("<!doctype html><title>Horus WAN test</title>", encoding="utf-8")
        (page / "horus-ota.html").chmod(0o644)

        def execute(executable, *arguments, unprivileged=False, runtime_group=False):
            bind = ["bwrap", "--ro-bind", str(rootfs), "/", "--bind", name, str(area),
                    "--ro-bind", str(binaries), "/build-home", "--proc", "/proc", "--dev", "/dev",
                    "--tmpfs", "/usr/share", "--ro-bind", str(page), "/usr/share/sbk-edge",
                    "--die-with-parent", "--chdir", str(area), "--setenv", "LD_LIBRARY_PATH", "/build-home/modbus"]
            drop = []
            if unprivileged:
                drop = ["/usr/bin/setpriv", f"--reuid={RUNTIME_UID}", f"--regid={RUNTIME_UID}", "--clear-groups", "--no-new-privs"]
            elif runtime_group:
                drop = ["/usr/bin/setpriv", f"--groups={RUNTIME_UID}"]
            return [*enter, *bind, *drop, str(Path("/build-home") / executable), *map(str, arguments)]

        link_pair("eth1", LAN, "testclient", "192.0.2.2", pid, enter)
        link_pair("eth0", "198.51.100.1", "testpeer", "198.51.100.2", pid, enter)
        hardware = source / "board_profiles/sbk-edge-horus/hardware.ota-bench.json"
        (root / "hardware.json").write_bytes(hardware.read_bytes())
        (root / "hardware.json").chmod(0o644)
        subprocess.run(execute("sbk-edge-ipc-lab", "keys", area / "keys"), check=True, timeout=5)
        web_keys = web / "keys"
        web_keys.mkdir(mode=0o700)
        for key_file in ("allowed.secret", "allowed.public", "server.public"):
            shutil.copyfile(keys / key_file, web_keys / key_file)
        runtime_config = root / "runtime.json"
        runtime_options = {"schema_version": 1, "endpoint_directory": str(area / "rpc"),
                           "resource_profile": "low_memory_256_mib",
                           "manager_public_key_file": str(area / "keys/allowed.public"),
                           "secret_key_file": str(area / "keys/server.secret")}
        write_json(runtime_config, runtime_options)
        os.chown(runtime_config, RUNTIME_UID, RUNTIME_UID)
        for item in keys.iterdir():
            os.chown(item, RUNTIME_UID, RUNTIME_UID)
        os.chown(keys, RUNTIME_UID, RUNTIME_UID)

        cert, key = web / "tls.pem", web / "tls.key"
        openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-addext", f"subjectAltName=IP:{LAN}",
                "-subj", "/CN=Horus WAN test", "-days", "1", "-out", cert, "-keyout", key)
        cert.chmod(0o644)
        key.chmod(0o600)
        passwords = {account: secrets.token_urlsafe(18) for account in ("admin", "viewer")}
        records = []
        for account, password in passwords.items():
            salt = secrets.token_bytes(16)
            records.append({"id": account, "role": account, "disabled": False, "salt_hex": salt.hex(),
                            "password_hash_hex": hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 600000).hex()})
        write_json(web / "users.json", {"schema_version": 1, "users": records})
        options = {"secret_key_file": str(area / "web/keys/allowed.secret"),
                   "public_key_file": str(area / "web/keys/allowed.public"),
                   "server_key_file": str(area / "web/keys/server.public")}
        offline_owner = dict(options, endpoint_directory=str(area / "manager-ipc"))
        (root / "manager-ipc").mkdir(mode=0o750)
        web_settings = {"schema_version": 1, "listen_port": 443, "origin": ORIGIN, "session_ttl_seconds": 90,
                        "session_idle_seconds": 30, "lan": {"interface": "eth1", "address": LAN},
                        "tls_cert_file": str(area / "web/tls.pem"), "tls_key_file": str(area / "web/tls.key"),
                        "auth_file": str(area / "web/users.json"), "network_read": offline_owner, "wan_write": offline_owner,
                        "runtime": dict(options, endpoint_directory=str(area / "rpc"), capabilities_source="linux_observer",
                                        resource_profile="low_memory_256_mib")}
        write_json(web / "settings.json", web_settings)
        context = ssl.create_default_context(cafile=str(cert))
        with service(execute("sbk-edge-horus-web", "--config", area / "web/settings.json", runtime_group=True)) as server:
            assert line(server)["event"] == "starting"
            assert request(context, "GET", CAPABILITIES)[0] == 401
            viewer = login(context, "viewer", passwords["viewer"])
            assert request(context, "POST", WAN, cookie=viewer, origin=ORIGIN)[0] == 403
            admin = login(context, "admin", passwords["admin"])
            assert request(context, "POST", WAN, cookie=admin, origin="https://invalid.example")[0] == 403
            assert request(context, "GET", "/api/v1/ota/status", cookie=admin)[0] == 404
            wait_snapshot(context, admin, lambda status, body: status == 503)
            with service(execute("sbk-edge-runtime-service", "--horus-wan-ports", area / "hardware.json",
                                 area / "runtime.json", unprivileged=True)) as runtime:
                ready = line(runtime)
                assert ready["bootstrap_ready"] and not ready["ready_for_control"]
                current = wait_snapshot(context, admin, lambda status, body: status == 200)["snapshot"]
                assert current["source"] == "linux_observer"
                assert current["identity"]["runtime_epoch"] == ready["runtime_epoch"]
                assert all(row["status_usable"] for row in current["ports"] if row["kind"] == "ethernet")
                run_ip([], "link", "set", "testpeer", "down")
                wait_snapshot(context, admin, lambda status, body: status == 200 and any(
                    row["id"] == "eth_wan" and row["carrier"] == "down" for row in body["snapshot"]["ports"]))
            wait_snapshot(context, admin, lambda status, body: status == 503)
        print("Horus WAN HTTPS: TLS CA/SAN, auth/Origin, read-only IPC, carrier change and stale Runtime passed")


if __name__ == "__main__":
    os.umask(0o077)
    check(*(Path(value).resolve() for value in sys.argv[1:]))
