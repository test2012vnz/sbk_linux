#!/usr/bin/env python3
"""Build SBK Edge Horus test images from the pinned Forlinx R2 inputs."""

import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time


MANIFEST = Path(__file__).with_name("bsp-r2.json")
IMAGE_COMPONENTS = ("boot.img", "rootfs.img", "parameter.txt")
PRESERVED_COMPONENTS = ("boot.img", "parameter.txt", "uboot.img", "recovery.img",
                        "misc.img", "oem.img", "userdata.img", "MiniLoaderAll.bin")
SOURCE_STAMP = ".sbk-r2-source.sha256"


class BuildCancelled(Exception):
    def __init__(self, number):
        self.number = number


def cancel_build(number, _frame):
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    raise BuildCancelled(number)


@contextmanager
def build_lock(work):
    import fcntl
    with (work / ".sbk-build.lock").open("a+") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise ValueError("Another build still owns this BSP work directory") from error
        # Inherited lock descriptors also protect against an abrupt parent exit.
        inherited = fcntl.fcntl(lock.fileno(), fcntl.F_DUPFD_CLOEXEC, 64)
        try:
            yield inherited
        finally:
            os.close(inherited)


def group_active(group):
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        try:
            if os.getpgid(int(entry.name)) == group:
                if (entry / "stat").read_text().rsplit(")", 1)[1].split()[0] != "Z":
                    return True
        except (OSError, IndexError):
            continue
    return False


def stop_group(process):
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        process.wait()
        return
    deadline = time.monotonic() + 5
    while group_active(process.pid) and time.monotonic() < deadline:
        time.sleep(.02)
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    process.wait()
    deadline = time.monotonic() + 5
    while True:
        if not group_active(process.pid):
            break
        if time.monotonic() >= deadline:
            raise ValueError("Build command process group did not stop")
        time.sleep(.02)


def run_checked(command, check=True, timeout=None, **kwargs):
    with subprocess.Popen(command, start_new_session=True, **kwargs) as process:
        try:
            status = process.wait(timeout=timeout)
            if check and status:
                raise subprocess.CalledProcessError(status, command)
        except BaseException:
            stop_group(process)
            raise
        stop_group(process)
        return subprocess.CompletedProcess(command, status)


def measure(path):
    digest = hashlib.sha256()
    length = 0
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(4 * 1024 * 1024), b""):
            digest.update(block)
            length += len(block)
    return {"bytes": length, "sha256": digest.hexdigest()}


def verify_inputs(bsp, manifest):
    entries = manifest["source_parts"] + [
        manifest["reference_image_archive"], manifest["application_sdk_archive"],
    ]
    if "download_archive" in manifest:
        entries.append(manifest["download_archive"])
    for entry in entries:
        path = bsp / entry["path"]
        if not path.is_file() or path.stat().st_size != entry["bytes"]:
            raise ValueError(f"Missing file or incorrect size: {path}")
        if measure(path)["sha256"] != entry["sha256"]:
            raise ValueError(f"SHA-256 mismatch: {path}")
        print(f'{entry["sha256"]}  {entry["path"]}', flush=True)


def unpack_source(bsp, parts, work, log):
    # One bzip2 stream spans the ordered files. Stream it to tar to save a
    # second archive on the build disk.
    paths = [bsp / entry["path"] for entry in parts]
    with subprocess.Popen(["cat", "--", *paths], stdout=subprocess.PIPE, stderr=log) as joined:
        with joined.stdout:
            extracted = subprocess.run(
                ["tar", "--extract", "--bzip2", "--no-same-owner", "--file=-"],
                cwd=work, stdin=joined.stdout, stdout=log, stderr=log,
            )
        status = joined.wait()
    extracted.check_returncode()
    if status:
        raise subprocess.CalledProcessError(status, joined.args)


def staged_file(work, path):
    resolved = path.resolve(strict=True)
    resolved.relative_to(work)
    if not resolved.is_file() or not resolved.stat().st_size:
        raise ValueError(f"Missing or empty BSP output: {path}")
    return resolved


def prepare_source(bsp, manifest, scratch):
    scratch.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="sbk-edge-horus-r2-", dir=scratch))
    print(f"BSP work directory: {work}", flush=True)
    with (work / "extract.log").open("w", encoding="utf-8", buffering=1) as log:
        log.write(f"{datetime.now(timezone.utc).isoformat()} extract {manifest['release']}\n")
        unpack_source(bsp, manifest["source_parts"], work, log)
    staged_file(work, work / manifest["source_directory"] / "build.sh")
    (work / SOURCE_STAMP).write_text(measure(MANIFEST)["sha256"] + "\n", encoding="utf-8")
    return work


