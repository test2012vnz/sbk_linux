"""Guest-only OP02 checks. Root sets up storage, lab processes use UID 21001."""

import hashlib
import json
import os
from pathlib import Path
import subprocess
import threading
import time


BASE = Path("/opt/sbk-op02")
SOURCE = BASE / "src"
REPORTS = Path("/data/reports")


def counters(path):
    return {line.split(":", 1)[0]: int(line.split()[1]) for line in path.read_text().splitlines()
            if ":" in line and len(line.split()) >= 2 and line.split()[1].isdigit()}


def main():
    result = {"format": "sbk.op02.qemu-result", "version": 1, "ok": False,
              "phases": [], "memory": {}, "filesystems": {}, "nics": {}}
    memory_errors = []
    stop = threading.Event()

    def sample_memory():
        try:
            while not stop.is_set():
                memory = counters(Path("/proc/meminfo"))
                if memory["SwapTotal"] or 4 * memory["MemAvailable"] < memory["MemTotal"]:
                    raise RuntimeError("guest memory gate")
                state = result["memory"]
                state["total_kib"] = memory["MemTotal"]
                state["min_available_kib"] = min(state.get("min_available_kib", memory["MemAvailable"]), memory["MemAvailable"])
                state["samples"] = state.get("samples", 0) + 1
                for entry in Path("/proc").glob("[0-9]*/comm"):
                    try:
                        if entry.read_text().strip() == "manager-lab":
                            pss = counters(entry.parent / "smaps_rollup")["Pss"]
                            state["max_manager_pss_kib"] = max(state.get("max_manager_pss_kib", 0), pss)
                    except (FileNotFoundError, ProcessLookupError):
                        pass
                stop.wait(0.1)
        except Exception as error:
            memory_errors.append(type(error).__name__ + ": " + str(error))

    sampler = threading.Thread(target=sample_memory)
    sampler.start()
    try:
        if os.uname().machine != "aarch64" or os.cpu_count() != 2:
            raise RuntimeError("guest ABI")
        if not 196608 <= counters(Path("/proc/meminfo"))["MemTotal"] <= 262144:
            raise RuntimeError("guest RAM profile")
        package = json.loads((BASE / "manifest.json").read_text())
        for entry in package["files"]:
            path = Path("/") / entry["path"]
            if entry["kind"] == "file" and hashlib.sha256(path.read_bytes()).hexdigest() != entry["sha256"]:
                raise RuntimeError("guest package hash: " + entry["path"])
            if entry["kind"] == "symlink" and (not path.is_symlink() or os.readlink(path) != entry["target"]):
                raise RuntimeError("guest package link: " + entry["path"])
        macs = {}
        for path in Path("/sys/class/net").glob("*/address"):
            if path.parent.name != "lo":
                macs[path.parent.name] = path.read_text().strip()
        expected = set(json.loads((BASE / "nics.json").read_text()).values())
        if len(macs) != 2 or set(macs.values()) != expected:
            raise RuntimeError("guest NIC profile")
        result["nics"] = macs
        for label in ("/data/work", "/quota/events"):
            info = os.statvfs(label)
            result["filesystems"][label] = {"device": os.stat(label).st_dev,
                "bytes": info.f_blocks * info.f_frsize, "available_bytes": info.f_bavail * info.f_frsize}
        if os.stat("/data/work").st_dev == os.stat("/quota/events").st_dev:
            raise RuntimeError("quota and config share a filesystem")

        def run(name, command):
            env = dict(os.environ, TMPDIR="/data/work", PYTHONDONTWRITEBYTECODE="1")
            start = time.monotonic()
            call = subprocess.run(command, env=env, user=21001, group=21001, extra_groups=[],
                                  capture_output=True, timeout=150, text=True)
            (REPORTS / (name + ".log")).write_text(call.stdout + call.stderr)
            result["phases"].append({"name": name, "exit_code": call.returncode,
                                      "elapsed_seconds": round(time.monotonic() - start, 3)})
            if call.returncode:
                raise RuntimeError("phase failed: " + name)

        component_cases = {
            "journal-test": ("reopen", "retention", "capacity", "validation", "foreign", "exclusive", "wal_recovery"),
            "alarm-test": ("debounce", "bounded", "recovery", "validation", "context", "integration"),
            "projection-test": ("confirmation", "slot", "stop", "fence", "reopen", "mailbox", "service",
                                "service_path", "service_alarm_version", "alarm_source", "alarm_projection"),
            "utc-test": (None,), "reset-test": (None,)}
        for program, cases in component_cases.items():
            for case in cases:
                run(program + ("-" + case if case else ""), [str(BASE / "bin" / program)] + ([case] if case else []))
        tests = SOURCE / "apps/manager/observability/tests"
        for name, filename in (("process", "manager_process_test.py"), ("reset-process", "manager_reset_process_test.py")):
            run(name, ["python3", "-B", str(tests / filename), str(BASE / "bin/manager-lab"),
                       str(SOURCE / "tests/fixtures/config/site")])
        run("quota", ["python3", "-B", str(tests / "quota_process_test.py"), str(BASE / "bin/manager-lab"),
                      str(SOURCE / "tests/fixtures/config/site"), "/quota/events"])
        if list(Path("/data/work").iterdir()):
            raise RuntimeError("test scratch remains")
        if memory_errors:
            raise RuntimeError(memory_errors[0])
        if not result["memory"].get("max_manager_pss_kib"):
            raise RuntimeError("no Manager PSS samples")
        result["ok"] = True
    except Exception as error:
        result["error"] = type(error).__name__ + ": " + str(error)
    finally:
        stop.set()
        sampler.join()
        for path in sorted(REPORTS.glob("*.log")):
            text = path.read_text()
            if len(text.encode()) > 65536:
                result["ok"] = False
                result["error"] = "guest log exceeds export bound"
                continue
            print("OP02_LOG=" + json.dumps({"name": path.stem, "text": text,
                  "sha256": hashlib.sha256(text.encode()).hexdigest()}), flush=True)
        (REPORTS / "result.json").write_text(json.dumps(result, sort_keys=True))
        print("OP02_REPORT=" + json.dumps(result, sort_keys=True), flush=True)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
