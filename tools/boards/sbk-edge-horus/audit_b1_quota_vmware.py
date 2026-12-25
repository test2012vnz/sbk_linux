#!/usr/bin/env python3
"""Read back the signed B1 LAB source and both forks of an A2 r28 Web job."""

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

import diagnose_a2_archive_quota as archive
from check_maintenance_ota_vmware import clone, ranges


def file_in(volume, path):
    result = subprocess.run(["debugfs", "-R", f"cat {path}", volume], check=True, capture_output=True, timeout=15)
    if not result.stdout or b"File not found" in result.stderr:
        raise ValueError(f"Missing expected evidence {path}")
    return result.stdout


def inventory(disk, dirs, b1, a2):
    p8, p10 = dirs / "p8.img", dirs / "p10.img"
    archive.extract(disk, archive.USERDATA, p8)
    archive.extract(disk, archive.ARCHIVE, p10)
    for volume in (p8, p10):
        replay = subprocess.run(["e2fsck", "-p", "-E", "journal_only", volume], capture_output=True, timeout=30)
        if replay.returncode not in (0, 1):
            raise ValueError(f"Could not replay the private ext4 copy {volume.name}")
    snapshot = file_in(p8, "/horus-vmware-b8.snapshot")
    registry = json.loads(file_in(p8, "/horus-ota/manager/registry/registry.json"))
    selection = json.loads(file_in(p10, "/selection/selection.json"))
    b8 = json.loads(file_in(p10, "/abandonment/index.json"))
    result = {"sample_sha256": hashlib.sha256(snapshot).hexdigest(), "maintenance": registry.get("maintenance"),
              "selection": {row["slot"]: row for row in selection["slots"]},
              "b8": [row for row in b8["rows"] if row["completed"]], "refs": {}, "archive_counts": {}}
    for part in ("slot-a", "slot-b"):
        names = file_in_list(p10, part)
        result["archive_counts"][part] = len(names)
    if result["archive_counts"] != {"slot-a": 2 if a2 is not None else 1, "slot-b": 2}:
        raise ValueError("Unexpected number of compact live archives")
    for part, generation, report in (("slot-b", 1, b1), ("slot-a", 2, a2)):
        if report is None:
            continue
        leaf = f"{part}-g{generation}-{report['manifest']['sha256']}"
        reference = file_in(p10, f"/references/{leaf}.json")
        ref = json.loads(reference)
        payload = file_in(p10, f"/{part}/{leaf}/ready/artifact.raucb")
        digest = hashlib.sha256(payload).hexdigest()
        if ref["bundle_sha256"] != report["bundle"]["sha256"] or ref["slot"] != part:
            raise ValueError(f"Bundle/reference mismatch for {leaf}")
        result["refs"][part] = {"leaf": leaf, "artifact_sha256": digest,
                                 "reference_sha256": hashlib.sha256(reference).hexdigest()}
    return result


def file_in_list(volume, part):
    result = subprocess.run(["debugfs", "-R", f"ls -p /{part}", volume], check=True, capture_output=True, timeout=15)
    return {line.split('/')[5] for line in result.stdout.decode().splitlines() if line.startswith('/')} - {
        ".", "..", "owner.lock"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for field in ("source", "confirmed", "rolled-back", "selector", "b1-report", "a2-manifest", "a2-bundle"):
        parser.add_argument("--" + field, type=Path, required=True)
    parser.add_argument("--job", required=True)
    args = parser.parse_args()
    b1 = json.loads(args.b1_report.read_bytes())
    a2 = {"manifest": {"sha256": hashlib.sha256(args.a2_manifest.read_bytes()).hexdigest()},
          "bundle": {"sha256": hashlib.sha256(args.a2_bundle.read_bytes()).hexdigest()}}
    expected = {"source": "B 0 2 0", "confirmed": "A 0 3 0", "rolled_back": "B 0 2 0"}
    disks = {state: getattr(args, state) for state in expected}
    contents = {state: ranges(disk, "AB") for state, disk in disks.items()}
    source_slot = {key: value for key, value in contents["source"].items() if key.startswith("B.")}
    if source_slot != {"B.fit": b1["boot"]["sha256"], "B.rootfs": b1["rootfs"]["sha256"]}:
        raise ValueError("Source slot differs from the signed B1 LAB build")
    for state in ("confirmed", "rolled_back"):
        if any(contents[state][key] != value for key, value in source_slot.items()):
            raise ValueError("OTA changed the B1 fallback partitions")
    if contents["confirmed"] != contents["rolled_back"]:
        raise ValueError("The two OTA forks installed different payloads")

    output = {}
    with tempfile.TemporaryDirectory(dir=args.source.parent, prefix="source-quota-audit-") as directory:
        scratch = Path(directory)
        for state, disk in disks.items():
            selection_copy = scratch / "selection.img"
            clone(disk, selection_copy)
            selected = subprocess.check_output([args.selector, selection_copy], text=True, timeout=15).strip()
            selection_copy.unlink()
            if selected != expected[state]:
                raise ValueError(f"Unexpected selector for {state}")
            path = scratch / state
            path.mkdir()
            output[state] = inventory(disk, path, b1, a2 if state != "source" else None)
            output[state]["selector"] = selected
    base = output["source"]
    if len(base["b8"]) == 0 or base["maintenance"] is not None:
        raise ValueError("Source is not the released post-B8 model")
    for state in ("confirmed", "rolled_back"):
        data = output[state]
        hold = data.pop("maintenance")
        if (data["sample_sha256"] != base["sample_sha256"] or not all(row in data["b8"] for row in base["b8"]) or
                data["refs"]["slot-b"] != base["refs"]["slot-b"] or
                data["selection"]["slot-b"] != base["selection"]["slot-b"] or
                hold["job_id"] != args.job or not hold.get("release")):
            raise ValueError(f"Source data, signed fallback or COW release mismatch for {state}")
        data["released_job"] = hold["job_id"]
    if output["confirmed"]["refs"]["slot-a"] != output["rolled_back"]["refs"]["slot-a"]:
        raise ValueError("A2 retained evidence differs across the two forks")
    print(json.dumps(output, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
