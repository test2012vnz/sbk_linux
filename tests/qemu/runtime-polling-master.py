"""Read Runtime-owned polling telemetry through the QEMU LAN interface."""

import json
from pathlib import Path
import socket
import struct
import sys
import time

from nb03_iec104_master import Peer


def main(config_path, serial):
    config = json.loads(config_path.read_text())
    options = config["iec104"]
    results = {}
    for phase in ("live", "fault", "restored", "wan_down", "wan_restored", "device_offline", "runtime_down", "runtime_restarted"):
        deadline = time.monotonic() + 70
        while True:
            log = serial.read_text(errors="replace") if serial.exists() else ""
            if "RUNTIME_POLL_PHASE " + phase + "\n" in log:
                break
            assert "WAN_LAN_GUEST_EXIT=" not in log and time.monotonic() < deadline, (phase, log[-500:])
            time.sleep(0.05)
        with socket.create_connection((config["address"], options["port"]), timeout=5,
                                      source_address=("198.51.100.3", 0)) as connection:
            peer = Peer(connection)
            peer.set_started(True)
            peer.gi(options["common_address"])
            data = peer.asdu(20, 13)
            assert struct.unpack_from("<H", data, 4)[0] == options["common_address"]
            assert int.from_bytes(data[6:9], "little") == 1
            reading = struct.unpack_from("<fB", data, 9)
            expected = (0, 0x80) if phase in {"fault", "device_offline", "runtime_down"} else (2.5, 0)
            assert reading == expected, (phase, reading)
            results[phase] = list(reading)
            if phase == "live":
                try:
                    with socket.create_connection(("192.0.2.20", options["port"]), timeout=0.3,
                                                  source_address=("192.0.2.1", 0)):
                        raise AssertionError("IEC104 accepted WAN")
                except (ConnectionRefusedError, TimeoutError):
                    pass
    print(json.dumps({"wan_denied": True, "iec104_polling": results}))


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
