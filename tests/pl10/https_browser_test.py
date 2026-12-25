"""Firefox checks with certificate verification enabled and a private CA store."""
import base64
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from urllib.request import Request, urlopen
import zipfile

from https_test import Gateway
from capabilities_process_test import command

manager, runtime, source, root, certutil = map(Path, sys.argv[1:6])
driver_url = sys.argv[6]
os.umask(0o077)
gateway = Gateway(root, manager, runtime, source, "lab-2rs485-2eth", ttl=20, idle=10)
session = None


def driver(path, payload=None, method=None):
    request = Request(driver_url + path, None if payload is None else json.dumps(payload).encode(),
                      {"Content-Type": "application/json"}, method=method)
    with urlopen(request, timeout=30) as reply:
        return json.load(reply)["value"]


def js(script):
    return driver(session + "/execute/sync", {"script": script, "args": []})


def wait(predicate):
    end = time.monotonic() + 12
    while time.monotonic() < end:
        if predicate():
            return
        time.sleep(0.1)
    raise AssertionError("Firefox state timeout")


def login(username):
    js("document.querySelector('#portLogin').click()")
    user = driver(session + "/element", {"using": "css selector", "value": "#portUser"})
    password = driver(session + "/element", {"using": "css selector", "value": "#portPassword"})
    field = "element-6066-11e4-a52e-4f735466cecf"
    driver(f"{session}/element/{user[field]}/clear", {})
    driver(f"{session}/element/{user[field]}/value", {"text": username})
    driver(f"{session}/element/{password[field]}/value", {"text": gateway.users[username]})
    js("document.querySelector('#portLoginForm button[type=submit]').click()")
    wait(lambda: js("return !document.querySelector('#portLoginDialog').open"))
    assert js("return document.querySelector('#portPassword').value") == ""


try:
    profile = root / "firefox-profile"
    profile.mkdir(mode=0o700)
    environment = dict(os.environ, LD_LIBRARY_PATH=str(certutil.parent.parent / "lib/x86_64-linux-gnu"))
    for arguments in (("-N", "--empty-password"), ("-A", "-n", "PL10 test CA", "-t", "C,,", "-i", str(root / "ca.pem"))):
        subprocess.run([str(certutil), "-d", "sql:" + str(profile), *arguments], check=True,
                       env=environment, capture_output=True, timeout=8)
    archive = io.BytesIO()
    with zipfile.ZipFile(archive, "w") as zipped:
        for path in profile.iterdir():
            zipped.write(path, path.name)
    preferences = {"network.proxy.type": 1, "network.proxy.http": "127.0.0.1", "network.proxy.http_port": 1,
                   "network.proxy.ssl": "127.0.0.1", "network.proxy.ssl_port": 1,
                   "network.proxy.no_proxies_on": "localhost,127.0.0.1"}
    created = driver("/session", {"capabilities": {"alwaysMatch": {"browserName": "firefox", "acceptInsecureCerts": False,
        "pageLoadStrategy": "eager", "moz:firefoxOptions": {"args": ["-headless"], "prefs": preferences,
        "profile": base64.b64encode(archive.getvalue()).decode()}}}})
    session = "/session/" + created["sessionId"]
    assert not created["capabilities"]["acceptInsecureCerts"]
    print("Firefox", created["capabilities"]["browserVersion"], "verified TLS", flush=True)
    driver(session + "/url", {"url": gateway.origin + "/web.html#gw-ports-live"})
    wait(lambda: js("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')"))
    login("denied")
    wait(lambda: js("return document.querySelector('#portSnapshotStatus')?.textContent.includes('không có quyền')"))
    print("PASS Firefox denied role receives no port data", flush=True)
    login("reader")
    assert command(gateway.runtime, "start")["started"]
    wait(lambda: js("return document.querySelectorAll('#gwBody tbody tr').length") == 4)
    assert js("return document.cookie.indexOf('__Host-sbk_session')") == -1
    js("document.querySelector('#gwBody tbody a').click()")
    wait(lambda: js("return !!document.querySelector('#gwBody .kv')"))
    print("PASS Firefox form login, HttpOnly session and live port details", flush=True)
    js("document.querySelector('#portLogout').click()")
    wait(lambda: js("return document.querySelectorAll('#gwWrap [data-s^=lab-]').length") == 0)
    wait(lambda: js("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')"))
    print("PASS Firefox logout removes current capabilities", flush=True)
    login("reader")
    wait(lambda: js("return document.querySelectorAll('#gwWrap [data-s^=lab-]').length") == 4)
    command(gateway.runtime, "stop-ipc")
    wait(lambda: js("return document.querySelectorAll('#gwWrap [data-s^=lab-]').length") == 0)
    print("PASS Firefox IPC loss clears live port data", flush=True)
finally:
    if session:
        driver(session, method="DELETE")
    gateway.close()
