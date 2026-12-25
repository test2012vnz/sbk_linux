"""Check the Linux PL10 page with certificate verification in Firefox."""
import base64
import io
import json
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import time
from urllib.request import Request, urlopen
import zipfile

from https_test import Gateway
from p3_ports_test import Observer, TOKEN_PATHS, create_link, ip, profile, runtime_args, token


def worker(runtime, source, directory):
    assert token(TOKEN_PATHS[0]) != os.environ["P3_OUTSIDE_NETNS"]
    assert token(TOKEN_PATHS[1]) != os.environ["P3_OUTSIDE_DEVPTS"]
    assert {link["ifname"] for link in json.loads(ip("-j", "link", "show"))} == {"lo"}
    master, slave = pty.openpty()
    try:
        create_link(0)
        args = runtime_args(runtime, directory, profile(source, [os.ttyname(slave)], 1), "standard")
        observer = Observer(args)
        try:
            print("ready", flush=True)
            for action in sys.stdin:
                if action.strip() == "down":
                    ip("link", "set", "p3peer0", "down")
                    print("done", flush=True)
                else:
                    break
        finally:
            observer.close()
    finally:
        os.close(slave)
        os.close(master)


class Browser:
    def __init__(self, url, root, ca, certutil, *, ip_address=None):
        self.url = url
        profile = root / "firefox-profile"
        profile.mkdir(mode=0o700)
        env = dict(os.environ, LD_LIBRARY_PATH=str(certutil.parent.parent / "lib/x86_64-linux-gnu"))
        for args in (("-N", "--empty-password"), ("-A", "-n", "P3 test CA", "-t", "C,,", "-i", str(ca))):
            subprocess.run([certutil, "-d", "sql:" + str(profile), *args], check=True,
                           env=env, capture_output=True, timeout=8)
        archive = io.BytesIO()
        with zipfile.ZipFile(archive, "w") as output:
            for path in profile.iterdir():
                output.write(path, path.name)
        prefs = {"network.proxy.type": 1, "network.proxy.http": "127.0.0.1", "network.proxy.http_port": 1,
                 "network.proxy.ssl": "127.0.0.1", "network.proxy.ssl_port": 1,
                 "network.proxy.no_proxies_on": "localhost,127.0.0.1"}
        if ip_address:
            prefs["network.proxy.no_proxies_on"] += "," + ip_address
        reply = self.call("/session", {"capabilities": {"alwaysMatch": {"browserName": "firefox",
            "acceptInsecureCerts": False, "pageLoadStrategy": "eager",
            "moz:firefoxOptions": {"args": ["-headless"], "prefs": prefs,
                                    "profile": base64.b64encode(archive.getvalue()).decode()}}}})
        self.session = "/session/" + reply["sessionId"]
        assert not reply["capabilities"]["acceptInsecureCerts"]
        print("Firefox", reply["capabilities"]["browserVersion"], "verified TLS", flush=True)

    def call(self, path, payload=None, method=None):
        request = Request(self.url + path, None if payload is None else json.dumps(payload).encode(),
                          {"Content-Type": "application/json"}, method=method)
        with urlopen(request, timeout=15) as reply:
            return json.load(reply)["value"]

    def js(self, script):
        return self.call(self.session + "/execute/sync", {"script": script, "args": []})

    def wait(self, script, deadline=10):
        began = time.monotonic()
        while time.monotonic() - began < deadline:
            if self.js(script):
                return time.monotonic() - began
            time.sleep(0.08)
        raise AssertionError(script)

    def login(self, name, password):
        self.js("document.querySelector('#portLogin').click()")
        field = "element-6066-11e4-a52e-4f735466cecf"
        for selector, value in (("#portUser", name), ("#portPassword", password)):
            element = self.call(self.session + "/element", {"using": "css selector", "value": selector})[field]
            self.call(f"{self.session}/element/{element}/clear", {})
            self.call(f"{self.session}/element/{element}/value", {"text": value})
        self.js("document.querySelector('#portLoginForm button[type=submit]').click()")
        self.wait("return !document.querySelector('#portLoginDialog').open")

    def close(self):
        self.call(self.session, method="DELETE")


def run(manager, runtime, keys, source, certutil, url):
    assert token(TOKEN_PATHS[0]) == os.environ["P3_OUTSIDE_NETNS"]
    with tempfile.TemporaryDirectory(prefix="p3-b-", dir="/tmp") as directory:
        root = Path(directory)
        gateway = Gateway(root, manager, keys, source, "", ttl=60, idle=30, host="127.0.0.1",
                          start_runtime=False, linux_ports=True)
        browser = process = None
        try:
            process = subprocess.Popen(["unshare", "--map-current-user", "--keep-caps", "--net", sys.executable,
                                       "-B", __file__, "worker", runtime, source, root], stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, text=True)
            assert select.select([process.stdout], [], [], 5)[0]
            assert process.stdout.readline().strip() == "ready"
            browser = Browser(url, root, root / "ca.pem", certutil)
            browser.call(browser.session + "/url", {"url": gateway.origin + "/web.html#gw-ports-linux"})
            browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')")
            browser.login("denied", gateway.users["denied"])
            browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('không có quyền')")
            browser.login("reader", gateway.users["reader"])
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Carrier có link')")
            assert browser.js("return document.querySelector('#gwBody').textContent.includes('Direction chưa kiểm')")
            assert browser.js("return document.querySelector('#gwBody').textContent.includes('Linux · lab VMware')")
            began = time.monotonic()
            process.stdin.write("down\n")
            process.stdin.flush()
            assert select.select([process.stdout], [], [], 2)[0] and process.stdout.readline().strip() == "done"
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Quản trị bật · Carrier mất link')", 3)
            print(f"Firefox carrier change displayed in {time.monotonic() - began:.3f} s", flush=True)
            browser.js("document.querySelector('#gwBody a[href$=p3_eth0]').click()")
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Tuổi quan sát')")
            process.stdin.close()
            assert process.wait(timeout=5) == 0
            browser.wait("return !document.querySelector('#gwBody')?.textContent.includes('Carrier mất link')")
            print("Firefox role denial, Ethernet and PTY, detail age and IPC loss OK", flush=True)
        finally:
            try:
                if browser:
                    browser.close()
            finally:
                if process:
                    if process.poll() is None:
                        process.stdin.close()
                        process.wait(timeout=5)
                    process.stdout.close()
                gateway.close()


if __name__ == "__main__":
    os.umask(0o077)
    if sys.argv[1] == "worker":
        worker(*map(Path, sys.argv[2:]))
    else:
        run(*map(Path, sys.argv[1:6]), sys.argv[6])
