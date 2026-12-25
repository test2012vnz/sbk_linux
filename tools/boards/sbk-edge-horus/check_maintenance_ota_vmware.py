#!/usr/bin/env python3
"""Verify owner cleanup, retained A recovery, and Web OTA on a disposable eMMC model."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid

import check_compact_vmware as compact
import check_web_ota_vmware as web


def prepare_recovery_authority(args, disk):
    build = args.recovery_authority
    build.mkdir(mode=0o700)
    hashes = ranges(disk, "AB")
    # Exact retained r27 release IDs. Root compares them to the independently
    # verified RAUC archives and checks complete partition readback under misc lock.
    releases = {"A": "63d6c952fe7c9083b912ff21cf9f76dd6645a41c16645b08283ffbfaadc25ee0",
                "B": "7f804e709b7c8cd8b5df8524ad6225af119f696e8e251c2ff362add46cf60132"}
    manifest = {"format": "sbk.edge.horus.recovery-authority.v1", "profile": "sbk-edge-horus-r1",
                "purpose": "factory-a-recovery", "cid": "0123456789abcdef0123456789abcdef", "stable_generation": 2,
                "executable_sha256": hashlib.sha256(args.recovery_root.read_bytes()).hexdigest(),
                "slots": [{"slot": f"slot-{slot.lower()}", "release_sha256": release,
                           "fit_sha256": hashes[f"{slot}.fit"], "rootfs_sha256": hashes[f"{slot}.rootfs"]}
                          for slot, release in releases.items()]}
    shutil.copyfile(args.recovery_keys / "public.pem", build / "public.pem")
    shutil.copyfile(args.recovery_root, build / "recovery-root")
    for name, data in (("manifest", manifest), ("wrong-profile", dict(manifest, profile="other-board"))):
        (build / f"{name}.json").write_text(json.dumps(data, sort_keys=True, separators=(",", ":")), encoding="ascii")
        subprocess.run(["openssl", "dgst", "-sha256", "-sign", args.recovery_keys / "recovery.key",
            "-out", build / f"{name}.sig", build / f"{name}.json"], check=True, timeout=20)


def run_recovery(args, port, disk):
    with tempfile.TemporaryDirectory(prefix="recovery-test-assets-", dir=args.output) as temp:
        root = Path(temp)
        args.recovery_authority = root / "authority"
        args.recovery_untrusted_keys = wrong = root / "wrong-key"
        wrong.mkdir(mode=0o700)
        subprocess.run(["openssl", "req", "-batch", "-new", "-x509", "-newkey", "rsa:2048", "-nodes",
            "-subj", "/CN=Untrusted VMware recovery test signer", "-keyout", wrong / "recovery.key", "-out", wrong / "recovery.crt"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20, check=True)
        before = ranges(disk, "AB")
        prepare_recovery_authority(args, disk)
        compact.boot(args, port, disk, "recovery-clean-arm", "B 0 2 0")
        abort = args.output / "abort-to-b.img"
        clone(disk, abort)
        compact.boot(args, port, disk, "recovery-a-trial", "A 1 2 1")
        compact.boot(args, port, disk, "recovery-a-stable", "A 0 3 0")
        assert ranges(disk, "AB") == before
        disk.chmod(0o400)
        print("HORUS_A_READY_FOR_WEB", disk, flush=True)
        compact.boot(args, port, abort, "recovery-a-unconfirmed-1", "A 1 2 1")
        compact.boot(args, port, abort, "recovery-a-unconfirmed-2", "A 1 2 0")
        compact.boot(args, port, abort, "recovery-b-stable", "B 0 2 0")
        assert ranges(abort, "AB") == before
        print("HORUS_A_RECOVERY_ABORT_RETURNED_B", flush=True)


def clone(source, target):
    if not source.is_file() or source.is_symlink() or source.stat().st_size != compact.DISK_BYTES or target.exists():
        raise ValueError("Expected a closed, exact-size eMMC model and a new clone")
    shutil.copyfile(source, target)
    target.chmod(0o600)


def ranges(disk, slots):
    with disk.open("rb") as stream:
        result = {}
        for slot in slots:
            for kind, (start, size) in {
                "A": {"fit": (40960, 49152), "rootfs": (90112, 65536)},
                "B": {"fit": (155648, 49152), "rootfs": (204800, 65536)},
            }[slot].items():
                stream.seek(start * 512)
                value = stream.read(size * 512)
                if len(value) != size * 512:
                    raise ValueError("Short slot partition readback")
                result[f"{slot}.{kind}"] = hashlib.sha256(value).hexdigest()
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("qemu", "kernel", "selector", "busybox", "disk", "bundles", "b1",
                 "certificate", "accounts", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--phase", choices=("recovery", "web"), required=True)
    parser.add_argument("--recovery-root", type=Path, help="ARM64 Root executable included in the signed recovery FIT")
    parser.add_argument("--recovery-uboot", type=Path, help="Pinned U-Boot for QEMU virt with required FIT signature support")
    parser.add_argument("--recovery-mkimage", type=Path, help="U-Boot mkimage with FIT signing support")
    parser.add_argument("--recovery-keys", type=Path, help="Private VMware signing directory, outside the guest")
    parser.add_argument("--confirm-only", action="store_true", help="Skip the separate Web OTA rollback fork")
    args = parser.parse_args()
    if args.phase == "recovery":
        if args.confirm_only or not all(item and item.is_file() for item in
                                       (args.recovery_root, args.recovery_uboot, args.recovery_mkimage)):
            parser.error("--phase recovery requires Root, U-Boot and mkimage artifacts")
        if not args.recovery_keys or not all((args.recovery_keys / name).is_file() for name in
                                             ("recovery.key", "recovery.crt", "public.pem")):
            parser.error("--phase recovery requires the private VMware signing directory")
        root_size = args.recovery_root.stat().st_size
        if args.recovery_root.is_symlink() or not 0 < root_size <= 10 * 1024 * 1024:
            parser.error("--recovery-root exceeds the fixture /run budget or is empty")
    elif any((args.recovery_root, args.recovery_uboot, args.recovery_mkimage, args.recovery_keys)):
        parser.error("signed recovery inputs are reserved for the recovery phase")
    args.output.mkdir(mode=0o700)
    args.probe_order = True

    disk = args.output / "working.img"
    clone(args.disk, disk)
    with compact.ntp_fixture() as port:
        if args.phase == "recovery":
            run_recovery(args, port, disk)
            return

        job = uuid.uuid4().hex
        before = ranges(disk, "AB")
        print("R28_WEB_JOB", job, flush=True)
        web.run_phase(args, port, disk, "web-install", "A 0 3 0", job, False)
        rollback = args.output / "web-rollback.img"
        if not args.confirm_only:
            clone(disk, rollback)
        web.run_phase(args, port, disk, "web-trial", "B 1 3 1", job, False)
        selected = web.select(args, disk)
        if selected == "B 1 3 0":
            web.run_phase(args, port, disk, "web-trial-2", selected, job, False, selection=selected)
            selected = web.select(args, disk)
        web.run_phase(args, port, disk, "web-confirmed", "B 0 4 0", job, False, selection=selected)
        observed = ranges(disk, "AB")
        assert observed["A.fit"] == before["A.fit"] and observed["A.rootfs"] == before["A.rootfs"]
        assert observed["B.rootfs"] != before["B.rootfs"]
        print("R28_CONFIRM_SLOT_SHA256", observed, flush=True)
        if not args.confirm_only:
            web.run_phase(args, port, rollback, "web-rollback-trial-1", "B 1 3 1", job, False)
            web.run_phase(args, port, rollback, "web-rollback-trial-2", "B 1 3 0", job, False)
            web.run_phase(args, port, rollback, "web-rolled-back", "A 0 3 0", job, False)
            assert ranges(rollback, "AB") == observed
            print("R28_CONFIRM_AND_ROLLBACK_SLOT_SHA256", observed, flush=True)


if __name__ == "__main__":
    main()
