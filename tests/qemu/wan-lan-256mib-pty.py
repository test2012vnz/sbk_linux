"""Check independent raw serial byte streams in the QEMU guest."""

from contextlib import ExitStack
import errno
import fcntl
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import termios
import time
import tty


TIOCGRS485 = 0x542E  # Linux ioctl to read struct serial_rs485.


def configure_serial(slave):
    tty.setraw(slave)
    settings = termios.tcgetattr(slave)
    settings[2] = (settings[2] & ~(termios.CSIZE | termios.PARENB | termios.CSTOPB)) | termios.CS8
    settings[4] = settings[5] = termios.B9600
    termios.tcsetattr(slave, termios.TCSANOW, settings)
    current = termios.tcgetattr(slave)
    control = current[2] & (termios.CSIZE | termios.PARENB | termios.CSTOPB)
    if current[4:6] != [termios.B9600, termios.B9600] or control != termios.CS8:
        raise RuntimeError(f"PTY serial format readback failed: {current}")


def transfer(sender, receiver, ports, payload):
    if os.write(sender, payload) != len(payload):
        raise RuntimeError("truncated PTY fixture write")
    deadline = time.monotonic() + 1.0
    data = bytearray()
    while len(data) < len(payload):
        ready, _, _ = select.select(ports, [], [], max(0.0, deadline - time.monotonic()))
        if ready != [receiver]:
            raise RuntimeError(f"PTY timed out or received data on a foreign port: {ready}")
        block = os.read(receiver, len(payload) - len(data))
        if not block:
            raise RuntimeError("PTY closed during transfer")
        data.extend(block)
    if data != payload:
        raise RuntimeError("PTY byte stream differed from input")


def rs485_ioctl(slave):
    try:
        fcntl.ioctl(slave, TIOCGRS485, bytearray(32))
    except OSError as error:
        if error.errno not in (errno.ENOTTY, errno.EOPNOTSUPP):
            raise
        return errno.errorcode[error.errno]
    return "supported"


def main():
    hardware = json.loads(Path(sys.argv[1]).read_text())
    ports = hardware["rs485_ports"]
    if not ports:
        raise RuntimeError("PTY probe requires at least one declared RS485 port")
    with ExitStack() as cleanup:
        pairs = {}
        for port in ports:
            port_id = port["id"]
            if port_id in pairs:
                raise RuntimeError(f"duplicate PTY port id: {port_id}")
            master, slave = os.openpty()
            cleanup.callback(os.close, master)
            cleanup.callback(os.close, slave)
            configure_serial(slave)
            pairs[port_id] = (master, slave)
        endpoints = [fd for pair in pairs.values() for fd in pair]
        results = {}
        rtu_probe = Path("/checkpoint/rtu-probe")
        for index, (port_id, (master, slave)) in enumerate(pairs.items()):
            identifier = port_id.encode("ascii")
            transfer(master, slave, endpoints, identifier + b"\x00\r\n\xff")
            transfer(slave, master, endpoints, identifier + b"\xff\n\r\x00")
            results[port_id] = {"directions_ok": 2, "TIOCGRS485": rs485_ioctl(slave)}
            if rtu_probe.is_file():
                output = subprocess.check_output([str(rtu_probe), str(master), os.ttyname(slave), str(index)],
                                                 pass_fds=(master,), timeout=4)
                rtu = json.loads(output)
                if rtu != {"registers": [100 + index, 200 + index], "exception_ok": True, "timeout_ok": True}:
                    raise RuntimeError(f"unexpected Modbus RTU result on {port_id}: {rtu}")
                if select.select(endpoints, [], [], 0)[0]:
                    raise RuntimeError("unexpected PTY data after Modbus RTU probe")
                results[port_id]["modbus_rtu"] = rtu
        print("PTY_PROBE_RESULT " + json.dumps({"format": "9600 8N1 raw", "ports": results}), flush=True)


if __name__ == "__main__":
    main()