def check_runner():
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        raise ValueError("The vendor build requires a Linux x86_64 runner.")
    if os.geteuid() == 0:
        raise ValueError("Run the BSP build as an unprivileged user.")


def base_payload_components(work, source, artifacts, manifest, execute):
    """Read the verified RKFW payload, including files absent from old manifests."""
    image = artifacts / "update.img"
    if measure(image) != {key: manifest["image"][key] for key in ("bytes", "sha256")}:
        raise ValueError("Base firmware checksum mismatch")
    pack = source / "tools/linux/Linux_Pack_Firmware/rockdev"
    with tempfile.TemporaryDirectory(prefix="base-payload-", dir=work) as temporary:
        temporary = Path(temporary)
        outer, payload = temporary / "outer", temporary / "payload"
        outer.mkdir()
        payload.mkdir()
        execute([str(pack / "rkImageMaker"), "-unpack", str(image), str(outer)],
                stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, timeout=1800)
        execute([str(pack / "afptool"), "-unpack", str(outer / "firmware.img"), str(payload)],
                stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, timeout=1800)
        result = {}
        for name in PRESERVED_COMPONENTS:
            matches = list(payload.rglob(name))
            if len(matches) != 1:
                raise ValueError("Missing or ambiguous base payload: " + name)
            expected = measure(staged_file(temporary, matches[0]))
            if measure(staged_file(work, source / "rockdev" / name)) != expected:
                raise ValueError("Non-rootfs component differs from base payload: " + name)
            result[name] = expected
        return result


def build_image(bsp, manifest, scratch, output, repo_commit, prepared_work,
                profile="stock", repo_root=None, source_cache=None, refresh_profile=False,
                rootfs_only=False, base_artifacts=None, lab_config=None, lab_public_key=None):
    if (lab_config is not None or lab_public_key is not None) and profile != "sbk-dev":
        raise ValueError("Lab provisioning is only supported in sbk-dev")
    if rootfs_only and (profile != "sbk-dev" or prepared_work is None or base_artifacts is None):
        raise ValueError("rootfs-only requires sbk-dev, prepared work and base artifacts")
    for program in ("bash", "bzip2", "cat", "gcc", "g++", "git", "make", "tar"):
        if shutil.which(program) is None:
            raise ValueError(f"Missing host tool: {program}")

    if prepared_work is None:
        work = prepare_source(bsp, manifest, scratch)
    else:
        work = prepared_work.resolve(strict=True)
        if work.parent != scratch or not work.name.startswith("sbk-edge-horus-r2-"):
            raise ValueError("Prepared work must be a runner directory under --scratch-root.")
        stamp = staged_file(work, work / SOURCE_STAMP).read_text(encoding="utf-8").strip()
        if stamp != measure(MANIFEST)["sha256"]:
            raise ValueError("Prepared work does not match the current BSP lock.")

    with build_lock(work) as lock_fd:
        return build_prepared(work, manifest, output, repo_commit, profile,
                              repo_root, source_cache, refresh_profile, lock_fd,
                              rootfs_only, base_artifacts, lab_config, lab_public_key)


