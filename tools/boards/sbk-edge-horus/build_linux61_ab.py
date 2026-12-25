#!/usr/bin/env python3
"""Build the Horus R1 eMMC lab image with two bootable slots."""

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

from build_bsp import build_lock, check_runner, measure, staged_file
from build_linux61 import LOCK, package_entries, stage
from build_linux61_compact import (CAPACITY, GPT_TRAILER, SECTOR, boot_fit, checked_copy,
                                   extract_fit, package_map, read_layout, seal_package, unpack_rkfw,
                                   verify_disk, write_boot_fit)
from horus_dts import (DISABLED, apply_overlay, compile_overlay, read_string, strip_resource_root,
                       verify_slot_trees)
from verify_sbk import allow_cleanup


PROFILE = "horus-r1-compact-ab"
RECIPE = Path(__file__).resolve()
BOARD = RECIPE.parents[3] / "packaging/buildroot/board" / PROFILE
ROM_FILES = {name: name + ".img" for name in
             ("uboot", "env", "misc", "boot", "rootfs", "boot_b", "rootfs_b",
              "userdata", "ota_stage")}
RECORD_SPACING = 64 * 1024
ENV_BYTES = 0x8000
ENV_LBA = 0x6000
DEFAULT_ENV_OFFSET = 0xdb54f
FS_FEATURES = "none,has_journal,extent,filetype,dir_index,ext_attr,metadata_csum,sparse_super,large_file"
DTS_OVERLAY = BOARD / "horus-ok3562-c-minimal.dts"
DTS_PARENT_MANIFEST_SHA256 = "5386becb5029d419a648b63bbf4a186e0a80e7c7868f91d02a7d0b285ff768ad"
BOOT_SLOTS = (("A", "boot.img", "rootfs"), ("B", "boot_b.img", "rootfs_b"))


def crc_record(fields, size):
    fields = b"\0".join(f"{name}={value}".encode("ascii") for name, value in fields.items())
    if len(fields) + 2 > size - 4:
        raise ValueError("Environment exceeds its reserved size")
    data = fields.ljust(size - 4, b"\0")
    return struct.pack("<I", zlib.crc32(data)) + data


def board_defaults(binary):
    """Read the default NUL-delimited environment of the pinned vendor payload."""
    raw = binary.read_bytes()
    if (b"ENV_BLK\x00" not in raw or b"boot_fit [addr]\x00" not in raw
            or b"env import [-d]" not in raw or b"mmc write addr blk# cnt" not in raw
            or b"U-Boot 2017.09 (May 14 2026 - 16:36:45 +0800)" not in raw):
        raise ValueError("Expected the identified R1 Rockchip BLK environment ABI")
    end = raw.index(b"\0\0", DEFAULT_ENV_OFFSET)
    entries = dict(line.decode("ascii").split("=", 1)
                   for line in raw[DEFAULT_ENV_OFFSET:end].split(b"\0"))
    if (entries["bootcmd"] != "boot_android ${devtype} ${devnum};boot_fit;bootrkp;run distro_bootcmd;"
            or entries["kernel_addr_r"] != "0x00400000"
            or "Boot from SDcard" not in entries["rkimg_bootdev"]):
        raise ValueError("Vendor default environment does not match the pinned R1 image")
    return entries


