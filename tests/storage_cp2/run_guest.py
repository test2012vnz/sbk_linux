#!/usr/bin/env python3
"""Exercise storage hotplug against an isolated QEMU guest and two disk images."""

import argparse
import json
from pathlib import Path
import selectors
import socket
import subprocess
import time
import uuid


def execute(stream, command, arguments=None):
    request = {"execute": command}
    if arguments is not None:
        request["arguments"] = arguments
    stream.write(json.dumps(request).encode() + b"\r\n")
    while line := stream.readline():
        reply = json.loads(line)
        if "error" in reply:
            raise RuntimeError(reply["error"])
        if "return" in reply:
            return
    raise RuntimeError(f"QMP closed on {command}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("qemu", "kernel", "initrd", "emmc", "sd", "work"):
        parser.add_argument(f"--{argument}", type=Path, required=True)
    parser.add_argument("--firmware-dir", type=Path)
    parser.add_argument("--mqtt", action="store_true", help="Enable user-mode networking to the VMware loopback broker")
    parser.add_argument("--sd-partuuid", type=uuid.UUID)
    parser.add_argument("--wrong-sd", type=Path, help="Attach the wrong-partition fixture before the expected SD")
    options = parser.parse_args()
    if options.sd_partuuid and not options.mqtt:
        parser.error("--sd-partuuid requires --mqtt")
    if options.wrong_sd and not options.sd_partuuid:
        parser.error("--wrong-sd requires --sd-partuuid")
    control = options.work / "qmp.sock"
    command = [str(options.qemu), "-M", "virt", "-cpu", "cortex-a53", "-m", "256", "-smp", "2",
               "-display", "none", "-serial", "stdio", "-monitor", "none", "-no-reboot",
               "-kernel", str(options.kernel), "-initrd", str(options.initrd),
               "-append", "rdinit=/init console=ttyAMA0 panic=1",
               "-qmp", f"unix:{control},server=on,wait=off",
               "-drive", f"if=none,file={options.emmc},format=raw,id=emmc",
               "-device", "virtio-blk-device,drive=emmc", "-device", "pcie-root-port,id=sdport,slot=1"]
    if options.firmware_dir:
        command += ["-L", str(options.firmware_dir)]
    if options.mqtt:
        boot_options = command.index("-append") + 1
        command[boot_options] += f" sbk.fixture_utc={int(time.time())}"
        if options.sd_partuuid:
            command[boot_options] += f" sbk.sd_partuuid={options.sd_partuuid}"
        if options.wrong_sd:
            command += ["-device", "pcie-root-port,id=wrongport,slot=2"]
        command += ["-netdev", "user,id=nbnet,ipv6=off", "-device", "virtio-net-device,netdev=nbnet"]
    else:
        command += ["-net", "none"]
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL) as guest:
        try:
            watch = selectors.DefaultSelector()
            watch.register(guest.stdout, selectors.EVENT_READ)
            deadline = time.monotonic() + 150
            included = [False, False]
            while time.monotonic() < deadline:
                if not watch.select(timeout=1):
                    continue
                line = guest.stdout.readline()
                if not line:
                    break
                print(line.decode(errors="replace").rstrip(), flush=True)
                if b"CP2 WITHOUT_SD PASS" in line or b"CP2 WRONG_SD DENIED" in line:
                    wrong = options.wrong_sd and b"CP2 WITHOUT_SD PASS" in line
                    disk = options.wrong_sd if wrong else options.sd
                    name = "wrong-sd" if wrong else "sd-media"
                    bus = "wrongport" if wrong else "sdport"
                    with socket.socket(socket.AF_UNIX) as qmp:
                        qmp.settimeout(5)
                        qmp.connect(str(control))
                        with qmp.makefile("rwb", buffering=0) as stream:
                            json.loads(stream.readline())
                            execute(stream, "qmp_capabilities")
                            execute(stream, "blockdev-add", {"node-name": name, "driver": "raw",
                                                            "file": {"driver": "file", "filename": str(disk)}})
                            execute(stream, "device_add", {"driver": "virtio-blk-pci", "drive": name,
                                                            "bus": bus, "id": name + "-device"})
                    included[0] = not wrong
                if b"CP2 GUEST PASS" in line:
                    included[1] = True
                    break
                if b"CP2 FAIL" in line:
                    break
            if not all(included):
                raise RuntimeError("guest hotplug checkpoint incomplete")
            if guest.wait(timeout=15) != 0:
                raise RuntimeError("guest exited with an error")
        finally:
            if guest.poll() is None:
                guest.kill()


if __name__ == "__main__":
    main()
