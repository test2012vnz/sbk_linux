#!/usr/bin/python3
"""Forward bounded lease metadata to the lab agent. This hook does no network writes."""

import json
import os
import socket
import struct
import sys
import time


def main():
    fault = int(os.environ["SBK_DHCP_FAULT_FD"])
    try:
        if len(sys.argv) != 2:
            raise ValueError("DHCP event argument")
        event = {"event": sys.argv[1], "time_ns": time.clock_gettime_ns(time.CLOCK_BOOTTIME)}
        for key in ("interface", "ip", "subnet", "router", "dns", "lease"):
            value = os.environ.get(key, "")
            if len(value) > 128:
                raise ValueError("DHCP event field limit")
            event[key] = value
        frame = json.dumps(event, separators=(",", ":")).encode()
        if len(frame) > 1024:
            raise ValueError("DHCP event frame limit")
        with socket.socket(fileno=int(os.environ["SBK_DHCP_EVENT_FD"])) as channel:
            if channel.send(frame, socket.MSG_DONTWAIT) != len(frame):
                raise OSError("incomplete DHCP event")
    except (OSError, ValueError):
        os.write(fault, struct.pack("=Q", 1))
        raise


if __name__ == "__main__":
    main()
