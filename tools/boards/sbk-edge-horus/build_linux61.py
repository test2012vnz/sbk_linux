#!/usr/bin/env python3
"""Prepare and build the vendor Linux 6.1.118 R1 baseline for SBK Edge Horus."""

import argparse
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile

from build_bsp import (
    BuildCancelled, build_lock, cancel_build, check_runner, measure, staged_file,
    stop_group, verify_inputs,
)


LOCK = Path(__file__).with_name("bsp-linux61-r1.json")
WORK_PREFIX = "h61-"
STAMP = ".sbk-linux61-source.sha256"
GIB = 1024 ** 3
FREE_RESERVE = 8 * GIB
VENDOR_PREBUILD_SHA256 = "5096a82ef536de1a2dfcdf64ed1f41cd5dfd003da09e0e54a009f4f1c89e1151"
PREBUILD_HOOK = Path(__file__).with_name("linux61-prebuilt-rootfs.sh")


def stage(command, work, log, lock_fd, *, stdin=None, environment=None):
    print("Running:", *command, flush=True)
    log.write(("\n$ " + " ".join(map(str, command)) + "\n").encode())
    with subprocess.Popen(command, cwd=work, env=environment, stdin=stdin,
                          stdout=log, stderr=log, start_new_session=True,
                          pass_fds=(lock_fd,)) as process:
        try:
            while True:
                if shutil.disk_usage(work).free < FREE_RESERVE:
                    raise ValueError(f"Build disk has less than {FREE_RESERVE // GIB} GiB free: {work}")
                try:
                    status = process.wait(timeout=5)
                    break
                except subprocess.TimeoutExpired:
                    continue
            if status:
                raise subprocess.CalledProcessError(status, command)
        finally:
            stop_group(process)


def prepare(bsp, manifest, scratch, lock_sha256):
    check_runner()
    for tool in ("tar", "cat", "bzip2"):
        if not shutil.which(tool):
            raise ValueError(f"Missing tool: {tool}")
    verify_inputs(bsp, manifest)
    scratch.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=WORK_PREFIX, dir=scratch))
    print(f"Work: {work}", flush=True)
    with build_lock(work) as lock_fd, (work / "extract.log").open("wb", buffering=0) as log:
        paths = [bsp / item["path"] for item in manifest["source_parts"]]
        with subprocess.Popen(["cat", "--", *paths], stdout=subprocess.PIPE,
                              stderr=log, start_new_session=True) as joined:
            try:
                with joined.stdout:
                    stage(["tar", "-xjf", "-", "--no-same-owner"], work, log, lock_fd,
                          stdin=joined.stdout)
                if joined.wait():
                    raise subprocess.CalledProcessError(joined.returncode, joined.args)
            finally:
                stop_group(joined)
        source = work / manifest["source_directory"]
        staged_file(work, source / "build.sh")
        (work / STAMP).write_text(lock_sha256 + "\n", encoding="utf-8")
    print(f"Prepared: {work}", flush=True)
    return work


def check_pin(work, path, sha256):
    pinned = staged_file(work, path)
    if measure(pinned)["sha256"] != sha256:
        raise ValueError(f"Unexpected vendor configuration: {path}")
    return pinned


def verify_fit(work, image, expected_parts, scratch, log, lock_fd):
    stage(["dumpimage", "-l", str(image)], scratch, log, lock_fd)
    for index, expected in enumerate(expected_parts):
        extracted = scratch / f"{image.name}.part-{index}"
        stage(["dumpimage", "-T", "flat_dt", "-p", str(index), "-o", str(extracted), str(image)],
              scratch, log, lock_fd)
        if measure(extracted) != measure(staged_file(work, expected)):
            raise ValueError(f"{image.name} FIT part {index} differs from {expected}")
    stage(["fdtget", "-t", "s", str(scratch / f"{image.name}.part-0"), "/", "compatible"],
          scratch, log, lock_fd)


