#!/usr/bin/env python3
"""Enroll the Horus bench IPC keys and run the isolated read-only polling peer."""

import fcntl
import json
import os
from pathlib import Path
import runpy
import shutil
import socketserver
import stat
import struct
import subprocess
import sys
import tempfile


DATA = Path("/data/horus-ota")
IPC = Path("/run/horus/ota/ipc")
MANAGER = 1101
RUNTIME = 1102
CONNECTOR = 1103
MANAGER_STARTUP = Path("/etc/sbk-edge/horus-ota/startup/manager.json")

# Destination keys use the established service file names. Only an explicit
# client's private key crosses from the temporary generation directory.
VAULTS = {
    "manager": (MANAGER, {"server.secret": "manager.secret", "observer.public": "observer.public",
                          "network.public": "network.public", "runtime.public": "runtime-to-manager.public",
                          "catalog.public": "catalog.public", "time-reader.public": "time-reader.public",
                          "connector-catalog.public": "connector-to-manager.public",
                          "source.public": "source.public", "prepared.public": "prepared.public"}),
    "runtime": (RUNTIME, {"server.secret": "runtime.secret", "allowed.public": "monitor.public",
                          "connector.public": "connector-to-runtime.public"}),
    "runtime-manager": (RUNTIME, {"runtime.secret": "runtime-to-manager.secret", "runtime.public": "runtime-to-manager.public",
                                  "server.public": "manager.public"}),
    "connector": (CONNECTOR, {"connector.secret": "connector-to-runtime.secret", "connector.public": "connector-to-runtime.public",
                              "server.public": "runtime.public"}),
    "connector-manager": (CONNECTOR, {"connector.secret": "connector-to-manager.secret", "connector.public": "connector-to-manager.public",
                                      "server.public": "manager.public"}),
    **{role: (0, {"client.secret": role + ".secret", "client.public": role + ".public", "server.public": "manager.public"})
       for role in ("source", "prepared", "catalog")},
}


def directory(path, owner, mode):
    try:
        path.mkdir(mode=0o700)
    except FileExistsError:
        pass
    else:
        os.chown(path, owner, owner, follow_symlinks=False)
        os.chmod(path, mode, follow_symlinks=False)
    check(path, owner, mode, True)


def check(path, owner, mode, is_directory=False):
    info = path.lstat()
    correct_type = stat.S_ISDIR(info.st_mode) if is_directory else stat.S_ISREG(info.st_mode) and info.st_nlink == 1
    if not correct_type or (info.st_uid, info.st_gid, stat.S_IMODE(info.st_mode)) != (owner, owner, mode):
        raise ValueError("invalid Horus provisioning file metadata")
    return info


def provision(data, ipc, manager, provisioner):
    check(data, 0, 0o755, True)
    lock_path = data / ".curve.lock"
    lock = os.open(lock_path, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        check(lock_path, 0, 0o600)
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        target = data / "credentials"
        pending = data / ".credentials-new"
        try:
            check(pending, 0, 0o755, True)
        except FileNotFoundError:
            pass
        else:
            # Only the private owner tree reserved for an interrupted enrollment.
            shutil.rmtree(pending)
        try:
            check(target, 0, 0o755, True)
        except FileNotFoundError:
            directory(pending, 0, 0o755)
            with tempfile.TemporaryDirectory(prefix="curve-", dir=ipc.parent) as name:
                generated = Path(name)
                subprocess.run([manager, "horus-curve-keys", generated], check=True, timeout=10,
                               stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
                entries = []
                for vault, (owner, keys) in VAULTS.items():
                    entries.append({"path": vault, "kind": "directory", "uid": owner, "gid": owner, "mode": 0o700})
                    for destination, source in keys.items():
                        entries.append({"path": f"{vault}/{destination}", "kind": "file", "uid": owner, "gid": owner,
                                        "mode": 0o600, "source": str(generated / source), "policy": "immutable"})
                provisioner["provision"]({"schema_version": 1, "root": str(pending), "entries": entries})
                provisioner["sync"](pending)
            os.rename(pending, target)
            provisioner["sync"](data)
        for vault, (owner, keys) in VAULTS.items():
            check(target / vault, owner, 0o700, True)
            for destination in keys:
                if check(target / vault / destination, owner, 0o600).st_size != 40:
                    raise ValueError("invalid Horus CURVE key length")
        directory(ipc, 0, 0o755)
        directory(ipc / "manager", MANAGER, 0o750)
        directory(ipc / "runtime", RUNTIME, 0o750)
    finally:
        os.close(lock)


def prepare_storage():
    config = json.loads(MANAGER_STARTUP.read_text(encoding="utf-8"))
    if "storage_media" not in config:
        return
    major, minor = os.major(Path("/data").stat().st_dev), os.minor(Path("/data").stat().st_dev)
    sys_partition = Path(f"/sys/dev/block/{major}:{minor}").resolve(strict=True)
    if not (sys_partition / "partition").is_file() or (sys_partition.parent / "device/type").read_text().strip() != "MMC":
        raise ValueError("Storage journal requires the verified eMMC userdata mount")
    device = Path("/dev") / sys_partition.name
    if not stat.S_ISBLK(device.stat().st_mode) or device.stat().st_rdev != os.makedev(major, minor):
        raise ValueError("Invalid eMMC userdata device")
    link = IPC.parent / "userdata-device"
    if link.is_symlink():
        if link.readlink() != device:
            raise ValueError("Conflicting eMMC userdata link")
    else:
        link.symlink_to(device)
    directory(IPC / "history", MANAGER, 0o750)
    directory(Path("/data/journal"), MANAGER, 0o700)


class BenchMeter(socketserver.StreamRequestHandler):
    def handle(self):
        self.connection.settimeout(2)
        try:
            while header := self.rfile.read(7):
                if len(header) != 7:
                    return
                transaction, protocol, length, unit = struct.unpack("!HHHB", header)
                if protocol != 0 or length != 6 or unit != 1:
                    return
                request = self.rfile.read(5)
                if request != struct.pack("!BHH", 4, 4000, 2):
                    return
                data = b"\x04\x04" + struct.pack("!i", 1250)
                self.wfile.write(struct.pack("!HHHB", transaction, 0, len(data) + 1, unit) + data)
        except (OSError, TimeoutError):
            return


def main():
    os.umask(0o077)
    if sys.argv[1:] == ["--meter"] and os.geteuid() == RUNTIME:
        with socketserver.TCPServer(("127.0.0.1", 15020), BenchMeter) as server:
            server.serve_forever()
        return
    if sys.argv[1:] or os.geteuid() != 0 or not os.path.ismount("/data"):
        raise ValueError("Horus provisioning requires mounted userdata")
    script = Path(__file__).with_name("sbk-edge-provision.py")
    provision(DATA, IPC, "/usr/bin/sbk-edge-manager-config-lab", runpy.run_path(str(script)))
    prepare_storage()


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError):
        sys.exit("Horus bench provisioning or meter failed")
