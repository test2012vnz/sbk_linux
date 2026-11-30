"""Startup gates and durable maintenance in an isolated child composition."""

import json
import importlib.util
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

from gateway_boot_test import Gateway
from runtime_polling_test import cleanup


def main():
    supervisor = Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py"
    with tempfile.TemporaryDirectory(prefix="sbk-startup-") as directory:
        root = Path(directory)
        script = root / "child.py"
        script.write_text('import json,sys\nprint(json.dumps({"event":"listening"}),flush=True)\n'
            'for line in sys.stdin:\n print(line.strip(),flush=True)\n')
        services = [{"id": name, "command": [sys.executable, "-B", str(script)]} for name in ("manager", "runtime", "connector")]
        services[1]["requires"] = ["manager"]
        services[2].update(requires=["runtime"], network_ready={"interface": "sbkmissing0", "address": "192.0.2.1"})
        config = {"schema_version": 1, "status_file": str(root / "status.json"), "maintenance_file": str(root / "maintenance.json"), "services": services}
        deployment = root / "services.json"
        deployment.write_text(json.dumps(config))

        def start():
            (root / "status.json").unlink(missing_ok=True)
            return subprocess.Popen([sys.executable, "-B", supervisor, deployment], stdin=subprocess.PIPE,
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)

        child = start()
        try:
            gateway = Gateway(child, root / "status.json")
            gateway.wait(lambda state: state.get("runtime", {}).get("ready"))
            for _ in range(8):
                gateway.drain()
            assert gateway.snapshot()["connector"]["pid"] is None
            assert gateway.snapshot()["connector"]["restarts"] == 0
            gateway.control({"action": "maintenance", "enabled": True, "services": ["runtime", "connector"]})
            gateway.wait(lambda state: gateway.maintenance() and gateway.maintenance()["phase"] == "quiesced")
            token = gateway.maintenance()["token"]
            gateway.control({"action": "maintenance", "enabled": False})
            for _ in range(4):
                gateway.drain()
            assert gateway.maintenance()["phase"] == "quiesced"
            child.send_signal(signal.SIGTERM)
            assert child.wait(timeout=5) == 0
        finally:
            cleanup(child)
        specification = importlib.util.spec_from_file_location("supervisor", supervisor)
        module = importlib.util.module_from_spec(specification)
        specification.loader.exec_module(module)
        saved_marker = (root / "maintenance.json").read_bytes()
        previous = subprocess.Popen([sys.executable, "-B", str(script)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
            marker = {"schema_version": 1, "token": "b" * 32, "services": ["runtime", "connector"], "phase": "held",
                "origin_boot_id": boot, "processes": {"runtime": {"pid": previous.pid, "birth": module.process_identity(previous.pid)}}}
            (root / "maintenance.json").write_text(json.dumps(marker))
            child = start()
            try:
                gateway = Gateway(child, root / "status.json")
                gateway.wait(lambda state: bool(state))
                for _ in range(6):
                    gateway.drain()
                assert gateway.snapshot()["manager"]["pid"] is None
                assert gateway.maintenance()["phase"] == "held"
                previous.terminate()
                previous.wait(timeout=3)
                gateway.wait(lambda state: state["manager"]["ready"] and gateway.maintenance()["phase"] == "quiesced")
                assert gateway.snapshot()["runtime"]["pid"] is None
                child.send_signal(signal.SIGTERM)
                assert child.wait(timeout=5) == 0
            finally:
                cleanup(child)
        finally:
            cleanup(previous)
            (root / "maintenance.json").write_bytes(saved_marker)
        child = start()
        try:
            gateway = Gateway(child, root / "status.json")
            gateway.wait(lambda state: state.get("manager", {}).get("ready") and state["runtime"]["paused"])
            assert gateway.snapshot()["runtime"]["pid"] is None
            assert gateway.maintenance()["token"] == token
            gateway.send("manager", json.dumps({"event": "factory_reset", "outcome": "completed", "token": token}))
            gateway.wait(lambda state: gateway.maintenance()["phase"] == "completed")
            gateway.control({"action": "maintenance", "enabled": False})
            gateway.wait(lambda state: state["runtime"]["ready"])
            child.send_signal(signal.SIGTERM)
            assert child.wait(timeout=5) == 0
        finally:
            cleanup(child)
        for dependency in ("missing", "connector"):
            services[0]["requires"] = [dependency]
            deployment.write_text(json.dumps(config))
            result = subprocess.run([sys.executable, "-B", supervisor, deployment], input=b"", capture_output=True, timeout=3)
            assert result.returncode != 0 and b"service_started" not in result.stdout
        print(json.dumps({"network_gate": True, "restart_budget_unused": True, "maintenance_reopened": True,
                          "pending_release_denied": True, "invalid_dependency_rejected": True}))


if __name__ == "__main__":
    main()