def package_entries(package):
    entries = []
    for line in package.read_text(encoding="utf-8").splitlines():
        if line.strip() and not line.lstrip().startswith("#"):
            label, name = line.split()
            entries.append((label, name))
    return entries


def verify_firmware(work, source, output, parameter, boot_parts, log, lock_fd, fsck):
    firmware = source / "rockdev"
    image = staged_file(work, firmware / "update.img")
    with image.open("rb") as stream:
        if stream.read(4) != b"RKFW":
            raise ValueError("Expected Rockchip RKFW header")
    pack = source / "tools/linux/Linux_Pack_Firmware/rockdev"
    package = staged_file(work, image.with_name("package-file"))
    entries = package_entries(package)
    files = {}
    for _, name in entries:
        if name == "RESERVED":
            continue
        if not re.fullmatch(r"[A-Za-z0-9_.-]+", name) or name in {".", ".."}:
            raise ValueError(f"Invalid package path: {name}")
        if name in files:
            raise ValueError(f"Duplicate package member: {name}")
        files[name] = package if name == "package-file" else staged_file(work, firmware / name)
    required = {"package-file", "MiniLoaderAll.bin", "parameter.txt", "uboot.img",
                "boot.img", "recovery.img", "rootfs.img"}
    if not required <= files.keys():
        raise ValueError(f"Missing firmware components: {sorted(required - files.keys())}")
    if measure(files["parameter.txt"]) != measure(parameter):
        raise ValueError("Packaged partition map differs from the pinned R1 layout")
    components = {name: measure(path) for name, path in files.items()}
    with tempfile.TemporaryDirectory(prefix="verify-", dir=work) as tmp:
        scratch = Path(tmp)
        outer, payload = scratch / "outer", scratch / "payload"
        outer.mkdir()
        payload.mkdir()
        stage([str(pack / "rkImageMaker"), "-unpack", str(image), str(outer)], scratch, log, lock_fd)
        raw = staged_file(scratch, outer / "firmware.img")
        stage([str(pack / "afptool"), "-unpack", str(raw), str(payload)], scratch, log, lock_fd)
        for name, expected in components.items():
            matches = list(payload.rglob(name))
            if len(matches) != 1:
                raise ValueError(f"Missing or ambiguous firmware payload: {name}")
            unpacked = staged_file(scratch, matches[0])
            # afptool recreates package-file with CRLF and different spacing.
            if name == "package-file":
                if package_entries(unpacked) != entries:
                    raise ValueError("Firmware package entries differ from the build")
            elif measure(unpacked) != expected:
                raise ValueError(f"Payload mismatch: {name}")
        verify_fit(work, files["boot.img"], boot_parts, scratch, log, lock_fd)
        recovery = source / "output"
        ramdisk = recovery / "recovery/images/rootfs.cpio.gz"
        verify_fit(work, files["recovery.img"], (recovery / "recovery-kernel.dtb",
                   recovery / "recovery-kernel.img", ramdisk), scratch, log, lock_fd)
        stage(["gzip", "-t", str(ramdisk)], scratch, log, lock_fd)
        stage([fsck, "-fn", str(files["rootfs.img"])], scratch, log, lock_fd)
    shutil.copyfile(package, output / "package-file")
    shutil.copyfile(parameter, output / "parameter.txt")
    return image, components