def build_prepared(work, manifest, output, repo_commit, profile, repo_root,
                   source_cache, refresh_profile, lock_fd, rootfs_only=False, base_artifacts=None,
                   lab_config=None, lab_public_key=None):
    def execute(command, **kwargs):
        return run_checked(command, pass_fds=(lock_fd,), **kwargs)

    if profile == "stock" and (work / ".sbk-profile.json").exists():
        raise ValueError("SBK work cannot be reused for a stock image.")
    recipe_digest = measure(Path(__file__))
    source = work / manifest["source_directory"]
    base = None
    preserved = {}
    if rootfs_only:
        base_artifacts = base_artifacts.resolve(strict=True)
        base = json.loads((base_artifacts / "build-manifest.json").read_text())
        receipt = json.loads((base_artifacts / "sbk-verification.json").read_text())
        if (base["role"] != "sbk-os-integration" or receipt["result"] != "passed"
                or receipt["image"] != base["image"] or receipt["build_id"] != base_artifacts.name):
            raise ValueError("Use a verified full SBK base image")
        if base["bsp"] != manifest or measure(source / "kernel/.config") != measure(base_artifacts / "kernel.config"):
            raise ValueError("Rootfs-only kernel/BSP differs from base")
        for name, expected in base["rockdev_components"].items():
            if name == "rootfs.img":
                continue
            actual = measure(staged_file(work, source / "rockdev" / name))
            if actual != expected:
                raise ValueError("Non-rootfs component differs from verified base: " + name)
            preserved[name] = actual
        preserved = base_payload_components(work, source, base_artifacts, base, execute)
    output.mkdir(parents=True, exist_ok=False)
    if profile == "sbk-dev":
        snapshot = output / "recipe-source"
        snapshot.mkdir()
        for name in ("build_bsp.py", "build_sbk.py", "sbk-image.json", "run-sbk-build.sh", "sdk-smoke.cpp",
                     "verify_sbk.py", "verify-image.sh", "runtime_checks.py", "test_build_sbk.py", "bsp-r2.json",
                     "lab_network.py", "test_lab_network.py", "lab_network_checks.py", "check_lab_dhcp.py"):
            shutil.copyfile(Path(__file__).with_name(name), snapshot / name)
        shutil.copytree(Path(__file__).with_name("sdk-smoke"), snapshot / "sdk-smoke")
    shutil.copyfile(work / "extract.log", output / "extract.log")
    print(f"BSP work directory: {work}\nBuild log: {output / 'build.log'}", flush=True)
    commands = [
        ["bash", "./build.sh", "defconfig:" + manifest["defconfig"]],
        ["bash", "./build.sh", "all"],
        ["bash", "./build.sh", "updateimg"],
    ]
    sbk_profile = None
    extra_artifacts = {}
    if profile == "sbk-dev":
        import build_sbk
        if repo_root is None or source_cache is None:
            raise ValueError("sbk-dev requires --repo-root and --source-cache")
        sbk_profile = build_sbk.prepare(
            source, work, repo_root.resolve(strict=True),
            source_cache.resolve(strict=True), output, refresh=refresh_profile,
            lab_config=lab_config, lab_public_key=lab_public_key,
        )
        commands[0] = ["bash", "./build.sh", "defconfig:" + sbk_profile["sdk_defconfig"]]
        if rootfs_only:
            commands = [commands[0], ["bash", "./build.sh", "rootfs"],
                        build_sbk.make_command(source, "legal-info")]
        else:
            commands[2:2] = [build_sbk.make_command(source, "sdk"),
                             build_sbk.make_command(source, "legal-info")]
        config_command = build_sbk.make_command(source, "OK3562_Linux_defconfig")
        commands[1:1] = [config_command, build_sbk.make_command(source, "busybox-reconfigure")]

    with (
        (output / "build.log").open("w", encoding="utf-8", buffering=1) as log,
        tempfile.TemporaryDirectory(prefix="host-tools-", dir=work) as host_tools,
    ):
        # The R2 kernel's gcc-wrapper.py uses /usr/bin/env python. Bind that
        # name to this Python 3 runner without changing Ubuntu or the BSP.
        (Path(host_tools) / "python").symlink_to(Path(sys.executable).resolve())
        environment = dict(os.environ, PATH=host_tools + os.pathsep + os.environ["PATH"])
        if sbk_profile:
            environment.update(sbk_profile["environment"])
            if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,63}", output.name):
                raise ValueError("SBK output name must be a bounded build ID")
            environment["SBK_IMAGE_RELEASE"] = json.dumps({
                "schema_version": 1, "build_id": output.name,
                "board": manifest["board"], "bsp": manifest["release"],
                "hardware_base": manifest["hardware_base"],
                "profile": profile, "repo_commit": repo_commit,
                "recipe_sha256": recipe_digest["sha256"],
                "profile_sha256": hashlib.sha256(json.dumps(
                    sbk_profile["inputs"], sort_keys=True).encode()).hexdigest(),
                "application_integrated": False, "production_admission": False,
                "console_access": "sbk-maint-local-password-enrollment",
                "lab_network": sbk_profile["lab"],
            })
        log.write(f"Vendor python: {sys.executable} ({platform.python_version()})\n")
        staged_file(work, source / "build.sh")
        follower = build_sbk.start_log_follow(source, output) if sbk_profile else None
        try:
            build_started = time.time_ns()
            for command in commands:
                print(" ".join(command), flush=True)
                log.write(f"\n{datetime.now(timezone.utc).isoformat()} {' '.join(command)}\n")
                started = time.time_ns()
                execute(
                    command, cwd=source, stdin=subprocess.DEVNULL, stdout=log,
                    stderr=subprocess.STDOUT, env=environment, check=True,
                )
                if sbk_profile and command == commands[0]:
                    build_sbk.check_sdk_config(sbk_profile, source)
                if sbk_profile and command == config_command:
                    build_sbk.check_root_config(
                        sbk_profile, source / "buildroot/output/OK3562_Linux/.config")
                    build_sbk.package_info(sbk_profile, source, output, environment, log,
                                           "packages-preflight.json", execute)
                    for target in sbk_profile["clean_targets"]:
                        execute(build_sbk.make_command(source, target + "-dirclean"),
                                       stdout=log, stderr=subprocess.STDOUT, env=environment, check=True)
                    sbk_profile["pending_cleanup"].unlink(missing_ok=True)
            if sbk_profile:
                extra_artifacts = build_sbk.finish(sbk_profile, source, output, environment, log,
                                                  execute, rootfs_only=rootfs_only)
        finally:
            if follower:
                follower[0].set()
                follower[1].join(timeout=5)

    rockdev = source / "rockdev"
    image_name = "rootfs.img" if rootfs_only else "update.img"
    image = staged_file(work, source / "buildroot/output/OK3562_Linux/images/rootfs.ext4"
                        if rootfs_only else rockdev / "update.img")
    if image.stat().st_mtime_ns < (build_started if rootfs_only else started):
        raise ValueError("Build did not produce a fresh " + image_name)
    with image.open("rb") as stream:
        if not rootfs_only and stream.read(4) != b"RKFW":
            raise ValueError("update.img is missing the Rockchip RKFW header.")
    components = (dict(preserved, **{"rootfs.img": measure(image)}) if rootfs_only else {
        name: measure(staged_file(work, rockdev / name)) for name in IMAGE_COMPONENTS
    })
    if not rootfs_only and (rockdev / "uboot.img").exists():
        components["uboot.img"] = measure(staged_file(work, rockdev / "uboot.img"))
    if rootfs_only:
        for name, expected in preserved.items():
            if measure(staged_file(work, rockdev / name)) != expected:
                raise ValueError("Rootfs build modified a preserved component: " + name)
        flash_plan = output / "rootfs-flash.json"
        flash_plan.write_text(json.dumps({
            "schema_version": 1, "artifact": image_name, "board": manifest["board"],
            "hardware_base": manifest["hardware_base"],
            "mode": "single-partition", "partition_label": "rootfs",
            "expected_partuuid": "614e0000-0000-4b53-8000-1d28000054a9", "preserve_userdata": True,
            "base_build_id": base_artifacts.name,
            "base_manifest": measure(base_artifacts / "build-manifest.json"),
            "factory_parameter": components["parameter.txt"],
            "instruction": "Read current partition table in Loader mode; write only rootfs. No full firmware upgrade or erase."
        }, indent=2) + "\n")
        extra_artifacts["rootfs-flash.json"] = flash_plan
    elif sbk_profile:
        if measure(extra_artifacts["rootfs.img"]) != components["rootfs.img"]:
            raise ValueError("Standalone rootfs differs from firmware component")
        flash_plan = output / "rootfs-flash.json"
        flash_plan.write_text(json.dumps({
            "schema_version": 1, "artifact": "rootfs.img", "board": manifest["board"],
            "hardware_base": manifest["hardware_base"],
            "mode": "single-partition", "partition_label": "rootfs",
            "expected_partuuid": "614e0000-0000-4b53-8000-1d28000054a9", "preserve_userdata": True,
            "build_id": output.name, "factory_parameter": components["parameter.txt"],
            "instruction": "Read current partition table in Loader mode; write only rootfs. No full firmware upgrade or erase."
        }, indent=2) + "\n")
        extra_artifacts["rootfs-flash.json"] = flash_plan

    # Verify the copy before publishing it, including when output is a host share.
    artifact = measure(image)
    with tempfile.TemporaryDirectory(prefix=".publish-", dir=output) as temporary:
        staging = Path(temporary)
        shutil.copyfile(image, staging / image_name)
        if measure(staging / image_name) != artifact:
            raise ValueError("Copied image failed SHA-256 verification.")
        checksums = [f'{artifact["sha256"]}  {image_name}']
        additional = {}
        for name, path in extra_artifacts.items():
            expected = measure(path)
            shutil.copyfile(path, staging / name)
            if measure(staging / name) != expected:
                raise ValueError("Copied artifact failed SHA-256 verification: " + name)
            additional[name] = expected
            checksums.append(f'{expected["sha256"]}  {name}')
        (staging / "SHA256SUMS").write_text("\n".join(checksums) + "\n", encoding="utf-8")
        report = {
            "bsp": manifest,
            "role": "sbk-rootfs-lab" if rootfs_only else "sbk-os-integration" if sbk_profile else "stock-board-test",
            "finished_utc": datetime.now(timezone.utc).isoformat(),
            "repo_commit": repo_commit,
            "recipe": recipe_digest,
            "manifest": measure(MANIFEST),
            "runner": {
                "machine": platform.machine(),
                "kernel": platform.release(),
                "environment": Path("/etc/os-release").read_text(encoding="utf-8"),
                "vendor_python": platform.python_version(),
            },
            "commands": commands,
            "image": {"name": image_name, **artifact},
            "rockdev_components": components,
            "additional_artifacts": additional,
        }
        if sbk_profile:
            report["sbk_profile"] = sbk_profile["inputs"]
        if rootfs_only:
            report["base_build_id"] = base_artifacts.name
            report["base_manifest"] = measure(base_artifacts / "build-manifest.json")
            report["preserved_components"] = preserved
        (staging / "build-manifest.json").write_text(
            json.dumps(report, indent=2) + "\n", encoding="utf-8",
        )
        for name in (*extra_artifacts, image_name, "SHA256SUMS", "build-manifest.json"):
            (staging / name).rename(output / name)
    print(f"Published: {output / image_name}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bsp", required=True, type=Path, help="directory containing Tools and OS image and source code")
    subcommands = parser.add_subparsers(dest="action", required=True)
    subcommands.add_parser("verify", help="check the local Forlinx inputs against the R2 lock")
    prepare = subcommands.add_parser("prepare", help="verify and unpack the BSP to a new Linux work directory")
    prepare.add_argument("--scratch-root", required=True, type=Path)
    build = subcommands.add_parser("build", help="verify and build the stock RKFW image on Linux x86_64")
    build.add_argument("--scratch-root", required=True, type=Path, help="writable Linux filesystem with room for the BSP")
    build.add_argument("--prepared-work", type=Path, help="completed prepare directory under --scratch-root")
    build.add_argument("--output", required=True, type=Path, help="new directory for the build log and verified firmware")
    build.add_argument("--repo-commit", required=True, help="baseline Windows Git commit for the recipe; recipe hash is recorded separately")
    build.add_argument("--profile", choices=("stock", "sbk-dev"), default="stock")
    build.add_argument("--repo-root", type=Path, help="read-only Windows repo share for SBK configuration")
    build.add_argument("--source-cache", type=Path, help="verified SBK upstream archives on Windows")
    build.add_argument("--refresh-profile", action="store_true", help="explicit retry with changed overlay/hooks only")
    build.add_argument("--rootfs-only", action="store_true", help="build/export only rootfs for an unchanged verified BSP base")
    build.add_argument("--base-artifacts", type=Path, help="verified full SBK artifacts to preserve kernel/layout")
    build.add_argument("--lab-config", type=Path, help="explicit versioned lab network input")
    build.add_argument("--lab-public-key", type=Path, help="Ed25519 public key only; private key stays on Windows")
    args = parser.parse_args()
    if args.action == "build":
        signal.signal(signal.SIGTERM, cancel_build)
        signal.signal(signal.SIGINT, cancel_build)

    try:
        manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
        bsp = args.bsp.resolve(strict=True)
        if args.action != "verify":
            check_runner()
        if args.action != "build" or args.prepared_work is None:
            verify_inputs(bsp, manifest)
        if args.action == "prepare":
            work = prepare_source(bsp, manifest, args.scratch_root.resolve())
            print(f"Prepared: {work}", flush=True)
        if args.action == "build":
            build_image(
                bsp, manifest, args.scratch_root.resolve(), args.output.resolve(),
                args.repo_commit, args.prepared_work, args.profile, args.repo_root, args.source_cache,
                args.refresh_profile,
                args.rootfs_only, args.base_artifacts,
                args.lab_config, args.lab_public_key,
            )
    except BuildCancelled as error:
        print("OK3562-C build cancelled; command process group stopped", file=sys.stderr)
        return 128 + error.number
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"OK3562-C R2: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
