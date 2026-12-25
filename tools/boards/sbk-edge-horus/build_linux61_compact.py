#!/usr/bin/env python3
"""Pack an eMMC lab image from verified Horus R1 and headless builds."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from uuid import UUID

from build_bsp import build_lock, check_runner, measure, staged_file
from build_linux61 import LOCK, package_entries, stage
from footprint_model import inventory
from verify_sbk import allow_cleanup


PROFILE = "horus-r1-compact"
CAPACITY = 256_000_000
SECTOR = 512
ALIGN = 1024 ** 2 // SECTOR
LOADER_RESERVE = 8 * ALIGN
GPT_TRAILER = 33  # 128 entries of 128 bytes plus the backup header
ROM_FILES = {"uboot": "uboot.img", "env": "env.img", "misc": "misc.img",
             "boot": "boot.img", "recovery": "recovery.img",
             "userdata": "userdata.img", "rootfs": "rootfs.img"}
REUSE = ("MiniLoaderAll.bin", "uboot.img", "env.img", "misc.img", "recovery.img")


def layout(parameter):
    partitions, roots = read_layout(parameter, set(ROM_FILES) | {"boot_b", "rootfs_b", "ota_stage"},
                                    {"rootfs"})
    return partitions, roots["rootfs"]


def read_layout(parameter, names, root_names, *, capacity=CAPACITY):
    text = parameter.read_text(encoding="ascii")
    command = re.findall(r"^CMDLINE: mtdparts=:(.+)$", text, re.MULTILINE)
    root_ids = re.findall(r"^uuid:([a-z_]+)=([0-9a-f-]+)$", text, re.MULTILINE)
    if (len(command) != 1 or len(root_ids) != len(root_names)
            or {name for name, _ in root_ids} != root_names or "TYPE: GPT" not in text.splitlines()):
        raise ValueError("Expected a fixed GPT partition map with a rootfs UUID")
    roots = {name: str(UUID(value)) for name, value in root_ids}
    if len(set(roots.values())) != len(root_names):
        raise ValueError("Root partitions must have distinct UUIDs")
    partitions = {}
    cursor = LOADER_RESERVE
    for entry in command[0].split(","):
        match = re.fullmatch(r"0x([0-9a-f]+)@0x([0-9a-f]+)\(([a-z][a-z_0-9]*)\)", entry)
        if not match:
            raise ValueError(f"Expected a fixed-size partition: {entry}")
        size, start = (int(value, 16) for value in match.groups()[:2])
        name = match[3]
        if not size or size % ALIGN or start % ALIGN or start < cursor or name in partitions:
            raise ValueError(f"Invalid partition size, alignment, order or name: {name}")
        cursor = start + size
        partitions[name] = {"start_lba": start, "sectors": size}
    if cursor + GPT_TRAILER > capacity // SECTOR:
        raise ValueError("Partition end and backup GPT exceed the eMMC capacity")
    if set(partitions) != names:
        raise ValueError("Unexpected lab partition names")
    for name in ("boot", "rootfs"):
        if partitions[name]["sectors"] != partitions[name + "_b"]["sectors"]:
            raise ValueError(f"The two slots must have equal {name} capacity")
    return partitions, roots


def checked_copy(src, dst, expected):
    if measure(src) != expected:
        raise ValueError(f"Input differs from verified manifest: {src.name}")
    shutil.copyfile(src, dst)
    if measure(dst) != expected:
        raise ValueError(f"Copy differs from verified manifest: {dst.name}")


def checked_size(name, path, capacity):
    size = path.stat().st_size
    if not 0 < size <= capacity:
        raise ValueError(f"{name} uses {size} bytes, budget {capacity}")
    return size


def root_tree(image, scratch, release_path, overlay=None):
    """Run under fakeroot so the SquashFS retains the ext4 ownership and modes."""
    root = scratch / "root"
    root.mkdir()
    result = subprocess.run(["debugfs", "-R", f"rdump / {root}", image],
                            check=True, capture_output=True, text=True)
    warnings = [line for line in result.stderr.splitlines() if not line.startswith("debugfs ")]
    if warnings:
        raise ValueError(f"Rootfs extraction had {len(warnings)} warnings: {warnings[:3]}")
    release = json.loads(release_path.read_bytes())
    rows = inventory(root)
    if sum(row["bytes"] for row in rows) != release["base_regular_bytes"]:
        raise ValueError("Extracted rootfs size differs from the verified build")
    if any(row.get("elf") and (row["elf_class"], row["elf_machine"]) != (2, 183) for row in rows):
        raise ValueError("Rootfs contains a non-AArch64 ELF executable")
    fstab = root / "etc/fstab"
    before = fstab.read_text()
    row = "/dev/root / ext4 ro 0 1\n"
    if not before.startswith(row):
        raise ValueError("Unexpected ext4 root entry in fstab")
    fstab.write_text("/dev/root / squashfs ro 0 0\n" + before[len(row):])
    installed = root / "etc/sbk-edge/image-release.json"
    previous = json.loads(installed.read_bytes())
    if previous["board"] != release["board"] or previous["build_id"] != release["rootfs_build_id"]:
        raise ValueError("The rootfs release metadata differs from the verified headless build")
    installed.write_text(json.dumps({**previous, **release}, sort_keys=True) + "\n")
    if overlay is not None:
        shutil.copytree(overlay, root, symlinks=True, dirs_exist_ok=True)
        init = root / "usr/libexec/sbk-edge/pre-init.sh"
        script = init.read_text()
        marker = "    trap - EXIT\n    while"
        if script.count(marker) != 1:
            raise ValueError("Unexpected pre-init failure hook")
        init.write_text(script.replace(marker, "    trap - EXIT\n"
            '    case " $(cat /proc/cmdline 2>/dev/null) " in\n'
            '        *" sbk.trial=1 "*) /bin/busybox reboot -f ;;\n'
            "    esac\n    while", 1))
    squash = scratch / "inputs/rootfs.img"
    subprocess.run(["mksquashfs", root, squash, "-noappend", "-processors", "2",
                    "-comp", "xz", "-no-xattrs", "-no-progress"], check=True)
    restored = scratch / "restored"
    subprocess.run(["unsquashfs", "-no-progress", "-processors", "2", "-d", restored, squash],
                   check=True)
    if inventory(root) != inventory(restored):
        raise ValueError("SquashFS roundtrip changed file contents, modes or symlinks")
    for row in rows:
        name = row["path"]
        first, second = (root / name).lstat(), (restored / name).lstat()
        if (first.st_uid, first.st_gid) != (second.st_uid, second.st_gid):
            raise ValueError(f"SquashFS roundtrip changed ownership: {name}")


def extract_fit(boot, paths, run):
    for index, dest in enumerate(paths):
        run(["dumpimage", "-T", "flat_dt", "-p", str(index), "-o", dest, boot])


def write_boot_fit(source, fit, dtb, compressed, resource, output, run):
    its = source / "device/rockchip/.chips/rk3562/zboot.its"
    template = its.read_text()
    if template.count('compression = "lz4";') != 1:
        raise ValueError("Unexpected vendor zboot format")
    for key, payload in (("KERNEL_DTB", dtb), ("KERNEL_IMG", compressed), ("RESOURCE_IMG", resource)):
        marker = f"@{key}@"
        if template.count(marker) != 1:
            raise ValueError(f"Missing or repeated zboot input: {marker}")
        template = template.replace(marker, str(payload))
    (fit / "zboot.its").write_text(template)
    run([source / "rkbin/tools/mkimage", "-f", fit / "zboot.its", "-E", "-p", "0x800", output])
    run(["dumpimage", "-l", output])
    paths = [fit / f"part-{index}" for index in range(3)]
    extract_fit(output, paths, run)
    for index, (observed, expected) in enumerate(zip(paths, (dtb, compressed, resource))):
        if measure(observed) != measure(expected):
            raise ValueError(f"Compact boot FIT part {index} differs from its source")
    return measure(its)


def boot_fit(source, baseline, boot, scratch, output, root_id, run, slot=None):
    fit = scratch / "fit"
    fit.mkdir()
    dtb, kernel, resource = (fit / name for name in ("board.dtb", "kernel", "resource.img"))
    extract_fit(boot, (dtb, kernel, resource), run)
    if measure(dtb) != baseline["boot_dtb"] or measure(kernel) != baseline["boot_kernel"]:
        raise ValueError("FIT input kernel or DTB differs from verified baseline")
    args = subprocess.check_output(["fdtget", "-t", "s", dtb, "/chosen", "bootargs"],
                                   text=True).split()
    if "root=PARTUUID=614e0000-0000" not in args or "rw" not in args:
        raise ValueError("Unexpected boot arguments in the stock DTB")
    args = [arg for arg in args if arg != "rw" and not arg.startswith(("root=", "rootfstype="))]
    args += [f"root=PARTUUID={root_id}", "rootfstype=squashfs", "ro"]
    if slot is not None:
        args.remove("rootwait")
        args += ["rootdelay=5", "panic=10", f"sbk.slot={slot}", "sbk.trial=0"]
    run(["fdtput", "-t", "s", dtb, "/chosen", "bootargs", " ".join(args)])
    compressed = fit / "kernel.lz4"
    run(["lz4", "-12", "--favor-decSpeed", kernel, compressed])
    # Rockchip zboot uses the kernel's lz4c rule and a little-endian size trailer.
    with compressed.open("ab") as stream:
        stream.write(struct.pack("<I", kernel.stat().st_size))
    template = write_boot_fit(source, fit, dtb, compressed, resource, output, run)
    decoded = fit / "kernel.decoded"
    frame = fit / "kernel.frame"
    payload = compressed.read_bytes()
    frame.write_bytes(payload[:-4])
    if struct.unpack("<I", payload[-4:])[0] != kernel.stat().st_size:
        raise ValueError("Incorrect kernel size trailer")
    run(["lz4", "-d", frame, decoded])
    if measure(decoded) != baseline["boot_kernel"]:
        raise ValueError("Decompressed kernel does not match the R1 release")
    return {"uncompressed": measure(kernel), "lz4_with_trailer": measure(compressed),
            "dtb": measure(dtb), "vendor_zboot_template": template, "bootargs": args}


def digest_range(stream, count):
    result = hashlib.sha256()
    for chunk in iter(lambda: stream.read(min(count, 1024 * 1024)), b""):
        result.update(chunk)
        count -= len(chunk)
    if count:
        raise ValueError("Unexpected end of disk image")
    return result.hexdigest()


def verify_disk(parts, root_id, payload, disk, run, rom_files=ROM_FILES, *, capacity=CAPACITY):
    root_ids = {"rootfs": root_id} if isinstance(root_id, str) else root_id
    with disk.open("xb") as model:
        model.truncate(capacity)
    command = ["sgdisk", "--clear", "--set-alignment=2048"]
    for index, (name, part) in enumerate(parts.items(), 1):
        start, count = part["start_lba"], part["sectors"]
        command += [f"--new={index}:{start}:{start + count - 1}", f"--change-name={index}:{name}"]
        if name in root_ids:
            command += [f"--partition-guid={index}:{root_ids[name]}"]
    run([*command, disk])
    run(["sgdisk", "--verify", disk])
    table = json.loads(subprocess.check_output(["sfdisk", "--json", disk]))["partitiontable"]
    expected = [(name, part["start_lba"], part["sectors"]) for name, part in parts.items()]
    observed = [(part["name"], part["start"], part["size"]) for part in table["partitions"]]
    if table["label"] != "gpt" or table["sectorsize"] != SECTOR or expected != observed:
        raise ValueError("GPT readback differs from the Rockchip parameters")
    if any(part["uuid"].lower() != root_ids[part["name"]] for part in table["partitions"]
           if part["name"] in root_ids):
        raise ValueError("Boot PARTUUID does not match the actual GPT")
    with disk.open("r+b") as model:
        for header in (1, capacity // SECTOR - 1):
            model.seek(header * SECTOR)
            if model.read(8) != b"EFI PART":
                raise ValueError("Missing primary or backup GPT header")
        for name, filename in rom_files.items():
            image = payload / filename
            part = parts[name]
            limit = part["sectors"] * SECTOR
            part["payload_bytes"] = checked_size(name, image, limit)
            start = part["start_lba"] * SECTOR
            model.seek(start)
            with image.open("rb") as stream:
                shutil.copyfileobj(stream, model)
            model.seek(start)
            if digest_range(model, part["payload_bytes"]) != measure(image)["sha256"]:
                raise ValueError(f"Payload readback failed: {name}")
    run(["sgdisk", "--verify", disk])


def unpack_rkfw(source, firmware, scratch, run):
    pack = source / "tools/linux/Linux_Pack_Firmware/rockdev"
    outer, unpacked = scratch / "outer", scratch / "unpacked"
    outer.mkdir()
    unpacked.mkdir()
    run([pack / "rkImageMaker", "-unpack", firmware, outer])
    run([pack / "afptool", "-unpack", outer / "firmware.img", unpacked])
    package, = unpacked.rglob("package-file")
    return outer, package.parent


def package_map(rom_files):
    return {"package-file": "package-file", "parameter": "parameter.txt",
            "bootloader": "MiniLoaderAll.bin", **rom_files}


def seal_package(source, inputs, scratch, run, rom_files=ROM_FILES, *, capacity=CAPACITY):
    pack = source / "tools/linux/Linux_Pack_Firmware/rockdev"
    listing = inputs / "package-file"
    components = package_map(rom_files)
    listing.write_text("".join(f"{key}\t{name}\n" for key, name in components.items()))
    raw = scratch / "payload.afp"
    firmware = scratch / "update.img"
    run([pack / "afptool", "-pack", "./", raw], cwd=inputs)
    run([pack / "rkImageMaker", "-RK3562", inputs / "MiniLoaderAll.bin", raw,
         firmware, "-os_type:androidos"])
    checked_size("update.img", firmware, capacity)
    with firmware.open("rb") as stream:
        if stream.read(4) != b"RKFW":
            raise ValueError("Missing RKFW header")
    outer, payload = unpack_rkfw(source, firmware, scratch, run)
    if measure(outer / "boot.bin") != measure(inputs / "MiniLoaderAll.bin"):
        raise ValueError("Incorrect outer Rockchip loader")
    if measure(outer / "firmware.img") != measure(raw):
        raise ValueError("Incorrect outer Rockchip AFP payload")
    entries = list(components.items())
    if (package_entries(payload / "package-file") != entries
            or {p.name for p in payload.iterdir()} != set(components.values())):
        raise ValueError("Unpacked partition list differs from the input package")
    for name in components.values():
        # AFP regenerates the listing with different whitespace when unpacking.
        if name != "package-file" and measure(inputs / name) != measure(payload / name):
            raise ValueError(f"Firmware payload mismatch: {name}")
    return firmware, payload, {name: measure(inputs / name) for name in components.values()}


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
    base_path = args.baseline / "build-manifest.json"
    head_path = args.headless / "build-manifest.json"
    base, head = (json.loads(path.read_bytes()) for path in (base_path, head_path))
    lock_sha = measure(LOCK)["sha256"]
    if (base["verification"] != "passed" or head["verification"] != "passed"
            or base["bsp"] != bsp or head["base_manifest"] != measure(base_path)
            or head["bsp_lock_sha256"] != lock_sha or head["profile"] != "horus-r1-headless"
            or (work / ".sbk-linux61-source.sha256").read_text().strip() != lock_sha):
        raise ValueError("Compact build requires a verified R1 baseline and its headless build")
    recipe = Path(__file__).resolve()
    parameter = recipe.parents[3] / "packaging/buildroot/board" / PROFILE / "parameter.txt"
    parts, root_id = layout(parameter)
    with (build_lock(work) as fd,
          tempfile.TemporaryDirectory(prefix="horus-compact-", dir=work.parent) as scratch_dir,
          tempfile.TemporaryDirectory(prefix=".publish-horus-compact-", dir=output.parent) as temp):
        scratch = Path(scratch_dir)
        publish = Path(temp) / output.name
        publish.mkdir()
        inputs = scratch / "inputs"
        inputs.mkdir()
        shutil.copyfile(parameter, inputs / "parameter.txt")
        for name in REUSE:
            checked_copy(staged_file(work, source / "rockdev" / name), inputs / name,
                         base["components"][name])
        boot, ext4 = scratch / "boot-stock.img", scratch / "headless.ext4"
        checked_copy(staged_file(work, source / "rockdev/boot.img"), boot,
                     base["components"]["boot.img"])
        checked_copy(args.headless / "rootfs.img", ext4, head["files"]["rootfs.img"])
        release = {"schema_version": 1, "board": bsp["board"], "hardware_base": bsp["hardware_base"],
                   "bsp": bsp["release"], "profile": PROFILE, "build_id": output.name,
                   "rootfs_build_id": head["build_id"], "repo_commit": args.repo_commit,
                   "base_regular_bytes": head["rootfs_regular_bytes"], "application_integrated": False,
                   "production_admission": False, "storage": "emmc"}
        release_path = scratch / "image-release.json"
        release_path.write_text(json.dumps(release, sort_keys=True) + "\n")
        with (publish / "build.log").open("wb", buffering=0) as log:
            def run(command, *, cwd=scratch):
                stage(command, cwd, log, fd, stdin=subprocess.DEVNULL)

            try:
                run(["fakeroot", sys.executable, "-B", recipe, "root-tree",
                     ext4, scratch, release_path])
                run(["unsquashfs", "-s", inputs / "rootfs.img"])
                restored = scratch / "restored"
                (restored / "qemu").touch()
                emulator = shutil.which("qemu-aarch64-static")
                if emulator is None:
                    raise ValueError("The userspace smoke check needs qemu-aarch64-static")
                isolate = ["bwrap", "--unshare-all", "--die-with-parent", "--ro-bind", restored, "/",
                           "--proc", "/proc", "--dev", "/dev", "--ro-bind", emulator, "/qemu",
                           "--chdir", "/", "--setenv", "PATH", "/usr/sbin:/usr/bin:/sbin:/bin"]
                run([*isolate, "/qemu", "/bin/sh", "/usr/libexec/sbk-edge/pre-init.sh", "--check-utilities"])
                run([*isolate, "/qemu", "/usr/sbin/NetworkManager", "--version"])
                fit = boot_fit(source, base, boot, scratch, inputs / "boot.img", root_id, run)
                userdata = inputs / "userdata.img"
                with userdata.open("xb") as stream:
                    stream.truncate(parts["userdata"]["sectors"] * SECTOR)
                run(["mke2fs", "-q", "-t", "ext4", "-b", "4096", "-m", "0", "-O",
                     "none,has_journal,extent,filetype,dir_index,ext_attr,metadata_csum,sparse_super,large_file",
                     "-L", "userdata", "-E", "root_owner=0:0,lazy_itable_init=0,lazy_journal_init=0", userdata])
                run(["e2fsck", "-fn", userdata])
                firmware, payload, components = seal_package(source, inputs, scratch, run)
                verify_disk(parts, root_id, payload, scratch / "disk-256MB.img", run)
                image = measure(firmware)
                checked_copy(firmware, publish / "update.img", image)
                for name in ("package-file", "parameter.txt"):
                    shutil.copyfile(inputs / name, publish / name)
                snapshot = publish / "recipe-source"
                snapshot.mkdir()
                for name in (recipe.name, "build_linux61.py", "build_bsp.py", "footprint_model.py",
                             "verify_sbk.py", LOCK.name):
                    shutil.copyfile(recipe.with_name(name), snapshot / name)
                shutil.copyfile(parameter, snapshot / parameter.name)
                shutil.copyfile(args.headless / "buildroot.config", snapshot / "headless-buildroot.config")
                shutil.copyfile(args.baseline / "kernel.config", snapshot / "r1-kernel.config")
                (publish / "SHA256SUMS").write_text(f"{image['sha256']}  update.img\n")
                layout_end = max(p["start_lba"] + p["sectors"] for p in parts.values()) * SECTOR
                report = {
                    **release, "finished_utc": datetime.now(timezone.utc).isoformat(),
                    "bsp_lock_sha256": lock_sha, "inputs": {"baseline": measure(base_path),
                    "headless": measure(head_path)}, "image": {"name": "update.img", **image},
                    "components": components, "boot_fit": fit, "emmc_capacity_bytes": CAPACITY,
                    "partition_end_exclusive_bytes": layout_end,
                    "layout_minimum_bytes_including_backup_gpt": layout_end + GPT_TRAILER * SECTOR,
                    "partition_table": parts, "rootfs_partuuid": root_id,
                    "status": {"rkfw_readback": "passed", "gpt_and_disk_readback": "passed",
                               "filesystem_roundtrip": "passed", "qemu_arm64_userspace": "passed",
                               "board_boot": "pending",
                               "ota_activation": "out-of-scope"},
                }
                (publish / "build-manifest.json").write_text(json.dumps(report, indent=2) + "\n")
            except subprocess.CalledProcessError:
                lines = Path(log.name).read_text(errors="replace").splitlines()
                print("\n".join(lines[-24:]), file=sys.stderr)
                raise
            finally:
                allow_cleanup(scratch)
        publish.rename(output)
    print(f"Published {output / 'update.img'} ({image['bytes']} bytes, {image['sha256']})")


def main():
    if len(sys.argv) in (5, 6) and sys.argv[1] == "root-tree":
        root_tree(*(Path(arg) for arg in sys.argv[2:]))
        return
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("prepared-work", "baseline", "headless", "output"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--repo-commit", required=True)
    build(parser.parse_args())


if __name__ == "__main__":
    main()