def build_environment(shims, host_tools):
    environment = dict(os.environ, LC_ALL="C.UTF-8")
    (shims / "python").symlink_to(Path(sys.executable).resolve())
    search = [str(shims)]
    if host_tools:
        usr = host_tools / "root/usr"
        search.append(str(usr / "bin"))
        # Apply these Ubuntu additions to their host tools only. A global
        # include/search path could leak host headers into cross compilation.
        gcc = shutil.which("gcc")
        (shims / "gcc").write_text(f"#!/bin/sh\nexec {shlex.quote(gcc)} -idirafter "
                                  f"{shlex.quote(str(usr / 'include'))} \"$@\"\n")
        for executable in ("msgfmt", "msgmerge", "xgettext"):
            libs = shlex.quote(str(usr / "lib/x86_64-linux-gnu"))
            binary = shlex.quote(str(usr / "bin" / executable))
            (shims / executable).write_text(f"#!/bin/sh\nLD_LIBRARY_PATH={libs} exec {binary} \"$@\"\n")
        bookworm = host_tools / "bookworm"
        fuse_lib = shlex.quote(os.pathsep.join(str(host_tools / name) for name in
                                             ("bookworm/lib/x86_64-linux-gnu", "root/lib/x86_64-linux-gnu")))
        fuse = shlex.quote(str(bookworm / "usr/bin/fuse2fs"))
        (shims / "fuse2fs").write_text(f"#!/bin/sh\nLD_LIBRARY_PATH={fuse_lib} exec {fuse} \"$@\"\n")
        (shims / "e2fsck").symlink_to(bookworm / "sbin/e2fsck.static")
        for path in shims.iterdir():
            if not path.is_symlink():
                path.chmod(0o755)
    environment["PATH"] = os.pathsep.join([*search, environment["PATH"]])
    return environment


def stage_prebuild_hook(work, source, prebuilt):
    vendor_hook = staged_file(work, source / "device/rockchip/common/scripts/mk-prebuild.sh")
    original_hook = work / "mk-prebuild.vendor.sh"
    pristine = work / "rootfs.vendor.ext4"
    if original_hook.exists():
        check_pin(work, original_hook, VENDOR_PREBUILD_SHA256)
        staged_file(work, pristine)
    else:
        check_pin(work, vendor_hook, VENDOR_PREBUILD_SHA256)
        shutil.copyfile(staged_file(work, prebuilt), pristine)
        shutil.copyfile(vendor_hook, original_hook)
    replacement = vendor_hook.with_name(".sbk-prebuild.tmp")
    shutil.copyfile(PREBUILD_HOOK, replacement)
    replacement.chmod(0o755)
    replacement.replace(vendor_hook)
    return pristine


