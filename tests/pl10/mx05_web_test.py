"""Exercise the real HTTPS/Manager/Runtime/PTY path, optionally through Firefox."""

import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, closing, contextmanager
import io
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import time
from urllib.request import Request, urlopen
import zipfile

from https_test import Gateway

source = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(source / "tests/integration"))
from mx05_runtime_manager_test import prepare_lab, proof, status
from runtime_polling_test import command

CURRENT = "/api/v1/alarms/current"
ACK = "/api/v1/alarms/ack"


def wait(probe, label):
    deadline = time.monotonic() + 23
    while True:
        value = probe()
        if value:
            return value
        assert time.monotonic() < deadline, label
        time.sleep(0.55)


def current(web, cookie, test=lambda row: True, label="alarm API"):
    def check():
        code, headers, body = web.request(CURRENT, cookie=cookie)
        if code == 200 and test(body):
            assert headers["cache-control"] == "no-store"
            return body
        assert code in (200, 429, 503, 504), (label, code, body)
        return None
    return wait(check, label)


def token(view):
    return {"manager_epoch": view["manager_epoch"], "rule_id": view["active"]["rule_id"],
            "occurrence_id": view["active"]["occurrence_id"]}


def stop_runtime(process):
    process.terminate()
    assert process.wait(timeout=5) == 0


