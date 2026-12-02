"""Observe managed polling lifecycle through the physical virtual LAN link."""

import json
import os
from pathlib import Path
import socket
import struct
import sys
import time

from nb03_iec104_master import Peer


def main(config_path, serial):
    config = json.loads(config_path.read_text())
    phases = ["boot_live", "manager_restarted", "runtime_restarted", "wan_down", "wan_restored", "lan_restored"]
    if os.environ.get("SBK_MANAGER_BOOT") != "2":
        phases[1:1] = ["config_applied", "rollback", "config_restored"]
    if os.environ.get("SBK_STARTUP_RESET") == "1":
        if os.environ.get("SBK_MANAGER_BOOT") == "2":
            phases.insert(1, "reset_persisted")
        else:
            phases.insert(phases.index("rollback") + 1, "rollback_connector_restarted")
            phases.extend(["factory_reset", "factory_reset_again"])
    results = {}
    for phase in phases:
        # Health probes deliberately stall two services before the first live
        # phase; TCG host time can exceed the guest's monotonic probe duration.
        startup_wait = 240 if phase == "boot_live" and os.environ.get("SBK_TIME_SERVICE") == "1" else 180 if phase == "boot_live" and os.environ.get("SBK_SERVICE_HEALTH") == "1" else 90
        deadline = time.monotonic() + startup_wait
        while True:
            log = serial.read_text(errors="replace") if serial.exists() else ""
            if "MANAGER_POLL_PHASE " + phase + "\n" in log:
                break
            assert "WAN_LAN_GUEST_EXIT=" not in log and time.monotonic() < deadline, (phase, log[-700:])
            time.sleep(0.05)
        with socket.create_connection((config["address"], config["iec104"]["port"]), timeout=5,
                                      source_address=("198.51.100.3", 0)) as connection:
            peer = Peer(connection)
            peer.set_started(True)
            peer.gi(config["iec104"]["common_address"])
            actual = struct.unpack_from("<fB", peer.asdu(20, 13), 9)
            assert actual == (2.5, 0), (phase, actual)
            results[phase] = actual
        if phase == "boot_live":
            try:
                with socket.create_connection(("192.0.2.20", config["iec104"]["port"]), timeout=0.3,
                                              source_address=("192.0.2.1", 0)):
                    raise AssertionError("IEC104 accepted WAN")
            except (ConnectionRefusedError, TimeoutError):
                pass
    print(json.dumps({"wan_denied": True, "managed_polling": results}))


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
