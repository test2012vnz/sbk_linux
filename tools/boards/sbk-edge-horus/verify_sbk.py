#!/usr/bin/env python3
"""Verify the SBK file image and relocated SDK without booting a physical board."""
import argparse
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import signal
import socket
import ssl
import stat
import subprocess
import tarfile
import tempfile
import threading
from datetime import datetime, timezone

from build_bsp import (BuildCancelled, SOURCE_STAMP, PRESERVED_COMPONENTS,
                       base_payload_components, build_lock, cancel_build, measure, run_checked)


def regular(path):
    if not stat.S_ISREG(path.stat().st_mode):
        raise ValueError("A regular file is required: " + str(path))
    return path


def run(command, log, scratch, capture=False, timeout=1800, lock_fd=None):
    log.write("\n$ " + " ".join(map(str, command)) + "\n")
    log.flush()
    if capture:
        with tempfile.TemporaryFile(mode="w+t", dir=scratch) as output:
            run_checked(command, stdout=output, stderr=log, timeout=timeout,
                        pass_fds=() if lock_fd is None else (lock_fd,))
            output.seek(0)
            value = output.read()
            log.write(value)
            log.flush()
            return value
    run_checked(command, stdout=log, stderr=subprocess.STDOUT, timeout=timeout,
                pass_fds=() if lock_fd is None else (lock_fd,))
    return ""


def allow_cleanup(root):
    for directory, names, _files in os.walk(root, followlinks=False):
        for p in [Path(directory), *(Path(directory) / n for n in names)]:
            if not p.is_symlink():
                p.chmod(p.stat().st_mode | stat.S_IWUSR | stat.S_IXUSR)


def verify_tls(target, execute, tests):
    execute(["openssl", "req", "-x509", "-newkey", "ed25519", "-nodes", "-days", "1",
             "-subj", "/CN=sbk-image-test.invalid",
             "-addext", "subjectAltName=DNS:sbk-image-test.invalid",
             "-keyout", str(tests / "tls-key.pem"), "-out", str(tests / "tls-cert.pem")])
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(tests / "tls-cert.pem", tests / "tls-key.pem")
    stop = threading.Event()
    # Filesystem Unix socket crosses the private network namespace without Internet.
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as server:
        server.bind(str(tests / "tls.sock"))
        server.listen(2)
        server.settimeout(0.5)
        def serve():
            while not stop.is_set():
                try:
                    connection, _ = server.accept()
                except socket.timeout:
                    continue
                with connection:
                    connection.settimeout(10)
                    try:
                        with context.wrap_socket(connection, server_side=True) as secure:
                            secure.recv(16384)
                            secure.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 15\r\nConnection: close\r\n\r\nSBK TLS fixture")
                    except (ssl.SSLError, OSError):
                        # The negative case deliberately aborts certificate validation.
                        pass
        thread = threading.Thread(target=serve, daemon=True)
        thread.start()
        arguments = ["/usr/bin/curl", "--silent", "--show-error", "--fail", "--noproxy", "*",
                     "--max-time", "10", "--unix-socket", "/tmp/tls.sock", "--cacert"]
        try:
            body = target(*arguments, "/tmp/tls-cert.pem", "https://sbk-image-test.invalid/", capture=True)
            if body != "SBK TLS fixture":
                raise ValueError("Unexpected verified HTTPS response")
            try:
                target(*arguments, "/etc/ssl/certs/ca-certificates.crt", "https://sbk-image-test.invalid/")
            except subprocess.CalledProcessError as error:
                if error.returncode != 60:
                    raise
            else:
                raise ValueError("curl accepted an untrusted certificate")
        finally:
            stop.set()
            thread.join(timeout=12)
            if thread.is_alive():
                raise ValueError("TLS fixture did not stop")