def api_matrix(web, manager, runtime, power, peer, start_manager, start_runtime, stop_manager):
    old_web_pid = web.manager.pid
    assert web.request(CURRENT)[0] == 401
    reader, operator, admin, restricted = (web.login(name) for name in ("reader", "operator", "admin", "denied"))
    assert web.request(CURRENT, cookie=restricted)[0] == 403
    normal = current(web, reader, lambda row: row["production_kw"] == 65)
    assert normal["active"] is None and normal["can_ack"] is False
    power(80000)
    opened = current(web, reader, lambda row: row["active"] is not None)
    selected = token(opened)
    assert web.request(ACK, "POST", reader, selected, {"X-Role": "admin", "X-Actor": "admin"})[0] == 403
    assert web.request(ACK, "POST", restricted, selected)[0] == 403
    assert web.request(ACK, "POST", operator, selected, {"Origin": "https://invalid.example"})[0] == 403
    assert web.request(ACK, "POST", operator, selected | {"actor": "admin"})[0] == 400
    assert web.request(ACK, "POST", operator, selected | {"occurrence_id": "18446744073709551616"})[0] == 400
    assert web.request(ACK, "POST", operator, selected | {"occurrence_id": "9007199254740993"})[0] == 409
    assert status(manager)["acknowledged"] == 0
    time.sleep(0.55)
    assert web.request(ACK, "POST", operator, selected)[2] == {"result": "acknowledged"}
    first_ack = status(manager)["active"]["ack"]
    assert first_ack["actor"] == 12
    assert web.request(ACK, "POST", admin, selected)[2] == {"result": "already_acknowledged"}
    assert status(manager)["active"]["ack"] == first_ack and status(manager)["acknowledged"] == 1
    power(72000)
    mid = current(web, reader, lambda row: row["production_kw"] == 72)
    assert token(mid) == selected and mid["active"]["acknowledged"]
    command(peer, "pv-invalid", "simulator_changed")
    missing = current(web, reader, lambda row: row["source_state"] == "unavailable")
    assert missing["production_kw"] is None and token(missing) == selected and missing["active"]["acknowledged"]
    command(peer, "pv-restore", "simulator_changed")
    current(web, reader, lambda row: row["production_kw"] == 72)

    runtime_before = status(manager)["reading"]["runtime_epoch"]
    runtime_pid = runtime.pid
    stop_runtime(runtime)
    missing = current(web, reader, lambda row: row["source_state"] == "unavailable")
    assert token(missing) == selected and missing["active"]["acknowledged"]
    runtime = start_runtime()
    current(web, reader, lambda row: row["production_kw"] == 72)
    assert status(manager)["reading"]["runtime_epoch"] != runtime_before
    assert status(manager)["active"]["ack"] == first_ack
    proof("api_runtime_restart", stopped_pid=runtime_pid, started_pid=runtime.pid, manager_pid=manager.pid,
          web_pid=old_web_pid, occurrence=selected, ack=first_ack)

    power(65000)
    current(web, reader, lambda row: row["active"] is None)
    time.sleep(0.55)
    closed = web.request(ACK, "POST", operator, selected)
    assert closed[0] == 409 and closed[2]["error"]["code"] == "occurrence_not_active", closed[::2]
    burst = [web.request(ACK, "POST", operator, selected) for _ in range(8)]
    assert all(row[0] in (409, 429) for row in burst), [row[0] for row in burst]
    rejected = [row for row in burst if row[0] == 429]
    assert rejected and all(row[1]["retry-after"] == "1" for row in rejected)
    recovered = current(web, operator, lambda row: row["active"] is None)
    assert recovered["can_ack"] and status(manager)["acknowledged"] == 1
    proof("api_cleared_ack_and_quota", stale_occurrence_status=409, busy_count=len(rejected), recovery=True, ack_count=1)
    power(80000)
    second = current(web, admin, lambda row: row["active"] is not None)
    assert token(second) != selected and second["can_ack"]
    time.sleep(0.55)
    with ThreadPoolExecutor(max_workers=2) as pool:
        requests = [pool.submit(web.request, ACK, "POST", cookie, token(second)) for cookie in (admin, operator)]
        responses = [request.result()[::2] for request in requests]
    assert all(code == 200 for code, _ in responses), responses
    outcomes = [body["result"] for _, body in responses]
    assert sorted(outcomes) == ["acknowledged", "already_acknowledged"]
    winner = 23 if outcomes[0] == "acknowledged" else 12
    assert status(manager)["active"]["ack"]["actor"] == winner and status(manager)["acknowledged"] == 2
    proof("api_roles_and_concurrent_ack", viewer=403, restricted=403, operator_actor=first_ack["actor"],
          winning_actor=winner, outcomes=outcomes)

    manager_pid = manager.pid
    stop_manager(manager)
    assert web.request(CURRENT, cookie=reader)[0] in (503, 504)
    manager = start_manager()
    assert status(manager)["active"] is None
    new = current(web, admin, lambda row: row["active"] is not None and row["manager_epoch"] != selected["manager_epoch"])
    assert new["active"]["occurrence_id"] == selected["occurrence_id"] and not new["active"]["acknowledged"]
    time.sleep(0.55)  # Polling shares PL10's request credits with ACK.
    rejected = web.request(ACK, "POST", admin, selected)
    assert rejected[0] == 409 and rejected[2]["error"]["code"] == "stale_manager", rejected[::2]
    time.sleep(0.55)
    assert web.request(ACK, "POST", admin, token(new))[0] == 200
    assert status(manager)["active"]["ack"]["actor"] == 23
    proof("api_manager_restart", stopped_pid=manager_pid, started_pid=manager.pid, runtime_pid=runtime.pid,
          web_pid=old_web_pid, old_token=selected, new_token=token(new), stale_status=409)

    web.close()
    web.start_web()
    assert web.request(CURRENT, cookie=admin)[0] == 401
    admin = web.login("admin")
    reread = current(web, admin, lambda row: row["active"] and row["active"]["acknowledged"])
    assert token(reread) == token(new)
    assert web.request("/api/v1/auth/session", "DELETE", cookie=admin)[0] == 200
    assert web.request(ACK, "POST", admin, token(new))[0] == 401
    proof("api_web_restart", stopped_pid=old_web_pid, started_pid=web.manager.pid, manager_pid=manager.pid,
          runtime_pid=runtime.pid, old_cookie_status=401, retained_token=token(reread))
    return manager, runtime


