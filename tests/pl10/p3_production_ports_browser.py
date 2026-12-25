"""Firefox check over trusted HTTPS with production Runtime in an isolated network."""
import os
from pathlib import Path
import select
import sys
import subprocess
import tempfile
import time

from https_test import Gateway
from horus_ports_test import inputs as horus_inputs
from p3_ports_browser import Browser
from p3_production_ports_test import Daemon, ip, runtime_inputs, setup_links


def worker(runtime, source, root, mode):
    setup_links()
    inputs = horus_inputs if mode == "horus" else runtime_inputs
    hardware, endpoint = inputs(root, source, 1, False)
    with Daemon(runtime, hardware, "--ipc-config", endpoint) as daemon:
        ready = daemon.ready()
        print(ready["runtime_epoch"], flush=True)
        for action in sys.stdin:
            if action.strip() != "down":
                break
            ip("link", "set", "bootpeer0", "down")
            print("done", flush=True)
        daemon.stop()


def check(manager, runtime, keys, source, certutil, url, mode="production"):
    with tempfile.TemporaryDirectory(prefix="p3pb-") as path:
        root = Path(path)
        gateway = Gateway(root, manager, keys, source, "", ttl=60, idle=30, host="127.0.0.1",
                          start_runtime=False, production_ports=mode != "horus", production_uart=mode == "horus")
        process = browser = None
        try:
            process = subprocess.Popen(["unshare", "--map-current-user", "--keep-caps", "--net", sys.executable,
                                       "-B", __file__, "worker", runtime, source, root, mode],
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            assert select.select([process.stdout], [], [], 5)[0] and len(process.stdout.readline().strip()) == 32
            browser = Browser(url, root, root / "ca.pem", certutil)
            browser.call(browser.session + "/url", {"url": gateway.origin + "/web.html#gw-ports-" + mode})
            browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('chưa đăng nhập')")
            browser.login("denied", gateway.users["denied"])
            browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('không có quyền')")
            browser.login("reader", gateway.users["reader"])
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Đã xác minh danh tính')")
            if mode == "horus":
                assert browser.js("return document.querySelector('#gwBody').textContent.includes('Cổng Horus')")
                assert browser.js("return document.querySelector('#gwBody').textContent.includes('Node UART đã xác minh')")
                assert browser.js("return document.querySelector('#gwBody').textContent.includes('Không tìm thấy node UART')")
            else:
                assert browser.js("return document.querySelector('#gwBody').textContent.includes('Ethernet · Runtime production')")
                assert browser.js("return document.querySelector('#gwBody').textContent.includes('Chưa hỗ trợ trong Runtime production')")
            began = time.monotonic()
            process.stdin.write("down\n")
            process.stdin.flush()
            assert select.select([process.stdout], [], [], 2)[0] and process.stdout.readline().strip() == "done"
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Quản trị bật · Carrier mất link')", 3)
            print(f"production carrier Firefox latency_s={time.monotonic() - began:.3f}", flush=True)
            browser.js("document.querySelector('#gwBody a[href$=eth_primary]').click()")
            browser.wait(f"return location.hash.includes('{mode}-eth_primary') && Boolean(document.querySelector('#gwBody .kv'))")
            browser.js("location.hash='gw-ports-linux'")
            browser.wait("return document.querySelector('#portSnapshotStatus')?.textContent.includes('Chưa có dữ liệu quan sát Linux')")
            assert not browser.js("return document.querySelector('#gwBody').textContent.includes('eth_primary')")
            browser.js(f"location.hash='gw-ports-{mode}'")
            browser.wait("return document.querySelector('#gwBody')?.textContent.includes('Carrier mất link')")
            process.stdin.close()
            assert process.wait(timeout=5) == 0
            browser.wait("return !document.querySelector('#gwBody')?.textContent.includes('eth_primary')", 3)
            browser.js("location.hash='gw-ports-snapshot'")
            browser.wait("return Boolean(document.querySelector('#portSnapshotFile'))")
            print("production Firefox roles, port detail, source switch, loss and JSONL navigation OK", flush=True)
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
        worker(*map(Path, sys.argv[2:5]), sys.argv[5])
    else:
        check(*map(Path, sys.argv[1:6]), *sys.argv[6:])
