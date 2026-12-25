#!/usr/bin/env python3
"""Prepare and check the OTA storage partitions for the Horus R1 bench profile."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

from build_bsp import measure
from build_linux61_ab import BOARD, FS_FEATURES, ROM_FILES as COMPACT_FILES
from build_linux61_compact import CAPACITY, GPT_TRAILER, SECTOR, read_layout


PROFILE = "horus-r1-ota-bench"
PARAMETER = BOARD.parent / PROFILE / "parameter.txt"
COMPACT_PROFILE = "horus-r1-ota-compact"
COMPACT_PARAMETER = BOARD.parent / COMPACT_PROFILE / "parameter.txt"
DISK_MODEL_BYTES = 1024**3
MIB = 1024**2
STORAGE = ("ota_stage", "ota_archive")
MOUNTS = {"ota_stage": "/run/horus/ota/stage", "ota_archive": "/run/horus/ota/archive"}
SLOT_MOUNTS = {"rootfs": "/run/horus/ota/slot-a", "rootfs_b": "/run/horus/ota/slot-b"}
OWNER_ROOTS = {"ota_stage": ("candidate", "control"), "ota_archive": (
    "slot-a", "slot-b", "references", "install-context", "selection", "metadata-jobs", "root-records", "abandonment")}
FILES = {**COMPACT_FILES, "ota_archive": "ota_archive.img"}
MAX_BUNDLE_BYTES = 56 * MIB
RETAINED_PER_SLOT = 2  # installed_catalog.hpp
RESERVE_BYTES = 8 * MIB
COMPACT_BUNDLE_BYTES = 50 * MIB
COMPACT_EVIDENCE_BYTES = 256 * 1024
COMPACT_ARCHIVE_RESERVE_BYTES = 2 * MIB


def load_layout(compact=False):
    baseline, baseline_ids = read_layout(BOARD / "parameter.txt", set(COMPACT_FILES), {"rootfs", "rootfs_b"})
    parameter = COMPACT_PARAMETER if compact else PARAMETER
    capacity = CAPACITY if compact else DISK_MODEL_BYTES
    parts, ids = read_layout(parameter, set(FILES), {"rootfs", "rootfs_b", *STORAGE}, capacity=capacity)
    mutable = {"ota_stage", "userdata"} if compact else {"ota_stage"}
    if list(parts) != [*COMPACT_FILES, "ota_archive"] or any(
        part != parts[name] for name, part in baseline.items() if name not in mutable
    ) or any(value != ids[name] for name, value in baseline_ids.items()):
        raise ValueError("Bench layout changes an existing boot or data partition")
    if compact:
        expected = {"userdata": (132, 36), "ota_stage": (168, 64), "ota_archive": (232, 10)}
        for name, (start, length) in expected.items():
            if parts[name]["start_lba"] * SECTOR != start * MIB or parts[name]["sectors"] * SECTOR != length * MIB:
                raise ValueError(f"Wrong compact range: {name}")
    elif parts["ota_stage"]["start_lba"] != baseline["ota_stage"]["start_lba"]:
        raise ValueError("Bench staging must retain GPT index and start LBA")
    return parts, ids


def partition(parts, name):
    part = parts[name]
    return {"number": list(parts).index(name) + 1, "start_sector": part["start_lba"], "sectors": part["sectors"]}


def boot_policy(parts):
    return {"backend": "horus-emmc-misc-v1", "misc": partition(parts, "misc"), "slots": [
        {"id": "slot-a", "fit": partition(parts, "boot"), "rootfs": partition(parts, "rootfs")},
        {"id": "slot-b", "fit": partition(parts, "boot_b"), "rootfs": partition(parts, "rootfs_b")},
    ]}


def run(command):
    return subprocess.run(list(map(str, command)), check=True, capture_output=True, text=True,
                          timeout=120, env={**os.environ, "LC_ALL": "C"}).stdout


def fields(output):
    return dict(line.split(":", 1) for line in output.splitlines() if ":" in line)


def seed_root_owners(image, roots):
    with tempfile.TemporaryDirectory(prefix="horus-owners-") as tmp:
        scratch = Path(tmp)
        source = scratch / "empty"
        source.touch(mode=0o600)
        commands = []
        for leaf in roots:
            node = '/' + leaf
            lock = node + '/owner.lock'
            commands.extend((f"mkdir {node}", f'write "{source}" {lock}',
                             f"set_inode_field {node} mode 040700", f"set_inode_field {lock} mode 0100600"))
            for path in (node, lock):
                commands.extend((f"set_inode_field {path} uid 0", f"set_inode_field {path} gid 0"))
        batch = scratch / "debugfs.commands"
        batch.write_text("\n".join(commands) + "\n")
        run(["debugfs", "-w", "-f", batch, image])
    for leaf in roots:
        directory = run(["debugfs", "-R", f"stat /{leaf}", image])
        lock = run(["debugfs", "-R", f"stat /{leaf}/owner.lock", image])
        owner = r"User:\s+0\s+Group:\s+0\b"
        if (not re.search(r"Type:\s+directory\s+Mode:\s+0700\b", directory) or not re.search(owner, directory) or
            not re.search(r"Type:\s+regular\s+Mode:\s+0600\b", lock) or not re.search(owner, lock) or
            not re.search(r"\bSize:\s+0\b", lock)):
            raise ValueError(f"Unusable Root storage owner: {leaf}")


def storage_overlay(directory, parts, ids):
    root = directory / "overlay/etc/systemd/system"
    root.mkdir(parents=True)
    for name, mount in {**MOUNTS, **SLOT_MOUNTS}.items():
        unit = mount.removeprefix("/").replace("-", r"\x2d").replace("/", "-") + ".mount"
        (root / unit).write_text(f"[Unit]\nDescription=Horus OTA {name.removeprefix('ota_')} volume\n\n"
                               f"[Mount]\nWhat=/dev/disk/by-partuuid/{ids[name]}\nWhere={mount}\n"
                               f"Type={'ext4' if name in MOUNTS else 'squashfs'}\n"
                               f"Options={'nosuid,nodev,noexec' if name in MOUNTS else 'ro,nosuid,nodev,noexec'}\n"
                               "DirectoryMode=0755\n")
    volumes = {name: {"mount": mount, "partition": partition(parts, name), "root_owners": OWNER_ROOTS[name]}
               for name, mount in MOUNTS.items()}
    volumes["ota_archive"]["partuuid"] = ids["ota_archive"]
    policy = directory / "overlay/etc/sbk-edge/horus-ota/media.json"
    policy.parent.mkdir(parents=True)
    policy.write_text(json.dumps({"boot_policy": boot_policy(parts), "volumes": volumes}, indent=2) + "\n")
    policy.chmod(0o600)
    return volumes


def provision(directory, parts, ids, compact=False):
    """Create the two ext4 payloads in an empty output directory."""
    used = {"ota_stage": 2 * MAX_BUNDLE_BYTES, "ota_archive": 2 * RETAINED_PER_SLOT * MAX_BUNDLE_BYTES}
    minimum = dict.fromkeys(STORAGE, RESERVE_BYTES)
    if compact:
        used = {"ota_stage": COMPACT_BUNDLE_BYTES + MIB,
                "ota_archive": 2 * RETAINED_PER_SLOT * COMPACT_EVIDENCE_BYTES + 2 * MIB}
        minimum["ota_archive"] = COMPACT_ARCHIVE_RESERVE_BYTES
    journal = "size=4" if compact else "size=8"
    result = {}
    for name in STORAGE:
        image = directory / FILES[name]
        size = parts[name]["sectors"] * SECTOR
        with image.open("xb") as stream:
            stream.truncate(size)
        run(["mke2fs", "-q", "-t", "ext4", "-b", "4096", "-m", "0", "-N", "2048", "-J", journal,
             "-O", FS_FEATURES, "-L", name,
             "-U", ids[name], "-E", "root_owner=0:0,lazy_itable_init=0,lazy_journal_init=0", image])
        seed_root_owners(image, OWNER_ROOTS[name])
        run(["e2fsck", "-fn", image])
        info = fields(run(["dumpe2fs", "-h", image]))
        block_size = int(info["Block size"])
        available = (int(info["Free blocks"]) - int(info["Reserved block count"])) * block_size
        if (int(info["Block count"]) * block_size != size or info["Filesystem UUID"].strip() != ids[name] or
                info["Filesystem volume name"].strip() != name or available < used[name] + minimum[name]):
            raise ValueError(f"{name} failed identity or retention budget: free={available}, required={used[name] + minimum[name]}")
        result[name] = {**measure(image), "free_bytes": available, "bundle_bytes_reserved": used[name],
                        "minimum_free_after_bundles": minimum[name]}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new directory for the two storage files and their report")
    parser.add_argument("--compact", action="store_true")
    args = parser.parse_args()
    os.umask(0o022)
    parts, ids = load_layout(args.compact)
    args.output.mkdir(mode=0o700)
    result = {"profile": COMPACT_PROFILE if args.compact else PROFILE,
              "disk_model_bytes": CAPACITY if args.compact else DISK_MODEL_BYTES, "partitions": parts, "partuuids": ids,
              "boot_policy": boot_policy(parts), "maximum_bundle_bytes": COMPACT_BUNDLE_BYTES if args.compact else MAX_BUNDLE_BYTES,
              "minimum_disk_bytes": (max(part["start_lba"] + part["sectors"] for part in parts.values()) +
                                     GPT_TRAILER) * SECTOR,
              "storage": provision(args.output, parts, ids, args.compact), "root_storage_policy": storage_overlay(args.output, parts, ids)}
    (args.output / "storage-manifest.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    main()