def render_env(parts, fits):
    if parts["env"]["start_lba"] != ENV_LBA:
        raise ValueError("U-Boot R1 loads its 32 KiB environment at the 12 MiB disk offset")
    if parts["misc"]["start_lba"] != 32768 or list(parts).index("misc") != 2:
        raise ValueError("The userspace misc guard requires eMMC partition 3 at 16 MiB")
    subst = {"BOOT_A": parts["boot"]["start_lba"], "BOOT_B": parts["boot_b"]["start_lba"],
             "BOOT_SECTORS": parts["boot"]["sectors"]}
    for name, expected, placeholder in (("rootfs", 5, "ROOT_A"), ("rootfs_b", 7, "ROOT_B")):
        if list(parts).index(name) + 1 != expected:
            raise ValueError(f"Userspace guard requires {name} at GPT index {expected}")
        subst[placeholder] = expected
    for index, name in enumerate(("STABLE_0", "STABLE_1", "TRIAL_0", "TRIAL_1"), 1):
        subst[name] = parts["misc"]["start_lba"] + index * RECORD_SPACING // SECTOR
    template = (BOARD / "boot.env").read_text()
    filled = re.sub(r"@([A-Z0-9_]+)@", lambda match: hex(subst[match[1]]), template)
    values = dict(row.split("=", 1) for row in filled.splitlines() if row)
    for slot in ("A", "B"):
        values["sbk_args_" + slot.lower()] = " ".join(arg for arg in fits[slot]["bootargs"]
                                                     if not arg.startswith(("sbk.trial=", "root=")))
    return values


def prepare_overlay(sdk, scratch, run):
    overlay = scratch / "overlay"
    compiler = sdk / "bin/aarch64-buildroot-linux-gnu-gcc"
    compiled = overlay / "usr/libexec/sbk-edge/horus-boot-state"
    compiled.parent.mkdir(parents=True)
    run([compiler, "-std=c11", "-Os", "-Wall", "-Wextra", "-Werror", "-s",
         BOARD / "boot-state.c", "-o", compiled])
    files = {
        "bootctl.sh": "usr/sbin/horus-bootctl",
        "boot-health.sh": "usr/libexec/sbk-edge/horus-boot-health",
        "horus-boot-health.service": "etc/systemd/system/horus-boot-health.service",
        "zz-horus-watchdog.conf": "etc/systemd/system.conf.d/zz-horus-watchdog.conf",
    }
    for source, destination in files.items():
        target = overlay / destination
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text((BOARD / source).read_text())
        if source.endswith(".sh"):
            target.chmod(0o755)
            run(["sh", "-n", target])
    wants = overlay / "etc/systemd/system/multi-user.target.wants"
    wants.mkdir()
    (wants / "horus-boot-health.service").symlink_to("../horus-boot-health.service")
    return overlay


def validate_tools(scratch, run):
    restored = scratch / "restored"
    (restored / "qemu").touch()
    qemu = shutil.which("qemu-aarch64-static")
    if not qemu:
        raise ValueError("ARM64 user-mode emulator unavailable")
    isolate = ["bwrap", "--unshare-all", "--die-with-parent", "--ro-bind", restored, "/",
               "--proc", "/proc", "--dev", "/dev", "--ro-bind", qemu, "/qemu",
               "--chdir", "/", "--setenv", "PATH", "/usr/sbin:/usr/bin:/sbin:/bin"]
    run([*isolate, "/qemu", "/bin/sh", "/usr/libexec/sbk-edge/pre-init.sh", "--check-utilities"])
    run([*isolate, "/qemu", "/usr/sbin/NetworkManager", "--version"])
    result = subprocess.run([*isolate, "/qemu", "/usr/libexec/sbk-edge/horus-boot-state"],
                            capture_output=True, text=True, check=False, timeout=20)
    if result.returncode != 2 or "usage: horus-boot-state" not in result.stderr:
        raise ValueError("ARM64 boot state tool did not execute")