class Browser:
    def __init__(self, web, certutil, driver_url):
        self.web, self.url = web, driver_url
        profile = web.root / "firefox-profile"
        profile.mkdir(mode=0o700)
        env = dict(os.environ, LD_LIBRARY_PATH=str(certutil.parent.parent / "lib/x86_64-linux-gnu"))
        for args in (("-N", "--empty-password"), ("-A", "-n", "MX05 CA", "-t", "C,,", "-i", str(web.root / "ca.pem"))):
            subprocess.run([str(certutil), "-d", "sql:" + str(profile), *args], env=env, check=True, timeout=10)
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            for file in profile.iterdir():
                archive.write(file, file.name)
        options = {"args": ["-headless"], "profile": base64.b64encode(data.getvalue()).decode(),
                   "prefs": {"network.proxy.type": 0}}
        reply = self.call("/session", {"capabilities": {"alwaysMatch": {"browserName": "firefox",
            "acceptInsecureCerts": False, "moz:firefoxOptions": options}}})
        self.session = "/session/" + reply["sessionId"]
        assert not reply["capabilities"]["acceptInsecureCerts"]
        self.call(self.session + "/url", {"url": web.origin + "/web.html#canh-bao"})
        proof("browser_tls", version=reply["capabilities"]["browserVersion"], accept_insecure_certs=False)

    def call(self, path, data=None, method=None):
        request = Request(self.url + path, None if data is None else json.dumps(data).encode(),
                          {"Content-Type": "application/json"}, method=method)
        with urlopen(request, timeout=30) as reply:
            return json.load(reply)["value"]

    def js(self, script):
        return self.call(self.session + "/execute/sync", {"script": script, "args": []})

    def text(self, selector, part):
        return self.js(f"return document.querySelector({json.dumps(selector)}).textContent.includes({json.dumps(part)})")

    def visible(self, selector):
        return self.js(f"return !!document.querySelector({json.dumps(selector)}).getClientRects().length")

    def login(self, name):
        self.js("document.querySelector('#alarmLogin').click()")
        field = "element-6066-11e4-a52e-4f735466cecf"
        for selector, text in (("#portUser", name), ("#portPassword", self.web.users[name])):
            element = self.call(self.session + "/element", {"using": "css selector", "value": selector})[field]
            self.call(f"{self.session}/element/{element}/clear", {})
            self.call(f"{self.session}/element/{element}/value", {"text": text})
        self.js("document.querySelector('#portLoginForm button[type=submit]').click()")
        wait(lambda: self.js("return !document.querySelector('#portLoginDialog').open"), "Firefox login")

    def close(self):
        self.call(self.session, method="DELETE")


def browser_matrix(web, browser, manager, runtime, power, start_manager, start_runtime, stop_manager,
                   durable=False):
    wait(lambda: browser.text("#alarmLiveStatus", "Chưa đăng nhập"), "Firefox unauthenticated")
    browser.login("reader")
    wait(lambda: browser.text("#alarmLiveStatus", "Không có cảnh báo"), "Firefox 65 kW")
    power(80000)
    wait(lambda: browser.visible("#alarmLiveOccurrence"), "Firefox raise")
    assert browser.text("#alarmLiveAckState", "Chưa xác nhận") and not browser.visible("#alarmLiveAck")
    assert not browser.visible("#alarmDemoPanel") and not browser.visible("#ackAll")
    browser.login("operator")
    wait(lambda: browser.visible("#alarmLiveAck"), "Firefox operator button")
    browser.js("""
        const original = window.fetch;
        window.fetch = async (path, options) => {
            const response = await original(path, options);
            if (path === '/api/v1/alarms/ack' && response.ok) {
                window.fetch = original;
                throw new TypeError('ACK response intentionally discarded by fixture');
            }
            return response;
        };
    """)
    browser.js("document.querySelector('#alarmLiveAck').click()")
    wait(lambda: browser.text("#alarmLiveAckState", "Đã xác nhận"), "Firefox owner ACK readback")
    item = status(manager)["active"]
    assert status(manager)["acknowledged"] == 1 and item["ack"]["actor"] == 12
    proof("firefox_ack_reply_discarded", one_ack=True, readback=True)
    stop_runtime(runtime)
    wait(lambda: browser.text("#alarmLiveReading", "Nguồn Runtime chưa sẵn sàng"), "Firefox Runtime restart")
    assert browser.text("#alarmLiveAckState", "Đã xác nhận") and status(manager)["active"] == item
    runtime = start_runtime()
    wait(lambda: browser.text("#alarmLiveReading", "80 kW"), "Firefox Runtime returns")
    assert status(manager)["active"] == item
    proof("firefox_runtime_restart", retained_occurrence=item["id"], retained_ack=item["ack"])
    stop_manager(manager)
    wait(lambda: browser.text("#alarmLiveStatus", "Chưa kết nối được với Manager"), "Firefox Manager offline")
    assert not browser.visible("#alarmLiveOccurrence") and not browser.visible("#alarmLiveAck")
    manager = start_manager()
    if durable:
        wait(lambda: browser.text("#alarmLiveAckState", "Đã xác nhận"), "Firefox Manager restores ACK")
        assert status(manager)["active"] == item and not browser.visible("#alarmLiveAck")
    else:
        wait(lambda: browser.visible("#alarmLiveAck"), "Firefox Manager fresh unacknowledged occurrence")
        assert browser.text("#alarmLiveAckState", "Chưa xác nhận")
        browser.js("document.querySelector('#alarmLiveAck').click()")
        wait(lambda: browser.text("#alarmLiveAckState", "Đã xác nhận"), "Firefox ACK after Manager returns")
    proof("firefox_manager_restart", manager_pid=manager.pid, actor=status(manager)["active"]["ack"]["actor"])
    web.close()
    web.start_web()
    wait(lambda: browser.text("#alarmLiveStatus", "Chưa đăng nhập"), "Firefox Web restart loses session")
    assert not browser.visible("#alarmLiveOccurrence")
    browser.login("reader")
    wait(lambda: browser.text("#alarmLiveAckState", "Đã xác nhận"), "Firefox Web restart retains Manager ACK")
    power(65000)
    wait(lambda: browser.text("#alarmLiveStatus", "Không có cảnh báo"), "Firefox occurrence cleared")
    browser.js("document.querySelector('#alarmLogout').click()")
    wait(lambda: browser.text("#alarmLiveStatus", "Chưa đăng nhập"), "Firefox logout removes current view")
    assert not browser.visible("#alarmLiveOccurrence") and not browser.visible("#alarmLiveAck")
    proof("firefox_web_restart", web_pid=web.manager.pid, retained_ack=True, logout_cleared_view=True)
    return manager, runtime