def build(bsp, manifest, work, output, commit, lock_sha256, host_tools=None):
    check_runner()
    for tool in ("gcc", "g++", "make", "bison", "flex", "rsync", "dumpimage", "fdtget", "e2fsck"):
        if not shutil.which(tool):
            raise ValueError(f"Missing host tool: {tool}")
    if not work.name.startswith(WORK_PREFIX) or staged_file(work, work / STAMP).read_text().strip() != lock_sha256:
        raise ValueError("Use work prepared by this SDK lock")
    if not re.fullmatch(r"[a-z0-9][a-z0-9_.-]{0,63}", output.name):
        raise ValueError("Output directory name must be a build ID")
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("Expected full Windows repository HEAD")
    output.mkdir(parents=True, exist_ok=False)
    source = work / manifest["source_directory"]
    chip = source / "device/rockchip/.chips" / manifest["chip"]
    config = check_pin(work, chip / manifest["defconfig"], manifest["defconfig_sha256"])
    parameter = check_pin(work, chip / manifest["parameter"], manifest["parameter_sha256"])
    snapshot = output / "recipe-source"
    snapshot.mkdir()
    for path in (LOCK, Path(__file__), Path(__file__).with_name("build_bsp.py"), PREBUILD_HOOK,
                 Path(__file__).with_name("prepare-linux61-host.sh")):
        shutil.copyfile(path, snapshot / path.name)
    if host_tools:
        shutil.copyfile(host_tools / "host-tools.sha256", output / "host-tools.sha256")
    shutil.copyfile(work / "extract.log", output / "extract.log")
    commands = [
        ["bash", "./build.sh", "chip:" + manifest["chip"] + ":" + manifest["defconfig"]],
        ["bash", "./build.sh", "all"],
    ]
    prebuilts = source / "prebuilts/forlinx" / manifest["chip"]
    with (build_lock(work) as lock_fd, (output / "build.log").open("wb", buffering=0) as log,
          tempfile.TemporaryDirectory(prefix="host-bin-", dir=work) as shims,
          tempfile.TemporaryDirectory(prefix="boot-snapshot-", dir=work) as boot_snapshot):
        environment = build_environment(Path(shims), host_tools)
        rootfs_prebuilt = prebuilts / "buildroot/rootfs.ext4"
        if rootfs_prebuilt.is_file():
            if not shutil.which("fuse2fs", path=environment["PATH"]) or not shutil.which("fusermount"):
                raise ValueError("The R1 prebuilt rootfs requires fuse2fs and fusermount")
            environment["SBK_PRISTINE_ROOTFS"] = str(stage_prebuild_hook(work, source, rootfs_prebuilt))
            environment["SBK_BOARD_ID"] = manifest["board"]
            environment["SBK_BOOT_SNAPSHOT"] = boot_snapshot
        stage(commands[0], source, log, lock_fd, stdin=subprocess.DEVNULL, environment=environment)
        cfg = staged_file(work, source / "output/.config")
        selected = cfg.read_text(encoding="utf-8")
        shutil.copyfile(cfg, output / "sdk.config")
        recovery_type = re.search(r'^RK_RECOVERY_INITRD_TYPE="([a-z0-9.]+)"$', selected, re.MULTILINE)
        need_recovery_cache = bool(recovery_type and not (
            prebuilts / "recovery" / ("rootfs." + recovery_type.group(1))).is_file())
        need_cache = need_recovery_cache or not rootfs_prebuilt.is_file()
        if need_cache and not (work / ".download-cache-ready").exists():
            locked = manifest["download_archive"]
            archive = bsp / locked["path"]
            if measure(archive) != {key: locked[key] for key in ("bytes", "sha256")}:
                raise ValueError("Buildroot download archive failed SHA-256 verification")
            stage(["tar", "-xjf", str(archive), "--no-same-owner"], source / "buildroot", log, lock_fd)
            (work / ".download-cache-ready").touch()
        stage(commands[1], source, log, lock_fd, stdin=subprocess.DEVNULL, environment=environment)
        # `all` includes firmware packing on R1 when RK_UPDATE is selected.
        if not re.search(r'^RK_KERNEL_ARCH="arm64"$', selected, re.MULTILINE):
            raise ValueError("SDK config does not select ARM64")
        expanded = selected.replace("$RK_KERNEL_ARCH", "arm64")
        kernel_path = re.search(r'^RK_KERNEL_IMG="(kernel/arch/arm64/boot/Image(?:\.lz4)?)"$',
                                expanded, re.MULTILINE)
        if not kernel_path:
            raise ValueError("SDK config does not select an ARM64 kernel image")
        selected_dtb = re.search(r'^RK_KERNEL_DTS_NAME="([A-Za-z0-9-]+)"$', selected, re.MULTILINE)
        if not selected_dtb or selected_dtb.group(1) + ".dtb" != manifest["kernel_dtb"]:
            raise ValueError("SDK config does not select the locked OK3562-C device tree")
        kernel_image = source / kernel_path.group(1)
        dtb = source / "kernel/arch/arm64/boot/dts/rockchip" / manifest["kernel_dtb"]
        if rootfs_prebuilt.is_file():
            kernel_image = Path(boot_snapshot) / "kernel.img"
            dtb = Path(boot_snapshot) / "board.dtb"
        boot_parts = (dtb, kernel_image)
        shutil.copyfile(config, output / config.name)
        kernel = staged_file(work, source / "kernel/Makefile")
        version = dict(re.findall(r"^(VERSION|PATCHLEVEL|SUBLEVEL)\s*=\s*(\d+)\s*$",
                                  kernel.read_text(), re.MULTILINE))
        if version != {"VERSION": "6", "PATCHLEVEL": "1", "SUBLEVEL": "118"}:
            raise ValueError(f"Unexpected kernel version: {version}")
        shutil.copyfile(staged_file(work, source / "kernel/.config"), output / "kernel.config")
        image, components = verify_firmware(work, source, output, parameter,
                                            boot_parts, log, lock_fd,
                                            shutil.which("e2fsck", path=environment["PATH"]))
        boot_dtb_digest, boot_kernel_digest = (measure(path) for path in boot_parts)
        name = "sbk-edge-horus-" + output.name + "-update.img"
        digest = measure(image)
        with tempfile.TemporaryDirectory(prefix=".publish-", dir=output) as temporary:
            pending = Path(temporary) / name
            shutil.copyfile(image, pending)
            if measure(pending) != digest:
                raise ValueError("Published firmware does not match the verified source")
            pending.rename(output / name)
        with (output / "build.log").open("rb") as log:
            used_prebuilt = any(b"Use forlinx prebuilts rootfs.ext4" in line for line in log)
        rootfs = "vendor-prebuilt-with-built-modules-and-horus-hostname" if used_prebuilt else "buildroot-source"
    report = {
        "board": manifest["board"], "hardware_base": manifest["hardware_base"],
        "bsp": manifest, "bsp_lock_sha256": lock_sha256, "build_id": output.name,
        "repo_commit": commit, "role": "stock-board-test", "commands": commands,
        "finished_utc": datetime.now(timezone.utc).isoformat(),
        "rootfs_origin": rootfs, "image": {"name": name, **digest},
        "components": components, "verification": "passed",
        "boot_dtb": boot_dtb_digest, "boot_kernel": boot_kernel_digest,
        "recipe": measure(snapshot / Path(__file__).name),
    }
    (output / "SHA256SUMS").write_text(f"{digest['sha256']}  {name}\n", encoding="utf-8")
    (output / "build-manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Published: {output / name}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bsp", type=Path, required=True)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("verify")
    prep = commands.add_parser("prepare")
    prep.add_argument("--scratch-root", type=Path, required=True)
    compile_cmd = commands.add_parser("build")
    compile_cmd.add_argument("--prepared-work", type=Path, required=True)
    compile_cmd.add_argument("--output", type=Path, required=True)
    compile_cmd.add_argument("--repo-commit", required=True)
    compile_cmd.add_argument("--host-tools", type=Path)
    headless = commands.add_parser("headless", help="build R1 userspace with a verified baseline kernel")
    for option in ("prepared-work", "baseline", "repo-root", "output", "build-dir", "download-dir",
                   "lab-config", "lab-public-key"):
        headless.add_argument("--" + option, type=Path, required=True)
    headless.add_argument("--repo-commit", required=True)
    headless.add_argument("--host-tools", type=Path)
    headless.add_argument("--jobs", type=int, default=8)
    args = parser.parse_args()
    bsp = args.bsp.resolve(strict=True)
    manifest = json.loads(LOCK.read_text(encoding="utf-8"))
    if args.action == "verify":
        verify_inputs(bsp, manifest)
    elif args.action == "prepare":
        prepare(bsp, manifest, args.scratch_root.resolve(), measure(LOCK)["sha256"])
    elif args.action == "headless":
        import linux61_headless
        linux61_headless.build(args, bsp, manifest, measure(LOCK)["sha256"], stage, build_environment, LOCK)
    else:
        build(bsp, manifest, args.prepared_work.resolve(strict=True), args.output.resolve(),
              args.repo_commit, measure(LOCK)["sha256"],
              args.host_tools.resolve(strict=True) if args.host_tools else None)


if __name__ == "__main__":
    signal.signal(signal.SIGINT, cancel_build)
    signal.signal(signal.SIGTERM, cancel_build)
    try:
        main()
    except BuildCancelled as error:
        sys.exit(128 + error.args[0])
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
