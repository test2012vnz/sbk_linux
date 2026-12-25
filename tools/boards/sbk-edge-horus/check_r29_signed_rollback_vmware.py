#!/usr/bin/env python3
"""Run a signed Root-owned B trial from an already confirmed A2 r29 VMware copy."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import tempfile
import uuid

from audit_b1_quota_vmware import file_in, file_in_list
import check_compact_vmware as compact
from check_maintenance_ota_vmware import clone, ranges
import check_web_ota_vmware as web
import diagnose_a2_archive_quota as archive


RELEASE = "horus-r1-ota-compact-b1-r29-rollback-lab"
A2_RELEASE = "horus-r1-ota-compact-a2-r29"
A2_REFERENCE = "slot-a-g2-3526d6bb4b87284bab5b2572f13434d0d32c9abba24e4ece1919fb0cd83b8f61"
B1_REFERENCE = "slot-b-g1-7f804e709b7c8cd8b5df8524ad6225af119f696e8e251c2ff362add46cf60132"
B0_MANIFEST = "63d6c952fe7c9083b912ff21cf9f76dd6645a41c16645b08283ffbfaadc25ee0"
A0_REFERENCE = f"slot-a-g0-{B0_MANIFEST}"
B0_REFERENCE = f"slot-b-g0-{B0_MANIFEST}"
B0_RETAINED_SHA = "3d12e4688dbba9695110162c2eab7fda60272fd6bbab70fe808af394aa9a6105"
B0_REFERENCE_SHA = "b2af3a6846a1d7dd471f36e87fee4d7da4cf80929c4753d0fc9af2e21c2d71b3"
B0_ARCHIVE_PARTUUID = "614e0000-0000-4b53-8000-1d28000054ae"


def audit_media(disk, archive_path, scratch):
    scratch.mkdir()
    _, _, _, data = archive.describe(disk, archive_path, scratch, allow_wal=True)
    media = scratch / "p10.img"
    archive.extract(disk, archive.ARCHIVE, media)
    index = json.loads(file_in(media, "/abandonment/index.json"))
    return {
        "iec104": data,
        "web": archive.stage(disk, scratch)["web-state.json"],
        "b8_completed": [row for row in index["rows"] if row["completed"]],
        "archive_counts": {slot: len(file_in_list(media, slot)) for slot in ("slot-a", "slot-b")},
        "retained_references": {
            leaf: hashlib.sha256(file_in(media, f"/references/{leaf}.json")).hexdigest()
            for leaf in (A0_REFERENCE, A2_REFERENCE, B1_REFERENCE)
        },
    }


def audit_outcomes(args, job, confirm, refused):
    with tempfile.TemporaryDirectory(prefix="r29-archive-audit-", dir=args.output) as temporary:
        work = Path(temporary)
        archive_path, _, _ = archive.get_profile(args.disk, work)
        source = audit_media(args.disk, archive_path, work / "source")
        data = source["iec104"]
        if (source["web"]["state"] != "confirmed" or not source["b8_completed"] or
                (data["records"], data["pending"], data["cursor"], data["expired"]) != (256, 256, 0, 0)):
            raise ValueError("Expected a confirmed source with 256 pending IEC104 records")
        for state, image in (("confirmed", confirm), ("rolled_back", refused)):
            actual = audit_media(image, archive_path, work / state)
            if (actual["web"]["job"], actual["web"]["state"]) != (job, state):
                raise ValueError(f"Unexpected Web receipt after {state}")
            for field in ("iec104", "archive_counts", "retained_references"):
                if actual[field] != source[field]:
                    raise ValueError(f"{field} changed after {state}")
            if any(row not in actual["b8_completed"] for row in source["b8_completed"]):
                raise ValueError(f"A completed B8 receipt changed after {state}")
            if args.audit_signed_bootstrap:
                p10 = work / state / "p10.img"
                retired = {
                    "artifact_sha256": hashlib.sha256(file_in(p10, "/maintenance-retired-b0/ready/artifact.raucb")).hexdigest(),
                    "reference_sha256": hashlib.sha256(file_in(p10, "/maintenance-retired-b0.ref.json")).hexdigest(),
                }
                if B0_REFERENCE in file_in_list(p10, "slot-b") or retired != {
                    "artifact_sha256": B0_RETAINED_SHA, "reference_sha256": B0_REFERENCE_SHA,
                }:
                    raise ValueError(f"B0 quarantine or live inventory differs after {state}")
                actual["retired_b0"] = retired
            print("HORUS_R29_SIGNED_ROLLBACK_AUDIT", state, json.dumps(actual, sort_keys=True), flush=True)


def retire_from_signed_fit(args, port, disk):
    request = {
        "format": "sbk.edge.horus.lab-b0-bootstrap.v1",
        "operation": "retire-b0",
        "profile": "sbk.edge.horus-r1.ota-bench",
        "archive_partuuid": B0_ARCHIVE_PARTUUID,
        "retire": B0_REFERENCE,
        "a_manifest": A2_REFERENCE.split("-g2-", 1)[1],
        "b_manifest": B1_REFERENCE.split("-g1-", 1)[1],
        "owner_sha256": hashlib.sha256(args.retirement_owner.read_bytes()).hexdigest(),
    }
    phase = compact.B0_BOOTSTRAP_PHASE
    denied = json.dumps({**request, "profile": "unrelated-board"}, sort_keys=True).encode()
    compact.boot(args, port, disk, phase + "-deny", "A 0 3 0", request=denied)
    accepted = json.dumps(request, sort_keys=True).encode()
    compact.boot(args, port, disk, phase + "-interrupt", "A 0 3 0", request=accepted)
    compact.boot(args, port, disk, phase, "A 0 3 0", request=accepted)
    serial = "\n".join((args.output / f"{step}.serial.log").read_text(errors="replace")
                       for step in (phase + "-interrupt", phase))
    digest = hashlib.sha256(accepted).hexdigest()
    markers = (
        "HORUS_R29_B0_SIGNED_INTERRUPT_OBSERVED",
        "HORUS_R29_B0_RETIRE_REPLAY_PASS",
        f'"bootstrap_sha256":"{digest}"',
    )
    if not all(marker in serial for marker in markers):
        raise RuntimeError("The signed B0 retirement replay or receipt is missing")
    print("HORUS_R29_B0_BOOTSTRAP_PASS", digest, flush=True)


def run(args):
    report = json.loads(args.bundle_report.read_bytes())
    if (report["release_id"], report["allowed_sources"], report["allowed_fallbacks"]) != (
        RELEASE, [A2_RELEASE], [A2_RELEASE]
    ) or hashlib.sha256(args.bundle.read_bytes()).hexdigest() != report["bundle"]["sha256"]:
        raise ValueError("Expected the signed B rollback bundle bound to confirmed A2 r29")
    args.b1 = args.bundle
    args.output.mkdir(mode=0o700)
    armed = args.output / "armed.img"
    clone(args.disk, armed)
    original = ranges(armed, "AB")
    if web.select(args, armed) != "A 0 3 0":
        raise ValueError("The source copy must be stable A generation 3")
    job = uuid.uuid4().hex
    print("HORUS_R29_SIGNED_ROLLBACK_JOB", job, flush=True)

    with compact.ntp_fixture() as port:
        if args.retirement_owner is not None:
            retire_from_signed_fit(args, port, armed)
        else:
            compact.boot(args, port, armed, "retire-b0-after-r29", "A 0 3 0")
        if ranges(armed, "AB") != original:
            raise RuntimeError("The fixture archive retirement touched a slot partition")
        if args.retirement_only:
            return

        # This confirmed A2 input already has a flush-health checkpoint. Its
        # normal Web and Root health gates still run on every new install.
        phase = "web-r29-root-recovery-install" if args.probe_root_arm else "web-install"
        web.run_phase(args, port, armed, phase, "A 0 3 0", job, False)
        installed = {**original, "B.fit": report["boot"]["sha256"], "B.rootfs": report["rootfs"]["sha256"]}
        if ranges(armed, "AB") != installed:
            raise RuntimeError("Root did not leave A intact and install the signed B payload")
        if args.probe_root_arm:
            with tempfile.TemporaryDirectory(prefix="r29-selector-", dir=args.output) as temporary:
                selection_copy = Path(temporary) / "check.img"
                clone(armed, selection_copy)
                selection = web.select(args, selection_copy)
                if selection != "B 1 3 1":
                    raise RuntimeError(f"Root did not arm the signed B trial: {selection}")
            print("HORUS_R29_ROOT_ARM_SNAPSHOT", job, selection, flush=True)
            return

        confirm = args.output / "confirmed-b.img"
        refused = args.output / "returned-a.img"
        clone(armed, confirm)
        clone(armed, refused)
        with armed.open("rb") as stream:
            armed_digest = hashlib.file_digest(stream, "sha256").hexdigest()
        print("HORUS_R29_ARMED_CHECKPOINT", job, port, armed_digest, flush=True)
        args.require_archive_quota_health = True
        web.run_phase(args, port, confirm, "web-trial", "B 1 3 1", job, False)
        selection = web.select(args, confirm)
        if selection == "B 1 3 0":
            web.run_phase(args, port, confirm, "web-trial-2", selection, job, False, selection=selection)
            selection = web.select(args, confirm)
        web.run_phase(args, port, confirm, "web-confirmed-r29-quota-watch", "B 0 4 0", job, False, selection=selection)
        for ticket in (1, 2):
            web.run_phase(args, port, refused, f"web-rollback-trial-{ticket}", f"B 1 3 {2-ticket}", job, False)
        web.run_phase(args, port, refused, "web-rolled-back-r29-quota-watch", "A 0 3 0", job, False)
        if any(ranges(image, "AB") != installed for image in (confirm, refused)):
            raise RuntimeError("Slot readback changed after the signed B trial")
        if args.defer_audit:
            print("HORUS_R29_SIGNED_ROLLBACK_OFFLINE_AUDIT_PENDING", job, flush=True)
        else:
            audit_outcomes(args, job, confirm, refused)
        print("HORUS_R29_SIGNED_ROLLBACK_BOOT_RESULTS", job, "B 0 4 0", "A 0 3 0", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("disk", "output"):
        parser.add_argument("--" + field, required=True, type=Path)
    boot_fields = ("qemu", "kernel", "selector", "busybox", "bundles", "bundle", "bundle-report",
                   "certificate", "accounts")
    for field in boot_fields:
        parser.add_argument("--" + field, type=Path)
    signed_fields = ("retirement-owner", "recovery-uboot", "recovery-mkimage", "recovery-keys",
                     "recovery-untrusted-keys")
    for field in signed_fields:
        parser.add_argument("--" + field, type=Path)
    parser.add_argument("--observe-archive-flush", action="store_true",
                        help="Observe source Connector health through a flush before requesting Web install")
    parser.add_argument("--audit-signed-bootstrap", action="store_true",
                        help="Include the signed B0 retirement quarantine in offline outcome audits")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--retirement-only", action="store_true",
                      help="Stop after the signed B0 owner admission and replay tests")
    mode.add_argument("--probe-root-arm", action="store_true",
                      help="On Web publication failure, test one Root arm before reboot on this private clone")
    mode.add_argument("--defer-audit", action="store_true",
                      help="Leave the media audit for the Ubuntu host after both QEMU guests have stopped")
    mode.add_argument("--audit-existing-job", type=lambda value: uuid.UUID(hex=value).hex,
                      help="Audit both closed fork images from the given job in the existing output directory")
    args = parser.parse_args()
    if not (args.defer_audit or args.probe_root_arm or args.retirement_only):
        missing = [name for name in ("debugfs", "unsquashfs") if shutil.which(name) is None]
        if missing:
            parser.error("offline media audit requires " + ", ".join(missing) +
                         "; use --defer-audit in the QEMU sandbox and --audit-existing-job on the host")
    if args.audit_existing_job:
        audit_outcomes(args, args.audit_existing_job, args.output / "confirmed-b.img", args.output / "returned-a.img")
        return
    supplied = [field for field in signed_fields if getattr(args, field.replace("-", "_")) is not None]
    if len(supplied) not in (0, len(signed_fields)) or (args.retirement_only and not supplied):
        parser.error("signed B0 retirement requires " + ", ".join("--" + field for field in signed_fields))
    args.audit_signed_bootstrap = bool(supplied)
    missing = ["--" + field for field in boot_fields if getattr(args, field.replace("-", "_")) is None]
    if missing:
        parser.error("guest runner requires " + ", ".join(missing))
    run(args)


if __name__ == "__main__":
    main()