@contextmanager
def filled_alarm_volume(directory):
    # The caller must supply a small dedicated mount inside its test namespace.
    capacity = os.statvfs(directory)
    assert os.path.ismount(directory) and capacity.f_blocks * capacity.f_frsize <= 8 * 1024 * 1024, directory
    filename = directory / "mx05-full.fixture"
    with filename.open("xb") as stream:
        try:
            os.posix_fallocate(stream.fileno(), 0, capacity.f_bavail * capacity.f_frsize)
            os.fsync(stream.fileno())
            assert os.statvfs(directory).f_bavail == 0
            yield
        finally:
            filename.unlink()


def durable_matrix(web, manager, runtime, power, start_manager, stop_manager, volume):
    reader, operator, admin = (web.login(name) for name in ("reader", "operator", "admin"))
    normal = current(web, reader, lambda row: row["production_kw"] == 65)
    assert normal["active"] is None
    power(80000)
    first = current(web, reader, lambda row: row["active"] is not None)
    initial = status(manager)["active"]
    first_token = token(first)
    with filled_alarm_volume(volume):
        failed = web.request(ACK, "POST", operator, first_token)
        assert failed[0] == 503, failed[::2]
        assert status(manager)["active"] == initial and not current(web, reader)["active"]["acknowledged"]
        proof("durable_full_refused", http=failed[0], free_blocks=os.statvfs(volume).f_bavail,
              occurrence=initial["id"], actor=None)

    with ThreadPoolExecutor(max_workers=2) as pool:
        requests = [pool.submit(web.request, ACK, "POST", cookie, first_token) for cookie in (operator, admin)]
        results = [request.result()[::2] for request in requests]
    assert sorted((http, body["result"]) for http, body in results) == [
        (200, "acknowledged"), (200, "already_acknowledged")]
    winner = 12 if results[0][1]["result"] == "acknowledged" else 23
    acknowledged = status(manager)["active"]
    assert acknowledged["id"] == initial["id"] and acknowledged["ack"]["actor"] == winner
    proof("durable_concurrent_ack", occurrence=acknowledged["id"], actor=winner)

    manager_pid, web_pid = manager.pid, web.manager.pid
    manager.kill()
    assert manager.wait(timeout=5) != 0
    db = (volume / "alarms.db").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(db, uri=True)) as stored:
        assert stored.execute("PRAGMA integrity_check").fetchone() == ("ok",)
        row = stored.execute("SELECT last_id, ack_actor, ack_mono_ms FROM alarm_state").fetchone()
        assert row == (str(acknowledged["id"]), winner, acknowledged["ack"]["mono_ms"])
    def manager_offline():
        code, _, body = web.request(CURRENT, cookie=reader)
        assert code in (200, 429, 503, 504), (code, body)
        return code if code in (503, 504) else None

    wait(manager_offline, "HTTPS reports Manager offline after SIGKILL")
    manager = start_manager()
    restored = current(web, reader, lambda row: row["manager_epoch"] != first_token["manager_epoch"])
    assert manager.pid != manager_pid and web.manager.pid == web_pid and runtime.poll() is None
    assert restored["active"] == first["active"] | {"acknowledged": True}
    assert status(manager)["active"] == acknowledged
    rejected = web.request(ACK, "POST", admin, first_token)
    assert rejected[0] == 409 and rejected[2]["error"]["code"] == "stale_manager", rejected[::2]
    retry_cookie = admin if winner == 12 else operator
    time.sleep(0.55)
    duplicate = web.request(ACK, "POST", retry_cookie, token(restored))
    assert duplicate[::2] == (200, {"result": "already_acknowledged"}), duplicate[::2]
    assert status(manager)["active"] == acknowledged
    proof("durable_manager_restart", old_pid=manager_pid, new_pid=manager.pid, runtime_pid=runtime.pid,
          web_pid=web_pid, occurrence=acknowledged["id"], ack=acknowledged["ack"],
          stale_http=rejected[0], retry_http=duplicate[0])

    power(65000)
    current(web, reader, lambda row: row["active"] is None)
    stop_manager(manager)
    manager = start_manager()
    assert status(manager)["active"] is None
    power(80000)
    distinct = current(web, reader, lambda row: row["active"] is not None)
    assert int(distinct["active"]["occurrence_id"]) > acknowledged["id"] and not distinct["active"]["acknowledged"]
    proof("durable_id_high_water", first=acknowledged["id"], next=distinct["active"]["occurrence_id"])
    return manager, runtime


