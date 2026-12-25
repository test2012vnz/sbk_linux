#!/usr/bin/env python3
"""Prepare Horus compact r14 FITs with the unused camera and touch nodes disabled."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

from build_bsp import measure
from build_linux61_ab import BOOT_SLOTS, verify_fit_hashes
from build_linux61_compact import SECTOR, extract_fit, unpack_rkfw, write_boot_fit
from horus_dts import (apply_overlay, compile_overlay, patch_resource_dtb, read_string,
                       verify_slot_trees)
from horus_ota_bench_layout import COMPACT_PARAMETER, load_layout


PARENT_SHA256 = "2af62cd31fe12278ed61b1b0ac4bce3dbef4d00d124351d33c6ac9809c3de356"
OVERLAY = COMPACT_PARAMETER.with_name("horus-camera-touch-off.dts")
BASELINE_FILES = ("MiniLoaderAll.bin", "uboot.img", "env.img", "misc.img")


def run(command):
    subprocess.run(list(map(str, command)), check=True, timeout=120)


def overlay_targets(overlay):
    fragments = subprocess.check_output(["fdtget", "-l", overlay, "/"], text=True,
                                        timeout=20).splitlines()
    targets = tuple(read_string(overlay, f"/{fragment}", "target-path") for fragment in fragments)
    if not targets or len(set(targets)) != len(targets):
        raise ValueError("Camera/touch overlay must identify distinct node paths")
    return targets


def prepare_slot(vendor, boot, slot, root_uuid, capacity, overlay, targets, work, output):
    work.mkdir()
    dtb, kernel, resource = (work / name for name in ("parent.dtb", "kernel.lz4", "parent-resource.img"))
    extract_fit(boot, (dtb, kernel, resource), run)
    verify_fit_hashes(boot, (dtb, kernel, resource))
    expected = {f"root=PARTUUID={root_uuid}", f"sbk.slot={slot}", "sbk.trial=0", "console=ttyFIQ0"}
    if expected - set(read_string(dtb, "/chosen", "bootargs").split()):
        raise ValueError(f"Unexpected Horus boot arguments in slot {slot}")

    def disable(original, candidate):
        apply_overlay(vendor, original, overlay, candidate, run, disabled=targets, require_change=False)
        return [path for path in targets if read_string(original, path, "status", "") != "disabled"]

    changed_resource = []

    def disable_resource(original, candidate):
        if any(arg.startswith("root=") for arg in read_string(original, "/chosen", "bootargs").split()):
            raise ValueError("Vendor resource DTB would override the slot PARTUUID")
        changed_resource.extend(disable(original, candidate))

    candidate, new_resource = work / "updated.dtb", work / "updated-resource.img"
    changed_fit = disable(dtb, candidate)
    patch_resource_dtb(resource, new_resource, disable_resource, allow_grow=True)
    work_fit = work / "new-fit.img"
    template = write_boot_fit(vendor, work, candidate, kernel, new_resource, work_fit, run)
    verify_fit_hashes(work_fit, (candidate, kernel, new_resource))
    if work_fit.stat().st_size > capacity:
        raise ValueError(f"Slot {slot} FIT exceeds its partition")
    with work_fit.open("r+b") as stream:
        stream.truncate(capacity)
    shutil.copyfile(work_fit, output)
    return candidate, {"old_fit": measure(boot), "new_fit": measure(output), "zboot_template": template,
                       "kernel": measure(kernel), "dtb": measure(candidate), "resource": measure(new_resource),
                       "changed_fit_nodes": changed_fit, "changed_resource_nodes": changed_resource}


def prepare(vendor, parent, output):
    image = measure(parent)
    if image["sha256"] != PARENT_SHA256:
        raise ValueError("Camera/touch repack requires the released Horus compact r14 image")
    output.mkdir(mode=0o700)
    parts, roots = load_layout(compact=True)
    with tempfile.TemporaryDirectory(prefix="prepare-fits-", dir=output) as temporary:
        work = Path(temporary)
        outer, payload = unpack_rkfw(vendor, parent, work, run)
        if ((payload / "parameter.txt").read_bytes() != COMPACT_PARAMETER.read_bytes()
                or measure(outer / "boot.bin") != measure(payload / "MiniLoaderAll.bin")):
            raise ValueError("Horus compact r14 loader or GPT mismatch")
        dtbo = work / "camera-touch-off.dtbo"
        tools = compile_overlay(vendor, OVERLAY, dtbo, run)
        targets = overlay_targets(dtbo)
        slots, candidates = {}, {}
        for slot, name, root in BOOT_SLOTS:
            boot_part = Path(name).stem
            candidates[slot], slots[slot] = prepare_slot(
                vendor, payload / name, slot, roots[root], parts[boot_part]["sectors"] * SECTOR,
                dtbo, targets, work / slot, output / name)
        verify_slot_trees(vendor, candidates["A"], candidates["B"], work)
        for name in (*BASELINE_FILES, "rootfs.img", "userdata.img"):
            shutil.copyfile(payload / name, output / name)
        report = {"parent": image, "overlay": measure(OVERLAY), "tools": tools,
                  "disabled_in_both_dtb_types": targets, "slots": slots}
        (output / "camera-touch-fits.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("vendor", "parent", "output"):
        parser.add_argument("--" + option, type=Path, required=True)
    args = parser.parse_args()
    prepare(args.vendor.resolve(strict=True), args.parent.resolve(strict=True), args.output.resolve())
