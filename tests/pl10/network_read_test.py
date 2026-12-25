"""Read a real ConfigOwner projection through Manager CURVE and verified HTTPS."""
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

from capabilities_process_test import command, line
from https_test import Gateway

ROUTE = "/api/v1/network"


def launch_owner(config, endpoint, keys, store, fixtures=None):
    arguments = [str(config), "serve-network-read", str(endpoint), str(keys), str(store), str(keys / "network-web.public")]
    if fixtures is not None:
        arguments.append(str(fixtures))
    owner = subprocess.Popen(
        arguments,
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
    )
    try:
        initial = line(owner)
        assert initial["event"] == "listening", initial
    except Exception as error:
        if owner.poll() is None:
            owner.kill()
        output, diagnostics = owner.communicate(timeout=5)
        raise AssertionError((str(error), output, diagnostics)) from None
    return owner


def stop_owner(owner):
    if owner.poll() is None:
        owner.stdin.write(b"quit\n")
        owner.stdin.flush()
    try:
        _, diagnostics = owner.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        owner.kill()
        owner.communicate(timeout=3)
        raise
    assert owner.returncode == 0, diagnostics


def peer_settings(endpoint, keys):
    return {"endpoint_directory": str(endpoint), "secret_key_file": str(keys / "network-web.secret"),
            "public_key_file": str(keys / "network-web.public"), "server_key_file": str(keys / "server.public")}


def snapshot(web, cookie):
    deadline = time.monotonic() + 5
    while True:
        status, headers, body = web.request(ROUTE, cookie=cookie)
        assert headers["cache-control"] == "no-store"
        assert body["schema_version"] == 1
        if status == 200:
            assert body["state"] == "snapshot" and body["error"] is None
            assert body["snapshot"]["observed_ipv4"] == {"state": "unavailable", "age_ns": None}
            return body["snapshot"]
        assert status in (429, 503, 504) and time.monotonic() < deadline, (status, body)
        time.sleep(0.5)


def ports(view):
    return {port["id"]: port for port in view["ports"]}


def main(web_binary, ipc_lab, config, source):
    with tempfile.TemporaryDirectory(prefix="sbk-net-api-", dir="/tmp") as temporary:
        root = Path(temporary)
        endpoint, keys, store, web_root = (root / name for name in ("rpc", "keys", "store", "web"))
        for directory in (endpoint, keys, store, web_root):
            directory.mkdir(mode=0o700)
        for action in ("keys", "network-reader-key"):
            subprocess.run([str(config), action, str(keys)], check=True, capture_output=True, timeout=5)
        owner = launch_owner(config, endpoint, keys, store)
        web = None
        try:
            subprocess.run([str(config), "probe-network-reader", str(endpoint), str(keys)],
                           check=True, capture_output=True, timeout=8)
            web = Gateway(web_root, web_binary, ipc_lab, source, "lab-1rs485-1eth", ttl=90, idle=50,
                          network_endpoint=peer_settings(endpoint, keys))
            assert web.request(ROUTE)[0] == 401
            denied = web.login("denied")
            assert web.request(ROUTE, cookie=denied)[0] == 403
            reader = web.login()
            assert web.request(ROUTE + "?unexpected=1", cookie=reader)[0] == 400
            status, headers, _ = web.request(ROUTE, "POST", cookie=reader)
            assert status == 405 and headers["allow"] == "GET"
            initial = snapshot(web, reader)
            assert ports(initial)["eth_wan"]["role"] == "wan"
            assert ports(initial)["eth_wan"]["desired_ipv4"] == {"mode": "dhcp"}
            assert ports(initial)["eth_lan"]["role"] == "lan"
            assert ports(initial)["eth_lan"]["desired_ipv4"]["address"] == "192.168.10.1"
            assert ports(initial)["eth_lan"]["desired_ipv4"]["prefix"] == 24
            for port in initial["ports"]:
                assert port["link"] == {"state": "unavailable", "age_ns": None, "admin_up": None, "carrier": None}
            serialized = json.dumps(initial)
            assert str(root) not in serialized and "labeth" not in serialized
            change = command(owner, "save-network")
            assert change["saved"], change
            saved = snapshot(web, reader)
            assert int(saved["revision"]) > int(initial["revision"])
            assert saved["generation"] != initial["generation"]
            assert ports(saved)["eth_lan"]["desired_ipv4"]["address"] == "192.168.10.2"
            old, owner = owner, None
            stop_owner(old)
            time.sleep(0.6)
            status, _, body = web.request(ROUTE, cookie=reader)
            assert status in (503, 504) and body["state"] == "unavailable" and body["snapshot"] is None
            owner = launch_owner(config, endpoint, keys, store)
            restored = snapshot(web, reader)
            assert restored["revision"] == saved["revision"] and restored["generation"] == saved["generation"]
            assert ports(restored)["eth_lan"]["desired_ipv4"]["address"] == "192.168.10.2"
        finally:
            if web is not None:
                web.close()
            if owner is not None:
                stop_owner(owner)
    print("Network v1 verified HTTPS: read-only IPC role, authorization, saved revision, loss and restart")


