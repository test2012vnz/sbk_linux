"""Prepare isolated OP02 images, or boot a prepared package with a granted slot."""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import subprocess
import tarfile
import time


HERE = Path(__file__).resolve().parent
MIB = 1024 * 1024
BINARIES = {
    "manager-lab": "tests/sbk-edge-manager-config-lab",
    "projection-test": "apps/manager/observability/op02_manager_projection_test",
    "utc-test": "apps/manager/observability/op02_manager_utc_test",
    "reset-test": "apps/manager/observability/op02_manager_reset_test",
    "journal-test": "apps/manager/observability/observability/op02_journal_test",
    "alarm-test": "apps/manager/observability/observability/op02_alarm_test"}
FIXTURE_PATHS = ("tests/fixtures/config/site/lab-2eth.hardware.json",
                 "tests/fixtures/config/site/site.json", "tests/fixtures/config/site/network-2eth.json",
                 "tests/fixtures/config/site/network-v2-2eth.json",
                 "configs/device-profiles/schneider-pm5300-v1.json")


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest() if hasattr(hashlib, "file_digest") else digest_stream(stream)


def digest_stream(stream):
    digest = hashlib.sha256()
    for block in iter(lambda: stream.read(MIB), b""):
        digest.update(block)
    return digest.hexdigest()


def absolute(path, directory=False):
    path = Path(path)
    if not path.is_absolute() or path.resolve(strict=True) != path:
        raise ValueError("expected canonical absolute path: " + str(path))
    if directory and not path.is_dir():
        raise ValueError("expected directory")
    return path


def pinned(value):
    if set(value) != {"path", "sha256"} or not re.fullmatch("[0-9a-f]{64}", value["sha256"]):
        raise ValueError("invalid artifact pin")
    path = absolute(value["path"])
    if not path.is_file() or sha(path) != value["sha256"]:
        raise ValueError("artifact hash mismatch: " + str(path))
    return path


def command(argv, log):
    with log.open("a") as stream:
        stream.write(json.dumps(list(map(str, argv))) + "\n")
        stream.flush()
        subprocess.run(list(map(str, argv)), check=True, stdout=stream, stderr=subprocess.STDOUT)


def copy(source, target, mode=0o644):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)
    target.chmod(mode)


def inventory(root):
    entries = []
    for path in sorted(root.rglob("*")):
        rel = path.relative_to(root).as_posix()
        if path.is_symlink():
            target = os.readlink(path)
            try:
                resolved = path.resolve(strict=True)
            except (OSError, RuntimeError) as error:
                raise ValueError("invalid package link: " + rel) from error
            if Path(target).is_absolute() or not resolved.is_relative_to(root):
                raise ValueError("link escapes package: " + rel)
            if rel == "src" and target != "opt/sbk-op02/src":
                raise ValueError("compiled fixture alias must use its fixed package target")
            entries.append({"path": rel, "kind": "symlink", "target": target})
        elif path.is_file():
            entries.append({"path": rel, "kind": "file", "bytes": path.stat().st_size, "sha256": sha(path)})
        elif not path.is_dir():
            raise ValueError("special entry in package")
    return entries


def extract_deb(path, target, log):
    command(["dpkg-deb", "-x", path, target], log)


def is_elf(path):
    if not path.is_file() or path.is_symlink():
        return False
    with path.open("rb") as stream:
        return stream.read(4) == b"\x7fELF"


def fixture_alias(root, source):
    target = root / "opt/sbk-op02/src"
    if not all((target / name).is_file() for name in FIXTURE_PATHS):
        raise ValueError("compiled fixture source root is incomplete")
    for name in FIXTURE_PATHS:
        if not (target / name).resolve(strict=True).is_relative_to(root) or sha(target / name) != sha(source / name):
            raise ValueError("compiled fixture differs from the source snapshot")
    if (root / "src").exists() or (root / "src").is_symlink():
        raise ValueError("compiled fixture alias already present")
    (root / "src").symlink_to("opt/sbk-op02/src")
    if (root / "src").resolve(strict=True) != target:
        raise ValueError("compiled fixture alias mismatch")


