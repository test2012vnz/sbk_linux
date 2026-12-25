"""Run the managed polling entry points while the configured SD is missing."""

import json
import os
from pathlib import Path
import select
import sys
import tempfile
import time

from manager_polling_test import exercise
from runtime_polling_test import event


def next_event(process, name, deadline):
    while time.monotonic() < deadline and select.select([process.stdout], [], [], max(0, deadline - time.monotonic()))[0]:
        line = process.stdout.readline()
        if not line:
            break
        item = json.loads(line)
        if item["event"] == name:
            return item
    raise AssertionError(f"Missing {name} event")


def check_storage(info, start):
    root = info["root"]
    history = root / "history-rpc"
    history.mkdir(mode=0o700)
    sd = root / "sd"
    userdata = root / "data"
    for directory in (sd / "history", sd / "outbox", userdata / "history", userdata / "journal"):
        directory.mkdir(mode=0o700, parents=True)
    listener = history / "samples.sock"
    settings = info["manager_settings"] | {"health_reporting": True, "storage_media": {
        "socket": str(listener), "runtime_uid": os.getuid(),
        "sd_data": {"mount": str(sd), "device": str(root / "no-sd-device")},
        "emmc_userdata": {"mount": str(userdata), "device": str(root / "no-emmc-device")},
    }}
    manager_settings = root / "manager-history.json"
    manager_settings.write_text(json.dumps(settings))
    runtime_settings = info["runtime_settings"]
    config = json.loads(runtime_settings.read_text()) | {"history_socket": str(listener)}
    runtime_settings.write_text(json.dumps(config))
    manager = start(info["manager"], "run-config", manager_settings)
    event(manager, "listening")
    runtime = start(info["runtime"], runtime_settings)
    event(runtime, "runtime_service_ready")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        status = next_event(manager, "history_storage", deadline)
        assert not status["online"], status
        if status["dropped"]:
            break
    else:
        raise AssertionError("polling snapshots did not reach the history worker")
    active = next_event(runtime, "runtime_config_status", deadline)
    while not active["applied"] and time.monotonic() < deadline:
        active = next_event(runtime, "runtime_config_status", deadline)
    assert active["applied"] and active["active_revision"] == 1, active
    candidate = root / "polling-while-storage-missing.json"
    candidate.write_text(json.dumps(info["logical"] | {"poll_interval_ms": 250}))
    request = "save-polling " + json.dumps({"path": str(candidate), "expected_revision": 1}) + "\n"
    manager.stdin.write(request.encode())
    saved = next_event(manager, "polling_saved", deadline)
    assert saved["revision"] == 2 and saved["saved"], saved
    for base in (sd, userdata):
        assert not any(base.rglob("*.db*")), list(base.rglob("*.db*"))
    return {"runtime_applied": active["active_revision"], "polling_saved": saved["revision"],
            "history_unavailable": True, "frames_reached_manager": status["dropped"],
            "fallback_files": 0}


if __name__ == "__main__":
    if os.getuid() == 0:
        raise SystemExit("Run the process fixture under the nonroot Runtime UID.")
    with tempfile.TemporaryDirectory(prefix="sbk-history-service-") as path:
        print(json.dumps(exercise(*sys.argv[1:], Path(path), bootstrap=check_storage)))
