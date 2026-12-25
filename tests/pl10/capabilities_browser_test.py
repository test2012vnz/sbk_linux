"""Run against a host geckodriver, with the native binaries inside the lab root."""
import json
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import time
from urllib.request import Request, urlopen

from capabilities_process_test import command, line, stop
from http_lab import LabHttp, ReaderPipe


reader_exe, runtime_exe, source, files = map(Path, sys.argv[1:5])
driver_url = sys.argv[5]


def driver(path, body=None, method=None):
    request = Request(driver_url + path, None if body is None else json.dumps(body).encode(),
                      {"Content-Type": "application/json"}, method=method)
    with urlopen(request, timeout=30) as response:
        return json.load(response)["value"]


def wait(observe):
    end = time.monotonic() + 12
    while time.monotonic() < end:
        if observe():
            return
        time.sleep(0.1)
    raise AssertionError("Browser state timeout")


prefs = {"network.proxy.type": 1, "network.proxy.http": "127.0.0.1", "network.proxy.http_port": 1,
         "network.proxy.ssl": "127.0.0.1", "network.proxy.ssl_port": 1,
         "network.proxy.no_proxies_on": "127.0.0.1,localhost"}
created = driver("/session", {"capabilities": {"alwaysMatch": {"browserName": "firefox",
    "pageLoadStrategy": "eager", "moz:firefoxOptions": {"args": ["-headless"], "prefs": prefs}}}})
session = "/session/" + created["sessionId"]


def js(code):
    return driver(session + "/execute/sync", {"script": code, "args": []})


try:
    print("Firefox", created["capabilities"]["browserVersion"], flush=True)
    for profile in ("lab-1rs485-1eth", "lab-2rs485-2eth", "lab-3rs485-4eth"):
        with tempfile.TemporaryDirectory(prefix="sbk-pl10-browser-", dir="/tmp") as temporary:
            root = Path(temporary)
            keys, endpoint = root / "keys", root / "rpc"
            keys.mkdir(mode=0o700)
            endpoint.mkdir(mode=0o700)
            subprocess.run([str(runtime_exe), "keys", str(keys)], check=True, capture_output=True)
            fixture = source / f"configs/lab/{profile}.hardware.json"
            runtime = subprocess.Popen([str(runtime_exe), "serve", str(endpoint), str(keys), str(fixture)],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            reader = api = None
            try:
                assert line(runtime)["event"] == "listening"
                reader = ReaderPipe(reader_exe, endpoint, keys, "standard")
                token = secrets.token_hex(24)
                api = LabHttp(reader, source / "web_ui/web.html", {token: True})
                driver(session + "/url", {"url": api.url + "/web.html#gw-ports-live"})
                wait(lambda: js("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')"))
                driver(session + "/cookie", {"cookie": {"name": "sbk_pl10_lab", "value": token, "path": "/", "httpOnly": True, "sameSite": "Strict"}})
                assert command(runtime, "start")["started"]
                count = sum(len(json.loads(fixture.read_text())[kind + "_ports"]) for kind in ("rs485", "ethernet"))
                wait(lambda: js("return document.querySelectorAll('#gwBody tbody tr').length") == count)
                rows = js("return [...document.querySelectorAll('#gwBody tbody tr')].map(r=>r.cells[0].textContent)")
                expected = [p["id"] for kind in ("rs485", "ethernet") for p in json.loads(fixture.read_text())[kind + "_ports"]]
                assert sorted(rows) == sorted(expected)
                js("document.querySelector('#gwBody tbody a').click()")
                wait(lambda: js("return !!document.querySelector('#gwBody .kv')"))
                assert "Bắt buộc" in js("return document.querySelector('#gwBody .kv').textContent")
                command(runtime, "stop-ipc")
                wait(lambda: js("return document.querySelectorAll('#gwWrap [data-s^=lab-]').length") == 0)
                print(f"PASS {profile}: auth, live inventory/details and IPC unavailable", flush=True)
                driver(session + "/url", {"url": api.url + "/web.html#gw-ports-snapshot"})
                element = driver(session + "/element", {"using": "css selector", "value": "#portSnapshotFile"})
                key = element["element-6066-11e4-a52e-4f735466cecf"]
                driver(f"{session}/element/{key}/value", {"text": str(files / f"{profile}.jsonl")})
                wait(lambda: js("return document.querySelectorAll('#gwBody tbody tr').length") == count)
                assert "lúc khởi động" in js("return document.querySelector('#portSnapshotStatus').textContent")
                print(f"PASS {profile}: JSONL v1 import after live disconnect", flush=True)
            finally:
                if api:
                    driver(session + "/url", {"url": "about:blank"})
                    api.close()
                if reader:
                    reader.close()
                stop(runtime)
finally:
    driver(session, method="DELETE")
