"""PUB/SUB and RPC bootstrap with actual LabRuntime in separate processes."""
import json
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time

exe, repo = sys.argv[1:]
children = []


def spawn(*arguments):
    p = subprocess.Popen([exe, *map(str, arguments)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, bufsize=0)
    children.append(p)
    return p


def read(p, timeout=4):
    assert select.select([p.stdout], [], [], timeout)[0], "lab response deadline"
    value = p.stdout.readline()
    assert value, (p.poll(), p.stderr.read().decode())
    return json.loads(value)


def command(p, text):
    p.stdin.write((text + "\n").encode())
    p.stdin.flush()
    return read(p)


def wait_view(p, predicate, timeout=4):
    end = time.monotonic() + timeout
    while True:
        value = command(p, "stats")
        if predicate(value):
            return value
        assert time.monotonic() < end, value
        time.sleep(0.04)


def memory(p):
    status = Path(f"/proc/{p.pid}/status").read_text()
    return {"peak_rss_kib": next(int(s.split()[1]) for s in status.splitlines() if s.startswith("VmHWM:")),
            "fds": len(list(Path(f"/proc/{p.pid}/fd").iterdir()))}


try:
    with tempfile.TemporaryDirectory(prefix="sbk-status-process-", dir="/tmp") as temp:
        root = Path(temp)
        keys, endpoint = root / "keys", root / "rpc"
        keys.mkdir(mode=0o700)
        endpoint.mkdir(mode=0o700)
        subprocess.run([exe, "keys", str(keys)], capture_output=True, check=True, timeout=5)
        early = spawn("watch", endpoint, keys, "allowed")
        assert read(early)["event"] == "watching"
        assert not command(early, "stats")["has_sample"]
        server = spawn("serve", endpoint, keys, Path(repo) / "configs/lab/lab-1rs485-1eth.hardware.json")
        assert read(server)["event"] == "listening"
        for basename in ("query.sock", "status.sock"):
            assert (endpoint / basename).stat().st_mode & 0o777 == 0o600
        wait_view(early, lambda v: v["state"] == "no_view")
        baseline = memory(server)
        assert command(server, "start")["started"]
        first = wait_view(early, lambda v: v["state"] == "synced")
        assert first["simulated"] and not first["ready_for_control"] and first["first_resource_usable"]
        time.sleep(0.45)
        progress = wait_view(early, lambda v: v.get("sequence", 0) > first["sequence"] and v["received_events"] > 0)
        assert progress["buffered_events"] <= 1 and progress["encoded_peak"] <= 2 * 1024 * 1024
        late = spawn("watch", endpoint, keys, "allowed")
        assert read(late)["event"] == "watching"
        wait_view(late, lambda v: v["state"] == "synced")
        assert command(late, "quit")["event"] == "consumer_stopped"
        late.wait(timeout=2)
        assert late.returncode == 0
        assert command(server, "stats")["runtime_running"]
        assert command(early, "clock-fault")["event"] == "clock_fault_injected"
        invalid = command(early, "stats")
        assert not invalid["has_sample"] and invalid["clock_failed"]
        command(early, "quit")
        early.wait(timeout=2)
        restarted = spawn("watch", endpoint, keys, "allowed")
        assert read(restarted)["event"] == "watching"
        wait_view(restarted, lambda v: v["state"] == "synced")
        after = memory(server)
        assert after["fds"] <= baseline["fds"] + 6, (baseline, after)
        assert command(server, "clock-fault")["event"] == "clock_fault_injected"
        wait_view(restarted, lambda v: not v["has_sample"])
        stopped = command(server, "stats")
        assert stopped["runtime_running"] and stopped["listener_closed"] and stopped["zap_stopped"]
        command(restarted, "quit")
        restarted.wait(timeout=2)
        final = command(server, "quit")
        assert final["runtime_stopped"] and final["encoded_live"] == 0
        server.wait(timeout=2)
        assert server.returncode == 0
        print(json.dumps({"result": "passed", "baseline": baseline, "after_churn": after,
                          "first": first, "progress": progress, "server_cleanup": final}))
finally:
    for p in children:
        if p.poll() is None:
            p.kill()
        p.wait(timeout=3)
