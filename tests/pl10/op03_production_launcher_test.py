"""Installed production launcher, split UIDs, HTTPS LAN and OP03 restart boundaries."""

from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import time

from https_lan_test import link_pair, net_id, network, run_ip
from mx05_evn_lan_test import LanClient, enter_network
from p3_ports_browser import Browser
from p3_production_launcher_process import SUPERVISOR, await_state, provision, rejected, write_json
from p3_production_ports_test import setup_links
from p3_split_uid_test import CAPABILITIES, IPC_GROUP, MANAGER, metadata


OWNER = 23103
OUTSIDE = 23104
OWNER_BINARY = "bin/sbk-edge-manager-config"
LAN, WAN = "192.0.2.1", "198.51.100.1"
BASE = "/api/v1/config-backup"


class Op03LanClient(LanClient):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs, listen_port=443)
        self.origin = f"https://{LAN}"
        self.settings["origin"] = self.origin


def user_command(uid, groups=()):
    group = "--groups=" + ",".join(map(str, groups)) if groups else "--clear-groups"
    return ["setpriv", f"--reuid={uid}", f"--regid={uid}", group, "--bounding-set=-all", "--no-new-privs"]


def probe_store(seed, store, mode):
    result = subprocess.check_output([*user_command(OWNER), seed, mode, store, store / "unused"], text=True, timeout=8)
    return json.loads(result)["state"]


def setup(root, source, install, lab, seed, lan_pid):
    gateway, deployed, status, launch = provision(root, source, install, lab, 1, gateway_type=Op03LanClient,
        web_page=source / "web_ui/HelioGate-Smart-Datalogger-v14.html", lan=(LAN, "op03lan"))
    gateway.peer_pid = lan_pid
    op03 = deployed / "op03"
    op03.mkdir(mode=0o755)
    for item, mode in (("store", 0o700), ("ipc", 0o750)):
        directory = op03 / item
        directory.mkdir(mode=mode)
        os.chown(directory, OWNER, OWNER)
        directory.chmod(mode)
    hardware = op03 / "hardware.json"
    shutil.copyfile(source / "tests/fixtures/config/site/lab-2eth.hardware.json", hardware)
    os.chown(hardware, 0, OWNER)
    hardware.chmod(0o640)
    startup = op03 / "startup.json"
    endpoint = op03 / "ipc/config.sock"
    store = op03 / "store"
    write_json(startup, {"schema_version": 1, "hardware_config": str(hardware), "store": str(store),
        "binding": "local", "board_id": f"{51:032x}", "socket": str(endpoint), "web_uid": MANAGER})
    os.chown(startup, 0, OWNER)
    startup.chmod(0o640)
    web_settings = deployed / "manager/service.json"
    web = json.loads(web_settings.read_text())
    web["op03"] = {"socket": str(endpoint), "manager_uid": OWNER}
    write_json(web_settings, web | {"op03": web["op03"] | {"manager_uid": OUTSIDE}})
    authority = Path(launch[-1])
    manifest = json.loads(authority.read_text())
    manifest["op03"] = True
    next(service for service in manifest["services"] if service["id"] == "manager-web")["credentials"]["groups"].append(OWNER)
    manifest["services"].append({"id": "manager-config", "command": [str(install / OWNER_BINARY), "--op03-config", str(startup)],
        "credentials": {"uid": OWNER, "gid": OWNER}})
    write_json(authority, manifest)
    rejected(launch)
    write_json(web_settings, web)
    web_service = next(service for service in manifest["services"] if service["id"] == "manager-web")
    web_service["credentials"]["groups"].append(OUTSIDE)
    write_json(authority, manifest)
    rejected(launch)
    web_service["credentials"]["groups"].pop()
    write_json(authority, manifest)
    startup.rename(startup.with_suffix(".real"))
    startup.symlink_to(startup.with_suffix(".real"))
    rejected(launch)
    startup.unlink()
    startup.with_suffix(".real").rename(startup)
    assert not status.exists()
    runpy.run_path(str(install / SUPERVISOR))["production_deployment"](str(authority), install / "bin")
    probe_store(seed, store, "init-web")
    return gateway, status, launch, store, endpoint


@contextmanager
def deployed(launch, log_file):
    with log_file.open("wb") as log:
        child = subprocess.Popen(launch, stdin=subprocess.DEVNULL, stdout=log, stderr=log)
        try:
            yield child
        except Exception:
            print(log_file.read_text(), end="", flush=True)
            raise
        finally:
            if child.poll() is None:
                child.terminate()
            try:
                child.wait(timeout=15)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait(timeout=5)


