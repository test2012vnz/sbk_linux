"""Native multi-process query composition; all keys/endpoints are temporary."""
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time

exe, repo = sys.argv[1:]


def read(process, timeout=4):
    if not select.select([process.stdout], [], [], timeout)[0]:
        raise AssertionError("lab output deadline")
    line = process.stdout.readline()
    assert line, ("early exit", process.poll(), process.stderr.read().decode())
    return json.loads(line)


def command(process, text):
    process.stdin.write((text + "\n").encode())
    process.stdin.flush()
    return read(process)


def memory(pid):
    status = Path(f"/proc/{pid}/status").read_text()
    hwm = next(int(line.split()[1]) for line in status.splitlines() if line.startswith("VmHWM:"))
    return {"peak_rss_kib": hwm, "fds": len(list(Path(f"/proc/{pid}/fd").iterdir()))}


with tempfile.TemporaryDirectory(prefix="sbk-ipc-process-", dir="/tmp") as temp:
    root = Path(temp)
    keys, endpoint = root / "keys", root / "rpc"
    for path in (keys, endpoint):
        path.mkdir(mode=0o700)
    subprocess.run([exe, "keys", str(keys)], check=True, capture_output=True, timeout=5)
    assert all((p.stat().st_mode & 0o777) == 0o600 for p in keys.iterdir())

    def query(key="allowed", operation="status", timeout=1200, pin="server"):
        p = subprocess.run([exe, "query", str(endpoint), str(keys), key, operation, str(timeout), pin], capture_output=True, timeout=5)
        assert p.returncode in (0, 2), p.stderr.decode()
        return json.loads(p.stdout)

    server = subprocess.Popen([exe, "serve", str(endpoint), str(keys), str(Path(repo) / "configs/lab/lab-1rs485-1eth.hardware.json")],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    try:
        assert read(server)["event"] == "listening"
        baseline = memory(server.pid)
        assert (endpoint / "query.sock").stat().st_mode & 0o777 == 0o600
        before_start = query(operation="snapshot")
        assert before_start.get("error") == "view_unavailable", json.dumps(before_start, sort_keys=True)
        assert command(server, "start")["started"]
        time.sleep(0.22)
        snapshot = query(operation="snapshot")
        assert snapshot["kind"] == "snapshot" and snapshot["simulated"] and not snapshot["ready_for_control"]
        assert query(key="denied")["error"] == "forbidden"
        assert "failure" in query(key="unknown", timeout=350)
        assert "failure" in query(pin="wrong-server", timeout=350)
        # Separate consumer lifetimes and connection churn share the same key;
        # the principal/session limit must stay bounded and not kill Runtime.
        for _ in range(4):
            time.sleep(0.41)
            reply = query()
            assert reply.get("kind") == "service_status", reply
        time.sleep(0.15)
        after = memory(server.pid)
        stats = command(server, "stats")
        assert stats["runtime_running"] and stats["pending_peak"] <= 32
        assert stats["encoded_peak"] <= 2 * 1024 * 1024
        assert after["fds"] <= baseline["fds"] + 4, (baseline, after)
        assert command(server, "clock-fault")["event"] == "clock_fault_injected"
        time.sleep(0.12)
        fault = command(server, "stats")
        assert fault["clock_failed"] and fault["listener_closed"] and fault["zap_stopped"] and fault["runtime_running"]
        final = command(server, "quit")
        assert final["runtime_stopped"] and final["encoded_live"] == 0
        server.wait(timeout=2)
        assert server.returncode == 0
        print(json.dumps({"result": "passed", "baseline": baseline, "after_churn": after, "metrics": stats}))
    finally:
        if server.poll() is None:
            server.kill()
            server.wait(timeout=3)
