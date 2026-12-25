#!/usr/bin/env python3
"""Install the signed r28 A2 bundle over Web from a closed B1 r27 model."""

import argparse
import hashlib
import json
from pathlib import Path
import uuid

import check_compact_vmware as compact
from check_maintenance_ota_vmware import clone, ranges
import check_web_ota_vmware as web


def run(args):
    bundle_digest = hashlib.sha256(args.bundle.read_bytes()).hexdigest()
    if bundle_digest != args.bundle_sha256:
        raise ValueError("A2 bundle does not match the approved SHA-256")

    # The Web fixture names the input after its original B1 scenario.
    args.b1 = args.bundle
    args.probe_order = True
    args.output.mkdir(mode=0o700)
    working = args.output / "confirmed-a.img"
    clone(args.disk, working)
    original = ranges(working, "AB")
    job = uuid.uuid4().hex
    print("R28_A2_WEB_JOB", job, flush=True)

    with compact.ntp_fixture() as port:
        if args.clear_cancelled:
            compact.boot(args, port, working, "staging-clean", "B 0 2 0")
            if ranges(working, "AB") != original:
                raise RuntimeError("Staging cleanup changed a slot partition")

        if args.expect_archive_quota_refusal:
            web.run_phase(args, port, working, "web-archive-quota-install", "B 0 2 0", job, False)
            if web.select(args, working) != "B 0 2 0" or ranges(working, "AB") != original:
                raise RuntimeError("Archive health refusal changed selection or slot partitions")
            print("R28_A2_ARCHIVE_QUOTA_BEFORE_SLOT_WRITE", job, flush=True)
            return

        web.run_phase(args, port, working, "web-install", "B 0 2 0", job, False)
        expected = {**original, "A.fit": args.fit_sha256, "A.rootfs": args.rootfs_sha256}
        if ranges(working, "AB") != expected:
            raise RuntimeError("Slot readback differs from r28 A2 and retained B1 r27")
        rollback = args.output / "rolled-back-b.img"
        if not args.confirm_only:
            clone(working, rollback)

        web.run_phase(args, port, working, "web-trial", "A 1 2 1", job, False)
        selection = web.select(args, working)
        if selection == "A 1 2 0":
            web.run_phase(args, port, working, "web-trial-2", selection, job, False, selection=selection)
            selection = web.select(args, working)
        require_quota_health = getattr(args, "require_archive_quota_health", False)
        watch_flush = getattr(args, "observe_archive_flush", False) or require_quota_health
        confirmed_phase = "web-confirmed-quota-watch" if watch_flush else "web-confirmed"
        web.run_phase(args, port, working, confirmed_phase, "A 0 3 0", job, False, selection=selection)
        working.chmod(0o400)
        if args.confirm_only:
            if ranges(working, "AB") != expected:
                raise RuntimeError("Slot readback changed during confirmation")
            print("R28_A2_CONFIRMED", job, flush=True)
            return
        print("R28_A2_WAN_HANDOFF", working, flush=True)

        web.run_phase(args, port, rollback, "web-rollback-trial-1", "A 1 2 1", job, False)
        web.run_phase(args, port, rollback, "web-rollback-trial-2", "A 1 2 0", job, False)
        rollback_phase = "web-rolled-back-quota-watch" if require_quota_health else "web-rolled-back"
        web.run_phase(args, port, rollback, rollback_phase, "B 0 2 0", job, False)

    for disk in (working, rollback):
        if ranges(disk, "AB") != expected:
            raise RuntimeError(f"Slot readback changed during {disk.stem}")
    print(json.dumps({"event": "r28_a2_confirm_and_rollback", "job": job, "slots": expected}, sort_keys=True), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("qemu", "kernel", "selector", "busybox", "disk", "bundles", "bundle",
                 "certificate", "accounts", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("bundle-sha256", "fit-sha256", "rootfs-sha256"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--clear-cancelled", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--expect-archive-quota-refusal", action="store_true")
    mode.add_argument("--confirm-only", action="store_true")
    parser.add_argument("--observe-archive-flush", action="store_true",
                        help="Observe Connector health past a full archive flush before install and after confirm")
    parser.add_argument("--require-archive-quota-health", action="store_true",
                        help="Require archive health through a full flush on the source and both stable Web outcomes")
    run(parser.parse_args())


if __name__ == "__main__":
    main()