def build(args):
    check_runner()
    output = args.output.resolve()
    if output.exists() or not re.fullmatch(r"[a-z0-9][a-z0-9_.-]{0,63}", output.name):
        raise ValueError("Output must be a new directory named for the build ID")
    if not re.fullmatch(r"[0-9a-f]{40}", args.repo_commit):
        raise ValueError("Expected the full Windows HEAD")
    work = args.prepared_work.resolve(strict=True)
    bsp = json.loads(LOCK.read_bytes())
    source = work / bsp["source_directory"]
    lock_hash = measure(LOCK)["sha256"]
    if (work / ".sbk-linux61-source.sha256").read_text().strip() != lock_hash:
        raise ValueError("Prepared BSP does not match the R1 lock")
    if args.dts_parent:
        build_dts_image(args, work, source, output, lock_hash)
        return
    base_path, head_path = (path / "build-manifest.json" for path in (args.baseline, args.headless))
    base, head = (json.loads(path.read_bytes()) for path in (base_path, head_path))
    if (base["verification"] != "passed" or head["verification"] != "passed"
            or base["bsp"] != bsp or head["base_manifest"] != measure(base_path)
            or head["profile"] != "horus-r1-headless"):
        raise ValueError("Expected a verified R1 baseline and its headless userspace")
    parts, roots = read_layout(BOARD / "parameter.txt", set(ROM_FILES), {"rootfs", "rootfs_b"})
    if parts["ota_stage"]["sectors"] * SECTOR != 56 * 1024 ** 2:
        raise ValueError("OTA staging must be 56 MiB")
    release = {"schema_version": 1, "board": bsp["board"], "hardware_base": bsp["hardware_base"],
               "bsp": bsp["release"], "profile": PROFILE, "build_id": output.name,
               "rootfs_build_id": head["build_id"], "repo_commit": args.repo_commit,
               "base_regular_bytes": head["rootfs_regular_bytes"], "application_integrated": False,
               "production_admission": False, "storage": "emmc"}
    with (build_lock(work) as lock,
          tempfile.TemporaryDirectory(prefix="horus-ab-", dir=work.parent) as work_dir,
          tempfile.TemporaryDirectory(prefix=".publish-horus-ab-", dir=output.parent) as temp):
        scratch = Path(work_dir)
        publish = Path(temp) / output.name
        publish.mkdir()
        inputs = scratch / "inputs"
        inputs.mkdir()
        try:
            with (publish / "build.log").open("wb", buffering=0) as log:
                def run(command, *, cwd=scratch):
                    stage(command, cwd, log, lock, stdin=subprocess.DEVNULL)

                manifest = assemble(args, work, source, scratch, inputs, parts, roots, base, head,
                                    release, publish, run)
        except subprocess.CalledProcessError:
            print("\n".join((publish / "build.log").read_text(errors="replace").splitlines()[-24:]),
                  file=sys.stderr)
            raise
        finally:
            allow_cleanup(scratch)
        manifest.update(finished_utc=datetime.now(timezone.utc).isoformat(), bsp_lock_sha256=lock_hash,
                        input_manifests={"baseline": measure(base_path), "headless": measure(head_path)})
        (publish / "build-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        publish.rename(output)
    print(f"Published {output / 'update.img'} ({manifest['image']['bytes']} bytes)")


def assemble(args, work, source, scratch, inputs, parts, roots, base, head, release, publish, run):
    for name in ("MiniLoaderAll.bin", "uboot.img", "boot.img", "misc.img"):
        target = inputs / name if name in ("MiniLoaderAll.bin", "uboot.img") else scratch / name
        checked_copy(staged_file(work, source / "rockdev" / name), target, base["components"][name])
    checked_copy(args.headless / "rootfs.img", scratch / "headless.ext4", head["files"]["rootfs.img"])
    release_file = scratch / "release.json"
    release_file.write_text(json.dumps(release) + "\n")
    overlay = prepare_overlay(args.toolchain.resolve(strict=True), scratch, run)
    run(["fakeroot", sys.executable, "-B", RECIPE.with_name("build_linux61_compact.py"), "root-tree",
         scratch / "headless.ext4", scratch, release_file, overlay])
    validate_tools(scratch, run)
    shutil.copyfile(inputs / "rootfs.img", inputs / "rootfs_b.img")
    fits = {}
    for slot, boot_name, root_name in BOOT_SLOTS:
        temp = scratch / slot
        temp.mkdir()
        fits[slot] = boot_fit(source, base, scratch / "boot.img", temp, inputs / boot_name,
                              roots[root_name], run, slot)
    uboot_payload = scratch / "uboot.bin"
    run(["dumpimage", "-T", "flat_dt", "-p", "0", "-o", uboot_payload, inputs / "uboot.img"])
    config = render_env(parts, fits)
    defaults = board_defaults(uboot_payload)
    defaults.update(config)
    env = crc_record(defaults, ENV_BYTES)
    (inputs / "env.img").write_bytes(env)
    initial = crc_record({"sbk_kind": "stable", "sbk_slot": "A", "sbk_seq": 1}, SECTOR)
    misc = (scratch / "misc.img").read_bytes()
    if len(misc) > RECORD_SPACING:
        raise ValueError("Vendor misc overlaps the Horus boot journal")
    with (inputs / "misc.img").open("xb") as stream:
        stream.write(misc)
        for index in range(1, 5):
            stream.seek(index * RECORD_SPACING)
            stream.write(initial if index <= 2 else bytes(SECTOR))
    for name in ("userdata", "ota_stage"):
        image = inputs / ROM_FILES[name]
        with image.open("xb") as stream:
            stream.truncate(parts[name]["sectors"] * SECTOR)
        run(["mke2fs", "-q", "-t", "ext4", "-b", "4096", "-m", "0", "-O", FS_FEATURES,
             "-L", name, "-E", "root_owner=0:0,lazy_itable_init=0,lazy_journal_init=0", image])
        run(["e2fsck", "-fn", image])
    shutil.copyfile(BOARD / "parameter.txt", inputs / "parameter.txt")
    firmware, payload, components = seal_package(source, inputs, scratch, run, ROM_FILES)
    verify_disk(parts, roots, payload, scratch / "disk-256MB.img", run, ROM_FILES)
    digest = measure(firmware)
    checked_copy(firmware, publish / "update.img", digest)
    for name in ("package-file", "parameter.txt"):
        shutil.copyfile(inputs / name, publish / name)
    (publish / "SHA256SUMS").write_text(f"{digest['sha256']}  update.img\n")
    snapshot_recipe(publish)
    end = max(part["start_lba"] + part["sectors"] for part in parts.values()) * SECTOR
    return {
        **release, "image": {"name": "update.img", **digest}, "components": components,
        "flash_capacity_bytes": CAPACITY, "partition_end_exclusive_bytes": end,
        "layout_minimum_bytes_including_backup_gpt": end + GPT_TRAILER * SECTOR,
        "partitions": parts, "rootfs_partuuids": roots, "boot_fit": fits,
        "uboot_environment": {"absolute_lba": ENV_LBA, "bytes": ENV_BYTES,
                              "initial_slot": "A", "trial_tickets": 2},
        "verification": {"rkfw_gpt_filesystems": "passed", "arm64_userspace": "passed",
                         "vendor_uboot_on_board": "pending", "rollback_on_board": "pending",
                         "signed_update_installer": "not_integrated"},
    }


def snapshot_recipe(publish):
    snapshot = publish / "recipe-source"
    snapshot.mkdir()
    tools = ("build_linux61_compact.py", "build_linux61.py", "build_bsp.py", "horus_dts.py")
    for path in (*BOARD.iterdir(), RECIPE, *(RECIPE.with_name(name) for name in tools), LOCK):
        shutil.copyfile(path, snapshot / path.name)


def dts_parent(parent_dir, lock_hash):
    manifest = parent_dir / "build-manifest.json"
    digest = measure(manifest)
    if digest["sha256"] != DTS_PARENT_MANIFEST_SHA256:
        raise ValueError("DTS mode requires the pinned compact-ab-02 manifest")
    parent = json.loads(manifest.read_bytes())
    image = parent_dir / "update.img"
    expected = {key: parent["image"][key] for key in ("bytes", "sha256")}
    if parent["bsp_lock_sha256"] != lock_hash or measure(image) != expected:
        raise ValueError("DTS parent firmware or BSP differs from the pinned manifest")
    return parent, digest, image


def prepare_dts_inputs(source, parent, image, scratch, run):
    directory = scratch / "parent"
    directory.mkdir()
    outer, payload = unpack_rkfw(source, image, directory, run)
    components = parent["components"]
    if measure(outer / "boot.bin") != components["MiniLoaderAll.bin"]:
        raise ValueError("DTS parent outer loader differs from the pinned manifest")
    listing = payload / "package-file"
    if ({path.name for path in payload.iterdir()} != set(components)
            or package_entries(listing) != list(package_map(ROM_FILES).items())):
        raise ValueError("DTS parent contains an unexpected partition file list")
    for name, expected in components.items():
        if name != listing.name and measure(payload / name) != expected:
            raise ValueError(f"DTS parent payload differs from the pinned manifest: {name}")
    return payload


def prepare_slot_dts(source, boot, baseline, dtbo, work, run):
    dtb, kernel, resource = (work / name for name in ("parent.dtb", "kernel.lz4", "resource.img"))
    extract_fit(boot, (dtb, kernel, resource), run)
    if measure(dtb) != baseline["dtb"] or measure(kernel) != baseline["lz4_with_trailer"]:
        raise ValueError("DTS slot inputs differ from the pinned FIT")
    candidate = work / "horus.dtb"
    apply_overlay(source, dtb, dtbo, candidate, run)
    if read_string(candidate, "/chosen", "bootargs").split() != baseline["bootargs"]:
        raise ValueError("DTS slot bootargs changed")
    boot_resource = work / "resource-no-root.img"
    strip_resource_root(source, resource, boot_resource, run)
    return candidate, kernel, boot_resource


def verify_fit_hashes(boot, paths):
    for name, path in zip(("fdt", "kernel", "resource"), paths):
        output = subprocess.check_output(["fdtget", "-t", "bx", boot, f"/images/{name}/hash", "value"],
                                         text=True, timeout=20)
        digest = bytes(int(byte, 16) for byte in output.split()).hex()
        if digest != measure(path)["sha256"]:
            raise ValueError(f"Invalid FIT SHA-256 for {name}")


def assemble_dts(source, parent, image, scratch, publish, run):
    payload = prepare_dts_inputs(source, parent, image, scratch, run)
    inputs = scratch / "inputs"
    inputs.mkdir()
    boot_images = {name for _, name, _ in BOOT_SLOTS}
    for name in parent["components"].keys() - boot_images:
        if name != "package-file":
            shutil.copyfile(payload / name, inputs / name)
    dtbo = publish / "horus-ok3562-c-minimal.dtbo"
    tools = compile_overlay(source, DTS_OVERLAY, dtbo, run)
    parts, roots = read_layout(inputs / "parameter.txt", set(ROM_FILES), {"rootfs", "rootfs_b"})
    fits, candidates = {}, {}
    for slot, name, root in BOOT_SLOTS:
        work = scratch / slot
        work.mkdir()
        original = parent["boot_fit"][slot]
        if {f"sbk.slot={slot}", f"root=PARTUUID={roots[root]}", "console=ttyFIQ0"} - set(original["bootargs"]):
            raise ValueError(f"DTS parent slot {slot} has unexpected bootargs")
        paths = prepare_slot_dts(source, payload / name, original, dtbo, work, run)
        candidate, _, resource = paths
        template = write_boot_fit(source, work, *paths, inputs / name, run)
        if template != original["vendor_zboot_template"]:
            raise ValueError("DTS mode requires the pinned R1 zboot template")
        verify_fit_hashes(inputs / name, paths)
        candidates[slot] = candidate
        fits[slot] = {**original, "dtb": measure(candidate), "resource": measure(resource)}
        shutil.copyfile(candidate, publish / f"horus-slot-{slot.lower()}.dtb")
    verify_slot_trees(source, candidates["A"], candidates["B"], scratch)
    firmware, unpacked, components = seal_package(source, inputs, scratch, run, ROM_FILES)
    if {name for name, value in components.items() if value != parent["components"][name]} != boot_images:
        raise ValueError("A DTS repack must change exactly the two boot payloads")
    verify_disk(parts, roots, unpacked, scratch / "disk-256MB.img", run, ROM_FILES)
    bounds = ("start_lba", "sectors")
    if (list(parts) != list(parent["partitions"]) or roots != parent["rootfs_partuuids"]
            or any(tuple(parts[name][key] for key in bounds) !=
                   tuple(parent["partitions"][name][key] for key in bounds) for name in parts)):
        raise ValueError("DTS repack changes the A/B layout")
    run(["unsquashfs", "-s", unpacked / "rootfs.img"])
    run(["unsquashfs", "-s", unpacked / "rootfs_b.img"])
    run(["unsquashfs", "-processors", "2", "-no-progress", "-d", scratch / "restored",
         unpacked / "rootfs.img"])
    validate_tools(scratch, run)
    for name in ("userdata.img", "ota_stage.img"):
        run(["e2fsck", "-fn", unpacked / name])
    digest = measure(firmware)
    checked_copy(firmware, publish / "update.img", digest)
    for name in ("package-file", "parameter.txt"):
        shutil.copyfile(inputs / name, publish / name)
    (publish / "SHA256SUMS").write_text(f"{digest['sha256']}  update.img\n")
    snapshot_recipe(publish)
    return {
        **parent, "image": {"name": "update.img", **digest}, "components": components,
        "partitions": parts, "boot_fit": fits,
        "dts": {"overlay_source": measure(DTS_OVERLAY), "overlay_blob": measure(dtbo),
                "tools": tools, "disabled_nodes": DISABLED,
                "vendor_resource_root_removed": True,
                "slot_comparison": "equal_except_bootargs"},
    }


def build_dts_image(args, work, source, output, lock_hash):
    parent, digest, image = dts_parent(args.dts_parent, lock_hash)
    with (build_lock(work) as lock,
          tempfile.TemporaryDirectory(prefix="horus-dts-", dir=work.parent) as work_dir,
          tempfile.TemporaryDirectory(prefix=".publish-horus-dts-", dir=output.parent) as temp):
        scratch = Path(work_dir)
        publish = Path(temp) / output.name
        publish.mkdir()
        try:
            with (publish / "build.log").open("wb", buffering=0) as log:
                def run(command, *, cwd=scratch):
                    stage(command, cwd, log, lock, stdin=subprocess.DEVNULL)

                manifest = assemble_dts(source, parent, image, scratch, publish, run)
        except subprocess.CalledProcessError:
            print("\n".join((publish / "build.log").read_text(errors="replace").splitlines()[-24:]),
                  file=sys.stderr)
            raise
        manifest.update(build_id=output.name, repo_commit=args.repo_commit,
                        finished_utc=datetime.now(timezone.utc).isoformat())
        manifest["input_manifests"]["dts_parent"] = digest
        manifest["dts"].update(parent_build_id=parent["build_id"], parent_image=parent["image"])
        manifest["verification"]["dts_slot_semantics"] = "passed"
        (publish / "build-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        publish.rename(output)
    print(f"Published {output / 'update.img'} ({manifest['image']['bytes']} bytes)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("prepared-work", "output"):
        parser.add_argument("--" + option, type=Path, required=True)
    for option in ("baseline", "headless", "toolchain", "dts-parent"):
        parser.add_argument("--" + option, type=Path)
    parser.add_argument("--repo-commit", required=True)
    args = parser.parse_args()
    rebuild = (args.baseline, args.headless, args.toolchain)
    if (args.dts_parent and any(rebuild)) or (not args.dts_parent and not all(rebuild)):
        parser.error("choose --dts-parent or all of --baseline, --headless and --toolchain")
    build(args)


if __name__ == "__main__":
    main()