def identity(launcher, row, uid, groups):
    fields = dict(line.split(":", 1) for line in Path(f"/proc/{row['pid']}/status").read_text().splitlines() if ":" in line)
    assert int(fields["PPid"]) == launcher.pid
    assert fields["Uid"].split() == fields["Gid"].split() == [str(uid)] * 4
    assert set(map(int, fields["Groups"].split())) == set(groups)
    assert all(int(fields[name], 16) == 0 for name in CAPABILITIES)
    assert fields["NoNewPrivs"].strip() == "1"
    return {"uid": uid, "groups": groups, "pid": row["pid"], "capabilities_empty": True}


def ready(process, status):
    owner = await_state(process, status, "manager-config", lambda row: row["ready"] and row["status"].get("op03_ready"))
    web = await_state(process, status, "manager-web", lambda row: row["status"].get("port") == 443)
    return owner, web


def shutdown_status(status, phase):
    services = json.loads(status.read_text())["services"]
    assert all(row["pid"] is None and not row["ready"] for row in services.values())
    print(json.dumps({"shutdown": phase, "last_exit": {name: row["last_exit"] for name, row in services.items()}}), flush=True)


def api(gateway, path, code, cookie=None, *, method="GET", body=None, raw=None, headers=None):
    time.sleep(0.53)  # The production Web session quota is two requests per second.
    actual, reply_headers, data = gateway.request(BASE + path, method, cookie, body, headers, raw_body=raw)
    assert actual == code, (path, actual, code, data)
    return reply_headers, data


def inspect_permissions(process, owner, web, store, endpoint, deployed_root):
    print(json.dumps({"owner": identity(process, owner, OWNER, []),
                      "web": identity(process, web, MANAGER, [IPC_GROUP, OWNER])}), flush=True)
    metadata(store, OWNER, OWNER, 0o700)
    metadata(endpoint.parent, OWNER, OWNER, 0o750)
    metadata(endpoint, OWNER, OWNER, 0o660)
    metadata(endpoint.with_name(endpoint.name + ".lock"), OWNER, OWNER, 0o600)
    script = """from pathlib import Path
import errno, sys
try: Path(sys.argv[1]).read_bytes()
except OSError as error: assert error.errno in (errno.EACCES, errno.EPERM)
else: raise AssertionError('private file accessible')
"""
    for uid, groups, path in ((MANAGER, [IPC_GROUP, OWNER], store / "owner.lock"),
                               (OWNER, [], deployed_root / "manager/tls.key")):
        subprocess.run([*user_command(uid, groups), sys.executable, "-c", script, path], check=True, timeout=4)
    subprocess.run([*user_command(MANAGER, [IPC_GROUP, OWNER]), sys.executable, "-c", """from pathlib import Path
import errno, sys
try: Path(sys.argv[1]).unlink()
except OSError as error: assert error.errno in (errno.EACCES, errno.EPERM)
else: raise AssertionError('Web can remove the Manager socket')
""", endpoint], check=True, timeout=4)
    # Give this unrelated UID the socket group only for the kernel peer-credential negative case.
    subprocess.run([*user_command(OUTSIDE, [OWNER]), sys.executable, "-c", """import socket, sys
with socket.socket(socket.AF_UNIX) as peer:
    peer.settimeout(2)
    peer.connect(sys.argv[1])
    assert peer.recv(1) == b''
""", endpoint], check=True, timeout=4)


def route_snapshot():
    def invoke(*args):
        return json.loads(subprocess.check_output(args, text=True, timeout=5))

    links = invoke(os.getenv("P3_IP", "ip"), "-j", "-4", "addr", "show")
    addresses = {row["ifname"]: [(item["local"], item["prefixlen"]) for item in row["addr_info"]] for row in links}
    return addresses, invoke(os.getenv("P3_IP", "ip"), "-j", "route", "show"), invoke(os.getenv("OP03_NFT", "nft"), "-j", "list", "ruleset")


def check_wan(wan, prefix):
    run_ip(prefix, "route", "add", LAN + "/32", "via", WAN)
    run_ip(prefix, "route", "get", LAN)
    with enter_network(wan):
        for address in (LAN, WAN):
            try:
                with socket.create_connection((address, 443), timeout=0.5):
                    raise AssertionError(f"WAN reached {address}")
            except (TimeoutError, ConnectionRefusedError):
                pass


def wait_boundary(process, log, name):
    until = time.monotonic() + 6
    while process.poll() is None and time.monotonic() < until:
        for line in log.read_text().splitlines():
            if '"event":"op03_fixture_boundary"' in line:
                if json.loads(line)["data"]["boundary"] == name:
                    return
        time.sleep(0.05)
    raise AssertionError(f"no fault marker at {name}")