def check_live_link(web_binary, ipc_lab, config, source, runtime):
    from horus_ports_test import inputs
    from p3_production_ports_test import Daemon, ip, setup_links

    setup_links()
    ip("link", "set", "lo", "up")
    with tempfile.TemporaryDirectory(prefix="sbk-net-link-") as temporary:
        root = Path(temporary)
        endpoint, keys, store, web_root, fixtures = (root / name for name in ("rpc", "keys", "store", "web", "fixtures"))
        for directory in (endpoint, keys, store, web_root, fixtures):
            directory.mkdir(mode=0o700)
        for action in ("keys", "network-reader-key"):
            subprocess.run([str(config), action, str(keys)], check=True, capture_output=True, timeout=5)
        for name in ("network-2eth.json", "site.json"):
            shutil.copyfile(source / "tests/fixtures/config/site" / name, fixtures / name)
        web = Gateway(web_root, web_binary, ipc_lab, source, "", ttl=90, idle=50,
                      start_runtime=False, production_uart=True, network_endpoint=peer_settings(endpoint, keys))
        try:
            hardware, runtime_endpoint = inputs(web_root, source, 2, False)
            inventory = json.loads(hardware.read_text())
            inventory["ethernet_ports"] = inventory["ethernet_ports"][:2]
            for port, logical_id in zip(inventory["ethernet_ports"], ("eth_wan", "eth_lan")):
                port["id"] = logical_id
            hardware.write_text(json.dumps(inventory))
            shutil.copyfile(hardware, fixtures / "lab-2eth.hardware.json")
            owner = launch_owner(config, endpoint, keys, store, fixtures)
            try:
                reader = web.login()
                def wait_for_link(state, carrier):
                    deadline = time.monotonic() + 7
                    while True:
                        observed = ports(snapshot(web, reader))["eth_wan"]["link"]
                        if (observed["state"], observed["carrier"]) == (state, carrier):
                            return observed
                        assert time.monotonic() < deadline, observed
                        time.sleep(0.5)

                assert wait_for_link("unavailable", None)["age_ns"] is None
                with Daemon(runtime, hardware, "--ipc-config", runtime_endpoint) as appliance:
                    appliance.ready()
                    up = wait_for_link("snapshot", "up")
                    assert up["admin_up"] and int(up["age_ns"]) >= 0
                    ip("link", "set", "bootpeer0", "down")
                    assert wait_for_link("snapshot", "down")["admin_up"]
                    appliance.stop()
                assert wait_for_link("unavailable", None)["admin_up"] is None
            finally:
                stop_owner(owner)
        finally:
            web.close()
    print("Network v1 live link: matching profile and port ID, carrier up/down, age, Runtime loss")


if __name__ == "__main__":
    os.umask(0o077)
    args = tuple(Path(value) for value in sys.argv[1:])
    if len(args) == 5:
        check_live_link(*args)
    else:
        main(*args)