def run(manager_bin, runtime_bin, keys_bin, rtu_bin, web_bin, *browser_args,
        durable_directory=None, web_page=None):
    os.umask(0o077)
    hardware = source / "configs/lab/lab-2rs485-2eth.hardware.json"
    with tempfile.TemporaryDirectory(prefix="mx05-web-") as temp, ExitStack() as children:
        root = Path(temp)
        storage_setting = {"store": str(durable_directory / "alarms.db")} if durable_directory is not None else None
        directories, peer, power, start_manager, start_runtime, stop_manager = prepare_lab(
            manager_bin, runtime_bin, keys_bin, rtu_bin, str(hardware), root, children, {"operator": 12, "admin": 23},
            storage_setting)
        power(65000)
        manager, runtime = start_manager(), start_runtime()
        keys = directories["manager-keys"]
        endpoint = {"endpoint_directory": str(directories["manager-rpc"]), "public_key_file": str(keys / "mx05-web.public"),
                    "secret_key_file": str(keys / "mx05-web.secret"), "server_key_file": str(keys / "server.public")}
        web_dir = root / "web"
        web_dir.mkdir(mode=0o700)
        web = Gateway(web_dir, web_bin, keys_bin, source, "lab-2rs485-2eth", ttl=180, idle=60,
                      mx05_endpoint=endpoint, start_runtime=False, web_page=web_page)
        children.callback(web.close)
        if browser_args:
            browser = Browser(web, Path(browser_args[0]), browser_args[1])
            children.callback(browser.close)
            manager, runtime = browser_matrix(web, browser, manager, runtime, power, start_manager, start_runtime,
                                                  stop_manager, durable=storage_setting is not None)
        elif durable_directory is not None:
            manager, runtime = durable_matrix(web, manager, runtime, power, start_manager, stop_manager,
                                              durable_directory)
        else:
            manager, runtime = api_matrix(web, manager, runtime, power, peer, start_manager, start_runtime, stop_manager)
            web.close()
            web.settings["mx05"] = endpoint | {"public_key_file": str(keys / "observer.public"),
                                                "secret_key_file": str(keys / "observer.secret")}
            web.config.write_text(json.dumps(web.settings))
            web.start_web()
            session = web.login("reader")
            unsupported = web.request(CURRENT, cookie=session)
            assert unsupported[0] == 503 and unsupported[2]["error"]["code"] == "manager_unavailable", unsupported[::2]
            assert status(manager)["active"]["ack"]["actor"] == 23
            proof("api_peer_without_negotiated_feature", status=503, manager_unchanged=True)
        stop_manager(manager)
        stop_runtime(runtime)
        command(peer, "quit", "rtu_simulators_stopped")
        assert peer.wait(timeout=5) == 0
        proof("mx05_teardown", manager_exit=0, runtime_exit=0, simulator_exit=0)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executables", nargs=5)
    parser.add_argument("browser", nargs="*")
    parser.add_argument("--durable-directory", type=Path)
    parser.add_argument("--web-page", type=Path)
    args = parser.parse_args()
    if args.browser and len(args.browser) != 2:
        parser.error("browser mode needs certutil and the WebDriver URL")
    if args.durable_directory is not None:
        args.durable_directory = args.durable_directory.resolve(strict=True)
    run(*args.executables, *args.browser, durable_directory=args.durable_directory,
        web_page=args.web_page)