def prepare(inputs, output):
    config = json.loads(absolute(inputs).read_text())
    if set(config) != {"source", "build", "sysroot", "python_debs", "kernel", "busybox", "qemu_debs", "host_root", "source_manifest"}:
        raise ValueError("prepare input keys")
    source, build, sysroot, python_debs, host_root = [absolute(config[key], directory=True)
        for key in ("source", "build", "sysroot", "python_debs", "host_root")]
    source_manifest = pinned(config["source_manifest"])
    for line in source_manifest.read_text().splitlines():
        digest, rel = line.split("  ", 1)
        logical = PurePosixPath(rel)
        if logical.is_absolute() or ".." in logical.parts or not re.fullmatch("[0-9a-f]{64}", digest):
            raise ValueError("source manifest path")
        if not (source / rel).resolve(strict=True).is_relative_to(source) or sha(source / rel) != digest:
            raise ValueError("source changed: " + rel)
    output = Path(output)
    if not output.is_absolute() or output.parent.resolve(strict=True) != output.parent or output.exists() or output.is_symlink():
        raise ValueError("output must be a new directory under a canonical parent")
    output.mkdir(mode=0o700)
    root, host, kernel_root = [output / name for name in ("root", "qemu-host", "kernel")]
    for path in (root, host, kernel_root):
        path.mkdir()
    log = output / "prepare.log"
    lock = json.loads((source / "dependencies.lock.json").read_text())["dependencies"]
    runtime_pins = []
    for item in lock["qemu_gateway_python"]["packages"]:
        path = python_debs / item["name"]
        if path.stat().st_size != item["bytes"] or sha(path) != item["sha256"]:
            raise ValueError("Python package pin mismatch")
        extract_deb(path, root, log)
        runtime_pins.append({"name": path.name, "sha256": item["sha256"]})
    for value in config["qemu_debs"]:
        path = pinned(value)
        extract_deb(path, host, log)
        runtime_pins.append(value)
    extract_deb(pinned(config["kernel"]), kernel_root, log)
    extract_deb(pinned(config["busybox"]), root, log)
    for name, relative in BINARIES.items():
        original = build / relative
        header = subprocess.check_output(["readelf", "-h", original], text=True)
        if "AArch64" not in header:
            raise ValueError("non-ARM binary: " + name)
        copy(original, root / "opt/sbk-op02/bin" / name, 0o755)
        with (output / "elf.log").open("a") as stream:
            subprocess.run(["readelf", "-h", "-l", "-V", original], check=True, stdout=stream)
    app_root = root / "opt/sbk-op02"
    for name in ("manager_process_test.py", "manager_reset_process_test.py", "quota_process_test.py"):
        copy(source / "apps/manager/observability/tests" / name,
             app_root / "src/apps/manager/observability/tests" / name)
    shutil.copytree(source / "tests/fixtures/config/site", app_root / "src/tests/fixtures/config/site")
    copy(source / "configs/device-profiles/schneider-pm5300-v1.json",
         app_root / "src/configs/device-profiles/schneider-pm5300-v1.json")
    fixture_alias(root, source)
    copy(HERE / "init.sh", root / "init", 0o755)
    copy(HERE / "collector.py", app_root / "collector.py")

    # Include dynamic dependencies of every ELF from Python and OP02.
    queue = [p for p in root.rglob("*") if is_elf(p)]
    library_dirs = [root / "usr/lib/aarch64-linux-gnu", root / "lib/aarch64-linux-gnu",
                    sysroot / "usr/lib/aarch64-linux-gnu", sysroot / "usr/aarch64-linux-gnu/lib"]
    checked = set()
    while queue:
        elf = queue.pop()
        if elf in checked:
            continue
        checked.add(elf)
        dynamic = subprocess.check_output(["readelf", "-d", elf], text=True)
        for needed in re.findall(r"Shared library: \[([^\]]+)\]", dynamic):
            destination = root / "usr/lib/aarch64-linux-gnu" / needed
            if not destination.exists():
                found = next((directory / needed for directory in library_dirs if (directory / needed).exists()), None)
                if found is None:
                    raise ValueError("missing target library: " + needed)
                copy(found, destination, 0o755)
            queue.append(destination)
    copy(sysroot / "usr/aarch64-linux-gnu/lib/ld-linux-aarch64.so.1", root / "lib/ld-linux-aarch64.so.1", 0o755)
    (root / "bin").mkdir(exist_ok=True)
    for name, target in (("busybox", "/usr/bin/busybox"), ("sh", "/usr/bin/busybox"), ("python3", "/usr/bin/python3.12")):
        (root / "bin" / name).symlink_to(target)
    for name in ("dev", "proc", "sys", "run", "tmp", "data", "quota", "etc"):
        (root / name).mkdir(exist_ok=True)
    (root / "tmp").chmod(0o1777)
    (root / "etc/passwd").write_text("root:x:0:0:root:/:/bin/sh\nop02:x:21001:21001:OP02:/data/work:/bin/sh\n")
    (root / "etc/group").write_text("root:x:0:\nop02:x:21001:\n")
    for path in root.rglob("*"):
        if path.is_symlink() and os.readlink(path).startswith("/"):
            target = root / os.readlink(path).lstrip("/")
            path.unlink()
            path.symlink_to(os.path.relpath(target, path.parent))
    nics = json.loads((source / "tests/qemu/wan-lan-256mib.nics.json").read_text())
    if set(nics) != {"eth_1", "eth_2"} or len(set(nics.values())) != 2:
        raise ValueError("two-NIC profile required")
    (app_root / "nics.json").write_text(json.dumps(nics))
    manifest = {"format": "sbk.op02.arm64-package", "version": 1, "source_manifest_sha256": sha(source_manifest),
                "files": inventory(root)}
    payload_bytes = sum(item.get("bytes", 0) for item in manifest["files"])
    if payload_bytes >= 192 * MIB:
        raise ValueError("payload exceeds root image budget")
    (app_root / "manifest.json").write_text(json.dumps(manifest, sort_keys=True))
    with tarfile.open(output / "op02-arm64-package.tar.gz", "w:gz") as archive:
        for path in sorted(root.rglob("*")):
            relative = path.relative_to(root).as_posix()
            if PurePosixPath(relative).is_absolute() or ".." in PurePosixPath(relative).parts:
                raise ValueError("package traversal")
            archive.add(path, arcname=relative, recursive=False)
    for name, size in (("root.ext4", 256), ("data.ext4", 64), ("quota.ext4", 16)):
        path = output / name
        with path.open("xb") as stream:
            stream.truncate(size * MIB)
        args = ["mke2fs", "-q", "-F", "-t", "ext4"]
        if name == "root.ext4":
            args += ["-d", str(root)]
        command(args + [path], log)
        command(["e2fsck", "-fn", path], log)
    kernel = next((kernel_root / "boot").glob("vmlinuz-*"))
    copy(kernel, output / "vmlinuz", 0o644)
    prepared = {"format": "sbk.op02.qemu-prepared", "version": 1, "payload_bytes": payload_bytes,
                "artifacts": {name: sha(output / name) for name in
                    ("vmlinuz", "root.ext4", "data.ext4", "quota.ext4", "op02-arm64-package.tar.gz")},
                "qemu": str(host / "usr/bin/qemu-system-aarch64"), "host_root": str(host_root),
                "runtime_pins": runtime_pins, "nics": nics, "input_sha256": sha(Path(inputs))}
    (output / "prepared.json").write_text(json.dumps(prepared, indent=2, sort_keys=True))
    print(json.dumps({"prepared": str(output), "payload_bytes": payload_bytes}))


