#!/usr/bin/env python3
"""Check the Horus compact userdata mount and fixed alarm store before startup."""

import json
import os
from pathlib import Path
import runpy
import stat
import subprocess
import sys
from uuid import UUID


DATA = Path("/data")
CONFIG = DATA / "horus-mx05"
ALARM_UID = 1105
USERDATA_START_SECTOR = 0x42000
USERDATA_SECTORS = 0x12000
RUNTIME_PEER = DATA / "horus-ota/credentials/runtime/mx05-alarm.public"
ENDPOINT = Path("/run/sbk-horus-mx05/ipc")


def check(path, uid, gid, mode, *, directory=False):
    info = path.lstat()
    kind_ok = stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode) and info.st_nlink == 1
    if not kind_ok or (info.st_uid, info.st_gid, stat.S_IMODE(info.st_mode)) != (uid, gid, mode):
        raise ValueError("MX05 file metadata")
    return info


def check_userdata(expected_partuuid):
    dev = check(DATA, 0, 0, 0o755, directory=True).st_dev
    identity = f"{os.major(dev)}:{os.minor(dev)}"
    entries = [line.split() for line in Path("/proc/self/mountinfo").read_text().splitlines()]
    mount, = (entry for entry in entries if entry[4] == str(DATA))
    if (mount[2] != identity or mount[3] != "/" or "rw" not in mount[5].split(",")
            or mount[mount.index("-") + 1] != "ext4"):
        raise ValueError("MX05 requires the writable Horus userdata mount")
    partition = Path("/sys/dev/block", identity).resolve(strict=True)
    if (partition.joinpath("partition").read_text().strip() != "8"
            or int(partition.joinpath("start").read_text()) != USERDATA_START_SECTOR
            or int(partition.joinpath("size").read_text()) != USERDATA_SECTORS
            or partition.parent.joinpath("device/type").read_text().strip() != "MMC"):
        raise ValueError("MX05 userdata must be on eMMC p8")
    device = Path("/dev", partition.name)
    media = device.stat()
    if not stat.S_ISBLK(media.st_mode) or media.st_rdev != dev:
        raise ValueError("MX05 userdata device mismatch")
    partuuid = subprocess.check_output(
        ["/usr/sbin/blkid", "-s", "PARTUUID", "-o", "value", str(device)], text=True, timeout=3,
    ).strip().lower()
    if UUID(partuuid) != expected_partuuid:
        raise ValueError("MX05 userdata PARTUUID mismatch")
    return dev


def main():
    if os.geteuid() != 0:
        raise ValueError("MX05 boot guard requires root")
    if sys.argv[1:] == ["--serve"]:
        launcher = runpy.run_path(str(Path(__file__).with_name("sbk-edge-supervisor.py")))
        launcher["enter_credentials"]({"uid": ALARM_UID, "gid": ALARM_UID, "groups": [1102]}, drop_bounding=True)
        program = "/usr/bin/sbk-edge-manager-config"
        os.execv(program, [program, "--mx05-config", str(CONFIG / "manager.json")])
    if sys.argv[1:]:
        raise ValueError("Invalid Horus MX05 command")
    config = check(CONFIG, 0, ALARM_UID, 0o750, directory=True)
    # The compact GPT recipe assigns an independent PARTUUID to userdata when
    # creating a model. Commissioning pins the verified UUID before first use.
    pin = CONFIG / "userdata.partuuid"
    if check(pin, 0, 0, 0o400).st_size != 37:
        raise ValueError("MX05 userdata pin size")
    expected = UUID(pin.read_text(encoding="ascii").strip())
    if expected.int == 0:
        raise ValueError("MX05 userdata pin is nil")
    dev = check_userdata(expected)
    store = CONFIG / "store"
    if config.st_dev != dev or check(store, ALARM_UID, ALARM_UID, 0o700, directory=True).st_dev != dev:
        raise ValueError("MX05 store must share the userdata volume")
    startup = CONFIG / "manager.json"
    if not 0 < check(startup, 0, ALARM_UID, 0o640).st_size <= 16384:
        raise ValueError("MX05 startup size")
    settings = json.loads(startup.read_bytes())
    if (settings["mx05"]["store"] != str(store / "alarms.db")
            or settings["mx05"]["telemetry"]["endpoint_directory"] != "/run/horus/ota/ipc/runtime"
            or settings["ipc"]["endpoint_directory"] != str(ENDPOINT)):
        raise ValueError("MX05 startup paths")
    if check(RUNTIME_PEER, 1102, 1102, 0o600).st_size != 40:
        raise ValueError("MX05 Runtime peer not provisioned")
    check(ENDPOINT.parent, 0, 0, 0o755, directory=True)
    try:
        ENDPOINT.mkdir(mode=0o700)
    except FileExistsError:
        pass
    else:
        os.chown(ENDPOINT, ALARM_UID, ALARM_UID, follow_symlinks=False)
        os.chmod(ENDPOINT, 0o750, follow_symlinks=False)
    check(ENDPOINT, ALARM_UID, ALARM_UID, 0o750, directory=True)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        sys.exit("Horus MX05 closed: invalid userdata or alarm provisioning")