def firefox_restore(gateway, root, bundle):
    profile = root / "webdriver"
    profile.mkdir(mode=0o700)
    package = root / "firefox-backup.json"
    package.write_text(json.dumps(bundle), encoding="utf-8")
    with enter_network(gateway.peer_pid):
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
        driver = subprocess.Popen([os.environ["OP03_GECKODRIVER"], "--port", str(port), "--profile-root", profile,
            "--binary", os.environ["OP03_FIREFOX"]], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            env=dict(os.environ, HOME=str(profile), MOZ_HEADLESS="1"))
        browser = None
        try:
            from urllib.error import URLError
            from urllib.request import urlopen
            address = f"http://127.0.0.1:{port}"
            deadline = time.monotonic() + 5
            while True:
                try:
                    with urlopen(address + "/status", timeout=1):
                        break
                except (URLError, OSError):
                    assert driver.poll() is None and time.monotonic() < deadline
                    time.sleep(0.1)
            browser = Browser(address, root, gateway.root / "ca.pem", Path(os.environ["OP03_CERTUTIL"]), ip_address=LAN)
            session = browser.session
            browser.call(session + "/url", {"url": gateway.origin + "/#gw-maint-backup"})
            browser.wait("return !!document.querySelector('#op03Login')")
            browser.js("document.querySelector('#op03Login [name=username]').value='admin';"
                       "document.querySelector('#op03Login [name=password]').value=" + json.dumps(gateway.users["admin"]) + ";"
                       "document.querySelector('#op03Login').requestSubmit()")
            browser.wait("return document.querySelector('#op03Status').textContent.includes('Đã đăng nhập')")
            element = browser.call(session + "/element", {"using": "css selector", "value": "#op03File"})
            field = element["element-6066-11e4-a52e-4f735466cecf"]
            browser.call(f"{session}/element/{field}/value", {"text": str(package)})
            browser.wait("return !document.querySelector('#op03Restore').disabled && "
                         "document.querySelector('#op03Preview').textContent.includes('Mạng giữ nguyên')")
            browser.js("window.confirm=()=>true;document.querySelector('#op03Restore').click()")
            browser.wait("return document.querySelector('#op03Status').textContent.includes('Đã lưu cấu hình')")
            operation = browser.js("return document.querySelector('#op03Operation').value")
            print("Firefox OP03 restore through production launcher HTTPS LAN 443", flush=True)
            return operation
        finally:
            try:
                if browser:
                    browser.close()
            finally:
                if driver.poll() is None:
                    driver.terminate()
                output, _ = driver.communicate(timeout=5)
                if not browser:
                    print(output, end="", flush=True)


