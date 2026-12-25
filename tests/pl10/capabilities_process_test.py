"""Real Runtime IPC -> Manager C++ adapter -> loopback HTTP lab regression."""
import json
from pathlib import Path
import secrets
import select
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError
from urllib.request import Request, urlopen

from http_lab import LabHttp, ReaderPipe

def line(process):
    assert select.select([process.stdout], [], [], 5)[0], "Runtime pipe timeout"
    data = process.stdout.readline()
    assert data, "Runtime ended before reply"
    return json.loads(data)


def command(process, value):
    process.stdin.write((value + "\n").encode())
    process.stdin.flush()
    return line(process)


def stop(process):
    if process.poll() is None:
        command(process, "quit")
        process.wait(timeout=4)
    for stream in (process.stdin, process.stdout, process.stderr):
        stream.close()


def run(profile, mode):
    with tempfile.TemporaryDirectory(prefix="sbk-pl10-", dir="/tmp") as temporary:
        root = Path(temporary)
        keys, endpoint = root / "keys", root / "rpc"
        keys.mkdir(mode=0o700)
        endpoint.mkdir(mode=0o700)
        subprocess.run([str(runtime_exe), "keys", str(keys)], check=True, capture_output=True, timeout=5)
        fixture = source / f"configs/lab/{profile}.hardware.json"
        server_mode = "serve-256mib" if mode == "low-memory" else "serve"

        def start_server():
            child = subprocess.Popen([str(runtime_exe), server_mode, str(endpoint), str(keys), str(fixture)],
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            assert line(child)["event"] == "listening"
            return child

        runtime = start_server()
        reader = api = None
        try:
            reader = ReaderPipe(reader_exe, endpoint, keys, mode)
            allowed, denied = secrets.token_hex(24), secrets.token_hex(24)
            permissions = {allowed: True, denied: False}
            api = LabHttp(reader, source / "web_ui/web.html", permissions)

            def get(token=allowed, suffix="", method="GET", data=None):
                headers = {"Cookie": f"sbk_pl10_lab={token}"} if token is not None else {}
                request = Request(api.url + "/api/v1/hardware/capabilities" + suffix,
                                  data=data, headers=headers, method=method)
                try:
                    response = urlopen(request, timeout=2)
                except HTTPError as error:
                    response = error
                with response:
                    payload = json.load(response)
                    assert response.headers["Cache-Control"] == "no-store"
                    assert len(json.dumps(payload)) < 128 * 1024
                    return response.status, payload

            assert get(None)[0] == 401
            assert get(denied)[0] == 403
            assert get(suffix="?unexpected=1")[0] == 400
            assert get(method="GET", data=b"{}")[0] == 400
            assert get(method="POST")[0] == 405
            assert get()[1]["snapshot"] is None
            assert command(runtime, "start")["started"]

            def current(status):
                deadline = time.monotonic() + 12
                while time.monotonic() < deadline:
                    time.sleep(0.55)
                    code, body = get()
                    if code == status:
                        return body
                raise AssertionError(("HTTP state timeout", status, code, body))

            body = current(200)
            data = body["snapshot"]
            inventory = json.loads(fixture.read_text())
            expected = sorted((kind, p["id"], p["required"])
                              for kind in ("rs485", "ethernet") for p in inventory[f"{kind}_ports"])
            assert sorted((p["kind"], p["id"], p["required"]) for p in data["ports"]) == expected
            assert int(data["age_ns"]) <= int(data["max_age_ns"])
            assert data["provenance"] == {"simulated": True, "ready_for_control": False, "resources_verified": False}
            assert len(data["identity"]["profile_hash"]) == 64
            assert data["profile"]["id"] == profile
            assert not any(s in json.dumps(body) for s in (".secret", "labeth", "/dev/", "query.sock"))
            first_instance = data["identity"]["server_instance"]
            permissions.pop(allowed)
            assert get()[0] == 401
            permissions[allowed] = True
            time.sleep(1.1)
            assert get()[0] == 200
            assert get()[0] == 200
            assert get()[0] == 429
            stats = command(runtime, "stats")
            assert not stats["listener_closed"] and not stats["failed"]
            assert not (endpoint / "status.sock").exists() if mode == "low-memory" else True
            command(runtime, "stop-ipc")
            assert current(503)["snapshot"] is None
            stop(runtime)
            runtime = start_server()
            assert command(runtime, "start")["started"]
            restored = current(200)["snapshot"]
            assert restored["identity"]["server_instance"] != first_instance
            print(f"PASS {profile} {mode}: inventory, auth, expiry, rate, no-view, IPC stop/restart", flush=True)
        finally:
            if api:
                api.close()
            if reader:
                reader.close()
            stop(runtime)


if __name__ == "__main__":
    reader_exe, runtime_exe, source = map(Path, sys.argv[1:])
    for profile in ("lab-1rs485-1eth", "lab-2rs485-2eth", "lab-3rs485-4eth"):
        run(profile, "standard")
    run("lab-2rs485-2eth", "low-memory")
