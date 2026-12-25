#!/usr/bin/env python3
"""Run the verified pre-install A2 r28 retirement on the Horus bench console."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import stat
import subprocess


DIRECTORY = Path("/run/horus-p9-recovery")
CID_SHA256 = "e30af96c50e231acade13f036e89dab9d93360afe12a561c9afcf292446e83f2"
JOB = "8a2b6cbaf194beb326bece4005dbf1d5"
BUNDLE = "3ee45f3bc10c0838c6f2dfd918595646a35cf2d0cc2cb138fc1a544c8f58123d"
DB = "/data/horus-ota/archive/evn.db"
WEB = ("sbk-horus-web.service", "sbk-horus-web-ota.service")
SUPERVISOR = "sbk-horus-ota-supervisor.service"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def run(*args):
    return subprocess.check_output(args, timeout=45, text=True).strip()


def pinned(name, mode, digest):
    file = DIRECTORY / name
    info = file.lstat()
    require(re.fullmatch("[a-f0-9]{64}", digest) and stat.S_ISREG(info.st_mode) and info.st_uid == 0
            and info.st_nlink == 1 and stat.S_IMODE(info.st_mode) == mode
            and hashlib.sha256(file.read_bytes()).hexdigest() == digest, f"wrong protected input {name}")
    return file


def check_board():
    require(os.geteuid() == 0, "maintenance requires Root console")
    directory = DIRECTORY.lstat()
    require(stat.S_ISDIR(directory.st_mode) and directory.st_uid == 0
            and stat.S_IMODE(directory.st_mode) == 0o700, "input directory is not protected")
    model = Path("/sys/firmware/devicetree/base/model").read_bytes().rstrip(b"\0")
    require(model == b"Forlinx OK3562-C Board", "unexpected board model")
    source = run("findmnt", "-nro", "SOURCE", "--mountpoint", "/")
    found = re.fullmatch(r"/dev/(mmcblk[01])p7", source)
    require(found, "B1 is not mounted from Horus eMMC")
    device = found[1]
    cid = Path(f"/sys/block/{device}/device/cid").read_bytes()
    require(hashlib.sha256(cid).hexdigest() == CID_SHA256, "Horus eMMC does not match the verified backup")
    for mount, part in (("/data", 8), ("/run/horus/ota/stage", 9), ("/run/horus/ota/archive", 10)):
        require(run("findmnt", "-nro", "SOURCE", "--mountpoint", mount) == f"/dev/{device}p{part}",
                f"unexpected source for {mount}")
    require(run("/usr/sbin/horus-bootctl", "status") == "running=B trial=0 stable=B generation=2 attempts_left=0",
            "expected B1 stable generation 2 before retirement")
    return device


def audit(sqlite, keep):
    text = run(sqlite, "-readonly", "-batch", "-bail", DB,
        "BEGIN; PRAGMA quick_check; "
        "SELECT cursor,last_seq,expired,(SELECT count(*) FROM sample),"
        "(SELECT count(*) FROM sample WHERE seq>station.cursor) FROM station WHERE id=1; "
        "SELECT seq,utc_ms,offset_min,valid,hex(payload) FROM sample "
        f"WHERE seq<={keep} ORDER BY seq; COMMIT;")
    lines = text.splitlines()
    require(len(lines) >= 2 and lines[0] == "ok", "IEC104 quick_check failed")
    cursor, last, expired, count, pending = map(int, lines[1].split("|"))
    expected = len(lines) - 2
    require(pending >= 255 and expected >= 255 and count <= 256 and last >= cursor,
            "IEC104 archive does not have the expected pending records")
    return {"cursor": cursor, "last": last, "expired": expired, "records": count, "pending": pending,
            "retained_count": expected, "retained_sha256": hashlib.sha256("\n".join(lines[2:]).encode()).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("owner_sha256")
    parser.add_argument("sqlite_sha256")
    parser.add_argument("--retire", action="store_true")
    args = parser.parse_args()
    os.umask(0o077)
    device = check_board()
    owner = runpy.run_path(str(pinned("owner.py", 0o600, args.owner_sha256)))
    sqlite = pinned("horus-sqlite3", 0o700, args.sqlite_sha256)
    # IEC104 opens the archive with exclusive locking. Stop its owner and
    # let SQLite close normally before auditing the local database.
    try:
        run("systemctl", "stop", *WEB)
        run("systemctl", "stop", SUPERVISOR)
        before = audit(sqlite, 2**63 - 1)
        pair = owner["verify_pair"](device)
        require(pair["slots"]["B"]["manifest"] == owner["B1_MANIFEST"], "B1 fallback manifest differs")
        print(json.dumps({"event": "horus_r27_web_retirement_preflight", "archive": before, "job": JOB}), flush=True)
        if not args.retire:
            return
        retired = owner["retire_failed_web"](device, JOB, BUNDLE)
        after = audit(sqlite, before["last"])
        require(all(before[key] == after[key] for key in ("cursor", "expired", "retained_count", "retained_sha256")),
                "IEC104 original samples or cursor changed")
        require(owner["verify_pair"](device) == pair, "retained B1 or registry changed")
        run("systemctl", "start", SUPERVISOR)
        health = owner["verify_b1_health"](device)
    finally:
        run("systemctl", "start", SUPERVISOR)
        run("systemctl", "start", *reversed(WEB))
    print(json.dumps({"event": "horus_r27_web_retirement", "job": JOB, "outcome": retired,
                      "health": health, "archive": after}), flush=True)


if __name__ == "__main__":
    main()