def save_json(path, value):
    with tempfile.NamedTemporaryFile(mode="w", prefix=path.name + ".", suffix=".tmp",
                                     dir=path.parent, delete=False) as stream:
        temporary = Path(stream.name)
        json.dump(value, stream, indent=2)
        stream.write("\n")
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def verify(args, log):
    artifact = args.artifacts.resolve(strict=True)
    source = args.bsp_source.resolve(strict=True)
    scratch = args.scratch_root.resolve(strict=True)
    if not re.fullmatch(r"/[A-Za-z0-9_./-]+", str(scratch)):
        raise ValueError("Use a Linux scratch path without spaces or shell punctuation")
    manifest = json.loads(regular(artifact / "build-manifest.json").read_text())
    rootfs_only = manifest["role"] == "sbk-rootfs-lab"
    if manifest["role"] not in ("sbk-os-integration", "sbk-rootfs-lab"):
        raise ValueError("The artifact is not an SBK OS integration image")
    image_name = manifest["image"].get("name", "update.img")
    if image_name != ("rootfs.img" if rootfs_only else "update.img"):
        raise ValueError("Unexpected image artifact name")
    for name, expected in {image_name: manifest["image"], **manifest["additional_artifacts"]}.items():
        actual = measure(regular(artifact / name))
        if any(actual[k] != expected[k] for k in actual):
            raise ValueError("Artifact checksum mismatch: " + name)
    rootfs = regular((artifact / "rootfs.img" if rootfs_only else source / "rockdev/rootfs.img").resolve(strict=True))
    if not rootfs_only:
        rootfs.relative_to(source)
    if measure(rootfs) != manifest["rockdev_components"]["rootfs.img"]:
        raise ValueError("BSP rootfs is different from the published package")
    parameter = regular(args.factory_parameter.resolve(strict=True))
    if measure(parameter)["sha256"] != "c5fb3cf142b4c6904c8fd55c2e077c7520476ff856e2b0db863e619f2f25819e":
        raise ValueError("Wrong R2 factory partition evidence")
    sdk_artifacts = artifact
    sdk_manifest = manifest
    if rootfs_only:
        if args.base_artifacts is None:
            raise ValueError("Rootfs checks require --base-artifacts")
        sdk_artifacts = args.base_artifacts.resolve(strict=True)
        if measure(sdk_artifacts / "build-manifest.json") != manifest["base_manifest"]:
            raise ValueError("Base manifest mismatch")
        sdk_manifest = json.loads((sdk_artifacts / "build-manifest.json").read_text())
        if set(manifest["preserved_components"]) != set(PRESERVED_COMPONENTS):
            raise ValueError("Incomplete preserved component evidence")
        for name, expected in manifest["preserved_components"].items():
            if measure((source / "rockdev" / name).resolve(strict=True)) != expected:
                raise ValueError("Preserved component changed: " + name)
        if measure(parameter) != manifest["preserved_components"]["parameter.txt"]:
            raise ValueError("Rootfs layout differs from verified R2 base")
        if measure(sdk_artifacts / "application-sdk.tar.gz") != sdk_manifest["additional_artifacts"]["application-sdk.tar.gz"]:
            raise ValueError("Base SDK checksum mismatch")
    with tempfile.TemporaryDirectory(prefix="sbk-verify-", dir=scratch) as temporary:
        work = Path(temporary)
        def execute(command, capture=False, timeout=1800):
            return run(command, log, work, capture, timeout, args.lock_fd)
        try:
            if rootfs_only:
                def unpack_base(command, **kwargs):
                    # This runner owns log routing; preserve the helper timeout.
                    return execute(command, timeout=kwargs.get("timeout", 1800))
                if base_payload_components(source.parent, source, sdk_artifacts, sdk_manifest, unpack_base) != manifest["preserved_components"]:
                    raise ValueError("Preserved component evidence differs from verified base payload")
                execute(["e2fsck", "-fn", str(rootfs)])
            else:
                execute(["bash", str(Path(__file__).with_name("verify-image.sh")),
                         str(source), str(artifact / "update.img"), str(parameter), str(work)],
                        timeout=1800)
            root = work / "root"
            root.mkdir()
            execute(["debugfs", "-R", "rdump / " + str(root), str(rootfs)])
            release = json.loads(regular(root / "etc/sbk-edge/image-release.json").read_text())
            expected_release = json.loads((artifact / "image-release.json").read_text())
            if release != expected_release or release["build_id"] != artifact.name:
                raise ValueError("Packaged OS release identity mismatch")
            if release["application_integrated"] or release["production_admission"]:
                raise ValueError("Unexpected production/application claim")
            bootargs = execute(["fdtget", "-t", "s", str(source / "kernel/arch/arm64/boot/dts/rockchip/OK3562-C-Linux.dtb"),
                                "/chosen", "bootargs"], capture=True).split()
            if "ro" not in bootargs or "rw" in bootargs:
                raise ValueError("Packaged DTB does not request a read-only root")
            machine_id = root / "etc/machine-id"
            if not machine_id.is_symlink() or machine_id.readlink() != Path("/data/os/machine-id"):
                raise ValueError("Unexpected persistent machine-id mapping")
            if any((root / "data").iterdir()) or list((root / "etc/ssh").glob("ssh_host_*_key")):
                raise ValueError("The common image contains persistent state or SSH identity")
            for forbidden in ("usr/bin/qmake", "usr/bin/node", "usr/bin/python3", "usr/bin/gcc",
                              "usr/bin/cmake", "usr/bin/weston"):
                if (root / forbidden).exists():
                    raise ValueError("Forbidden target tool: " + forbidden)
            elf_count = 0
            for p in root.rglob("*"):
                if p.is_symlink() or not p.is_file():
                    continue
                with p.open("rb") as stream:
                    header = stream.read(20)
                if header[:4] != b"\x7fELF":
                    continue
                if header[4:6] != b"\x02\x01" or int.from_bytes(header[18:20], "little") != 183:
                    raise ValueError("Foreign ELF in rootfs: " + str(p.relative_to(root)))
                elf_count += 1
            if not elf_count:
                raise ValueError("No target ELF found")
            # Extra partitions must contain no vendor media or shared identity.
            for name in (() if rootfs_only else ("oem.img", "userdata.img")):
                execute(["e2fsck", "-fn", str(source / "rockdev" / name)])
                value = execute(["debugfs", "-R", "ls -p /", str(source / "rockdev" / name)],
                                capture=True)
                entries = [line.split("/")[5] for line in value.splitlines() if line.startswith("/")]
                if set(entries) - {"", ".", "..", "lost+found"}:
                    raise ValueError("Unexpected extra partition payload: " + name)
            sdk_tar = sdk_artifacts / "application-sdk.tar.gz"
            unpack = work / "sdk-unpack"
            unpack.mkdir()
            with tarfile.open(sdk_tar) as archive:
                for member in archive.getmembers():
                    p = PurePosixPath(member.name)
                    if p.is_absolute() or ".." in p.parts:
                        raise ValueError("Unsafe SDK archive path")
            execute(["tar", "--extract", "--gzip", "--no-same-owner", "--file", str(sdk_tar),
                     "--directory", str(unpack)])
            candidates = list(unpack.glob("*/relocate-sdk.sh"))
            if (unpack / "relocate-sdk.sh").is_file():
                candidates.append(unpack / "relocate-sdk.sh")
            if len(candidates) != 1:
                raise ValueError("Missing or ambiguous SDK root")
            sdk = work / "relocated-sdk"
            candidates[0].parent.rename(sdk)
            project = artifact / "recipe-source/sdk-smoke"
            probe_build = work / "probe-build"
            script = (
                'set -e; cd "$1"; ./relocate-sdk.sh; source ./environment-setup; '
                '"$1/bin/cmake" --version; '
                '"$1/bin/cmake" -S "$2" -B "$3" '
                '-DCMAKE_TOOLCHAIN_FILE="$1/share/buildroot/toolchainfile.cmake" '
                '-DCMAKE_BUILD_TYPE=Release -DCMAKE_SKIP_RPATH=ON; '
                '"$1/bin/cmake" --build "$3" -j2'
            )
            execute(["bash", "-c", script, "sdk-smoke", str(sdk), str(project), str(probe_build)])
            probe = regular(probe_build / "sbk-sdk-smoke")
            execute(["readelf", "-h", "-l", "-d", "-V", str(probe)])
            headers = list(sdk.glob("*/sysroot/usr/include/openssl/opensslv.h"))
            if len(headers) != 1:
                raise ValueError("Missing or ambiguous SDK OpenSSL header")
            text = re.search(r'#\s*define\s+OPENSSL_VERSION_TEXT\s+"([^"]+)"', headers[0].read_text())
            if text is None:
                raise ValueError("SDK OpenSSL version text not found")
            native_qemu = shutil.which("qemu-aarch64-static")
            if native_qemu is None:
                raise ValueError("qemu-aarch64-static is required")
            tests = work / "test-tmp"
            tests.mkdir()
            for name in ("qemu", "sdk-smoke"):
                (root / name).touch()
            data = tests / "data"
            data.mkdir()
            runtime = tests / "run"
            runtime.mkdir()
            variable = tests / "var"
            shutil.copytree(root / "usr/share/sbk-edge/var-template", variable, symlinks=True)
            common = ["bwrap", "--unshare-user", "--uid", "0", "--gid", "0",
                      "--unshare-pid", "--unshare-net", "--unshare-uts", "--die-with-parent",
                      "--cap-add", "CAP_NET_ADMIN",
                      "--ro-bind", str(root), "/", "--proc", "/proc", "--dev", "/dev",
                      "--bind", str(tests), "/tmp", "--bind", str(data), "/data",
                      "--bind", str(runtime), "/run", "--bind", str(variable), "/var",
                      "--ro-bind", native_qemu, "/qemu",
                      "--ro-bind", str(probe), "/sdk-smoke", "--chdir", "/",
                      "--setenv", "PATH", "/usr/sbin:/usr/bin:/sbin:/bin"]
            def target(*command, capture=False):
                return execute([*common, "/qemu", *command], capture=capture, timeout=60)
            console_lab = (root / "etc/systemd/system/sbk-console-enroll.service").is_file()
            if console_lab:
                from runtime_checks import verify_runtime
                verify_runtime(root, target, execute, common, tests, log, args.lock_fd)
                from lab_network_checks import verify_lab
                lab_result = verify_lab(root, target, execute, common, tests, log, args.lock_fd)
            target("/sdk-smoke", text[1], "3.54.1")
            verify_tls(target, execute, tests)
            providers = target("/usr/bin/openssl", "list", "-providers", capture=True)
            if "default" not in providers or "legacy" in providers:
                raise ValueError("Unexpected OpenSSL providers")
            target("/usr/lib/systemd/systemd", "--version")
            for binary in ("/usr/sbin/NetworkManager", "/usr/sbin/nft", "/usr/sbin/chronyd",
                           "/usr/sbin/sshd", "/usr/sbin/swanctl", "/usr/libexec/ipsec/charon"):
                target("/lib/ld-linux-aarch64.so.1", "--list", binary)
            target("/usr/bin/ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", "/tmp/hostkey")
            ssh_config = target("/usr/sbin/sshd", "-T", "-h", "/tmp/hostkey", capture=True)
            for setting in ("permitrootlogin no", "passwordauthentication no", "pubkeyauthentication yes",
                            "listenaddress 127.0.0.1:22", "listenaddress [::1]:22"):
                if setting not in ssh_config:
                    raise ValueError("Unexpected sshd effective policy: " + setting)
            report = {
                "schema_version": 1, "checked_utc": datetime.now(timezone.utc).isoformat(),
                "result": "passed", "build_id": artifact.name,
                "image": manifest["image"], "sdk": sdk_manifest["additional_artifacts"]["application-sdk.tar.gz"],
                "sdk_base_build": sdk_artifacts.name,
                "rootfs_only": rootfs_only,
                "target_elf_count": elf_count, "sdk_smoke_sha256": measure(probe)["sha256"],
                "checks": ["rootfs-only R2 layout and preserved base components" if rootfs_only else "RKFW payload and R2 layout",
                           "preserved DTB and rootfs ext4" if rootfs_only else "FIT DTB and ext4",
                           "read-only boot argument and no shared OS identity",
                           "image release identity", "AArch64 ELF audit",
                           "OEM/userdata artifacts excluded and preserved" if rootfs_only else "empty OEM/userdata",
                           "SDK relocation and CMake C++20 cross-build",
                           "ARM userspace crypto/SQL/thread smoke", "dynamic library closure",
                           "HTTPS trusted certificate accepted and untrusted rejected",
                           "OpenSSL provider policy", "sshd config syntax and key-only policy"],
                "execution_backend": "qemu-aarch64-static in rootless bubblewrap, network isolated",
                "not_tested": ["board boot", "systemd boot", "physical IO/RTC/watchdog",
                               "sbk-maint UID 1104 interactive board session",
                               "VPN handshake/routing", "remote SSH authentication/provisioning",
                               "application production", "OTA"]
            }
            if console_lab:
                report["checks"].append("ARM boot/auth utilities, blocked failure, mode, empty/mismatch refusal, password digest and state preservation")
                if lab_result:
                    report["checks"].append("lab profile/authorization seeding, preserved custom config and SSH daemon on boot-like var")
            return report
        finally:
            allow_cleanup(work)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", required=True, type=Path)
    parser.add_argument("--bsp-source", required=True, type=Path)
    parser.add_argument("--factory-parameter", required=True, type=Path)
    parser.add_argument("--scratch-root", required=True, type=Path)
    parser.add_argument("--base-artifacts", type=Path, help="verified full image/SDK when checking a rootfs-only export")
    args = parser.parse_args()
    if os.name != "posix" or os.geteuid() == 0:
        parser.error("Use an unprivileged Linux runner")
    signal.signal(signal.SIGTERM, cancel_build)
    signal.signal(signal.SIGINT, cancel_build)
    artifact = args.artifacts.resolve(strict=True)
    evidence = artifact / "checks"
    evidence.mkdir(exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="sbk-", dir=evidence))
    for name in ("verify_sbk.py", "verify-image.sh", "build_bsp.py", "runtime_checks.py", "lab_network_checks.py"):
        shutil.copyfile(Path(__file__).with_name(name), evidence / name)
    status = {"schema_version": 1, "result": "running", "verifier": measure(Path(__file__)),
              "evidence_log": str((evidence / "verification.log").relative_to(artifact))}
    save_json(artifact / "sbk-verification.json", status)
    try:
        source = args.bsp_source.resolve(strict=True)
        if not (source.parent / SOURCE_STAMP).is_file():
            raise ValueError("Use a prepared R2 build directory")
        with build_lock(source.parent) as args.lock_fd:
            with (evidence / "verification.log").open("w", buffering=1) as log:
                report = verify(args, log)
        report.update({k: v for k, v in status.items() if k != "result"})
        save_json(evidence / "report.json", report)
        save_json(artifact / "sbk-verification.json", report)
    except BuildCancelled as error:
        save_json(artifact / "sbk-verification.json", dict(status, result="cancelled"))
        return 128 + error.number
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        failed = dict(status, result="failed", error=str(error))
        save_json(evidence / "report.json", failed)
        save_json(artifact / "sbk-verification.json", failed)
        print("SBK verification failed: " + str(error), flush=True)
        return 1
    print("SBK image/SDK verification passed. Physical-board tests remain separate.", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