def check_run(root, source, prefix, lab, seed, lan, wan, wan_prefix, fault):
    gateway, status, launch, store, endpoint = setup(root, source, prefix, lab, seed, lan)
    baseline = root / "baseline.log"
    with deployed(launch, baseline) as initial:
        ready(initial, status)
        code, _, page = gateway.request("/")
        assert code == 200 and b'data-sbk-op03="1"' in page and b"function hgBindLiveBackup" in page
        with enter_network(lan):
            try:
                with socket.create_connection((LAN, 443), timeout=3) as raw:
                    with ssl.create_default_context().wrap_socket(raw, server_hostname=LAN):
                        raise AssertionError("unknown CA was trusted")
            except ssl.SSLCertVerificationError:
                pass
        admin = gateway.login("admin")
        headers, bundle = api(gateway, "/export", 200, admin)
        assert "attachment" in headers["content-disposition"]
    shutdown_status(status, "export")
    before = probe_store(seed, store, "change-web")
    mark = store.parent / "op03-fixture-fault"
    if fault:
        mark.write_text(fault)
        os.chown(mark, 0, OWNER)
        mark.chmod(0o640)
    execution = root / "launcher.log"
    with deployed(launch, execution) as process:
        owner, web = ready(process, status)
        inspect_permissions(process, owner, web, store, endpoint, store.parent.parent)
        if not fault:
            check_wan(wan, wan_prefix)
        net_before = route_snapshot()
        admin = gateway.login("admin")
        if not fault:
            api(gateway, "/export", 401)
            for user in ("reader", "operator"):
                api(gateway, "/preview", 403, gateway.login(user), method="POST", body=bundle)
            api(gateway, "/preview", 403, admin, method="POST", body=bundle, headers={"Origin": "https://198.51.100.1"})
            for key, value, reason in (("board_id", "a" * 32, "wrong_board"), ("schema_version", 2, "unsupported_schema")):
                _, error = api(gateway, "/preview", 422, admin, method="POST", body=bundle | {key: value})
                assert error["status"] == reason
            altered = json.loads(json.dumps(bundle))
            net = altered["documents"]["network.json"]
            parsed = json.loads(net["bytes"])
            next(item for item in parsed["ethernet"] if item["role"] == "lan")["ipv4"]["address"] = "192.168.10.2"
            net["bytes"] = json.dumps(parsed)
            net["sha256"] = hashlib.sha256(net["bytes"].encode()).hexdigest()
            _, error = api(gateway, "/preview", 409, admin, method="POST", body=altered)
            assert error["status"] == "network_changed"
        binding = store / "bindings/local.json"
        before_preview = binding.read_bytes()
        _, preview = api(gateway, "/preview", 200, admin, method="POST", body=bundle)
        assert preview["site_changed"] and preview["storage_changed"] and not preview["network_changed"]
        assert binding.read_bytes() == before_preview
        ticket = {"preview_id": preview["preview_id"]}
        if not fault and os.environ.get("OP03_GECKODRIVER"):
            operation_path = "/operations/" + firefox_restore(gateway, root, bundle)
            admin = gateway.login("admin")
        else:
            _, operation = api(gateway, "/restore", 202, admin, method="POST", body=ticket)
            operation_path = "/operations/" + operation["operation_id"]
            _, repeated = api(gateway, "/restore", 202, admin, method="POST", body=ticket)
            assert repeated == operation
        if fault:
            wait_boundary(process, execution, fault)
            mark.unlink()
            os.kill(owner["pid"], signal.SIGKILL)
            reopened = await_state(process, status, "manager-config", lambda row: row["ready"] and row["pid"] != owner["pid"])
            identity(process, reopened, OWNER, [])
            assert await_state(process, status, "manager-web", lambda row: row["status"].get("port") == 443)["pid"] == web["pid"]
            api(gateway, "/restore", 409, admin, method="POST", body=ticket)
        _, receipt = api(gateway, operation_path, 200, admin)
        expected = {"operation_unknown", "not_committed"} if fault == "document" else {"saved"}
        assert receipt["status"] in expected
        assert route_snapshot() == net_before
        assert await_state(process, status, "manager-web", lambda row: row["status"].get("port") == 443)["pid"] == web["pid"]
    shutdown_status(status, fault or "production")
    after = probe_store(seed, store, "read")
    assert after["confirmed"] == before["confirmed"] and after["network"] == before["network"] and not after["applied"]
    if fault == "document":
        assert after == before
    else:
        assert after["revision"] == before["revision"] + 1 and after["history_sd"] and after["site"] == "backup-site"
    print(json.dumps({"case": fault or "production", "receipt": receipt["status"], "revision": after["revision"],
        "network_sha256": hashlib.sha256(after["network"].encode()).hexdigest()}), flush=True)
    print(execution.read_text(), end="", flush=True)


def main(install, fault, source, ext4):
    assert os.geteuid() == 0 and os.environ["P3_OUTSIDE_NETNS"] != net_id()
    assert subprocess.check_output(["findmnt", "-no", "FSTYPE", "-T", ext4], text=True).strip() == "ext4"
    os.umask(0o022)
    run_ip((), "link", "set", "lo", "up")
    sysctl = Path("/proc/sys/net/ipv4/ip_unprivileged_port_start")
    sysctl.write_text("443\n")
    setup_links()
    with network() as (lan, lan_prefix), network() as (wan, wan_prefix):
        run_ip(lan_prefix, "link", "set", "lo", "up")
        link_pair("op03peer", "192.0.2.2", "op03lan", LAN, lan, lan_prefix)
        link_pair("op03remote", "198.51.100.2", "op03wan", WAN, wan, wan_prefix)
        subprocess.run([os.getenv("OP03_NFT", "nft"), "add", "table", "inet", "op03_fixture"], check=True, timeout=5)
        for prefix, boundary in ((install, None), (fault, "document"), (fault, "binding-sync")):
            with tempfile.TemporaryDirectory(prefix="op03-", dir=ext4) as fixture:
                root = Path(fixture)
                root.chmod(0o755)
                check_run(root, source, prefix, fault / "bin/sbk-edge-ipc-lab", fault / "bin/sbk-edge-config-backup-probe",
                          lan, wan, wan_prefix, boundary)
    print("OP03_PRODUCTION_LAUNCHER_PASS", flush=True)


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