def boot(prepared_path, output):
    prepared_path = absolute(prepared_path, directory=True)
    prepared = json.loads((prepared_path / "prepared.json").read_text())
    for name, digest in prepared["artifacts"].items():
        if name not in {"vmlinuz", "root.ext4", "data.ext4", "quota.ext4", "op02-arm64-package.tar.gz"} or sha(prepared_path / name) != digest:
            raise ValueError("prepared artifact changed")
    output = Path(output)
    if not output.is_absolute() or output.parent.resolve(strict=True) != output.parent:
        raise ValueError("canonical output parent required")
    output.mkdir(mode=0o700)
    # Copies are unique to this run. Prepared disks remain the recovery baseline.
    for name in ("data.ext4", "quota.ext4"):
        shutil.copyfile(prepared_path / name, output / name)
    host_root = absolute(prepared["host_root"], directory=True)
    qemu = absolute(prepared["qemu"])
    qemu_host = qemu.parents[2]
    libraries = f"{qemu_host}/usr/lib/x86_64-linux-gnu:{qemu_host}/lib/x86_64-linux-gnu:{host_root}/usr/lib/x86_64-linux-gnu"
    args = [str(host_root / "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2"), "--library-path", libraries, str(qemu),
            "-L", str(qemu_host / "usr/share/qemu"), "-machine", "virt", "-accel", "tcg,thread=single",
            "-cpu", "cortex-a53", "-smp", "2", "-m", "256", "-display", "none", "-monitor", "none",
            "-serial", "stdio", "-no-reboot", "-qmp", f"unix:{output}/qmp,server=on,wait=off"]
    for role, mac in (("wan", prepared["nics"]["eth_1"]), ("lan", prepared["nics"]["eth_2"])):
        args += ["-netdev", f"user,id={role},restrict=on", "-device", f"virtio-net-device,netdev={role},mac={mac}"]
    for index, name in enumerate(("root.ext4", "data.ext4", "quota.ext4")):
        image = prepared_path / name if index == 0 else output / name
        args += ["-drive", f"file={image},format=raw,if=none,id=d{index}" + (",readonly=on" if index == 0 else ""),
                 "-device", f"virtio-blk-pci,drive=d{index},addr=0x{index + 4:x}"]
    args += ["-kernel", str(prepared_path / "vmlinuz"), "-append",
             "console=ttyAMA0 root=/dev/vda rootfstype=ext4 ro rootwait init=/init panic=1 quiet"]
    (output / "command.json").write_text(json.dumps(args))
    start = time.monotonic()
    env = dict(os.environ, QEMU_MODULE_DIR=str(qemu_host / "usr/lib/x86_64-linux-gnu/qemu"))
    with (output / "serial.log").open("w") as stream:
        try:
            call = subprocess.run(args, stdout=stream, stderr=subprocess.STDOUT, env=env, timeout=600)
            exit_code = call.returncode
        except subprocess.TimeoutExpired:
            exit_code = 124
    serial = (output / "serial.log").read_text(errors="replace")
    for line in serial.splitlines():
        if line.startswith("OP02_LOG="):
            item = json.loads(line[len("OP02_LOG="):])
            if not re.fullmatch("[a-z0-9_-]+", item["name"]) or len(item["text"]) > 65536:
                raise ValueError("guest log bounds")
            content = item["text"].encode()
            if hashlib.sha256(content).hexdigest() != item["sha256"]:
                raise ValueError("guest log digest")
            (output / (item["name"] + ".log")).write_bytes(content)
    reports = [json.loads(line[len("OP02_REPORT="):]) for line in serial.splitlines() if line.startswith("OP02_REPORT=")]
    ok = exit_code == 0 and len(reports) == 1 and reports[0].get("ok") is True and "OP02_GUEST_EXIT=0" in serial
    if ok:
        phases = reports[0].get("phases", [])
        ok = len(phases) == 29 and len({p["name"] for p in phases}) == 29 and all(p["exit_code"] == 0 for p in phases)
    result = {"ok": ok, "qemu_exit": exit_code, "elapsed_seconds": time.monotonic() - start,
              "guest": reports[0] if len(reports) == 1 else None}
    (output / "summary.json").write_text(json.dumps(result, indent=2, sort_keys=True))
    if not ok:
        raise RuntimeError("OP02 QEMU checkpoint failed; see serial.log and summary.json")
    (output / "qmp").unlink(missing_ok=True)
    for name in ("data.ext4", "quota.ext4"):
        (output / name).unlink()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    plan = sub.add_parser("prepare")
    plan.add_argument("inputs")
    plan.add_argument("output")
    run = sub.add_parser("boot")
    run.add_argument("prepared")
    run.add_argument("output")
    args = parser.parse_args()
    if args.action == "prepare":
        prepare(args.inputs, args.output)
    else:
        boot(args.prepared, args.output)


if __name__ == "__main__":
    main()
