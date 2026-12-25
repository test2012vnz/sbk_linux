"""Build the R1 headless userspace against a verified stock boot image."""

import csv
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from build_bsp import build_lock, check_runner, measure, staged_file
from footprint_model import account, inventory, package_claims, resolve_in_root
from verify_sbk import allow_cleanup
import lab_network


PROFILE = "horus-r1-headless"
DEFCONFIG = "sbk_edge_horus_linux61_headless_defconfig"
KERNEL_RELEASE = "6.1.118"
REQUIRED = {
    "BR2_aarch64", "BR2_cortex_a53", "BR2_TOOLCHAIN_BUILDROOT_GLIBC",
    "BR2_PACKAGE_HOST_LINUX_HEADERS_CUSTOM_6_1", "BR2_INIT_SYSTEMD", "BR2_ROOTFS_MERGED_USR",
    "BR2_PACKAGE_BUSYBOX", "BR2_PACKAGE_DBUS", "BR2_PACKAGE_NETWORK_MANAGER",
    "BR2_PACKAGE_NETWORK_MANAGER_CLI", "BR2_PACKAGE_NFTABLES", "BR2_PACKAGE_IPROUTE2",
    "BR2_PACKAGE_ETHTOOL", "BR2_PACKAGE_CHRONY", "BR2_PACKAGE_CA_CERTIFICATES",
    "BR2_PACKAGE_OPENSSH_SERVER", "BR2_PACKAGE_OPENSSH_KEY_UTILS", "BR2_TARGET_ROOTFS_EXT2_4",
    "BR2_PACKAGE_UTIL_LINUX_LIBBLKID", "BR2_PACKAGE_UTIL_LINUX_MOUNTPOINT", "BR2_PACKAGE_E2FSPROGS",
}
FORBIDDEN = {
    "BR2_LINUX_KERNEL", "BR2_TARGET_UBOOT", "BR2_TARGET_ENABLE_ROOT_LOGIN",
    "BR2_PACKAGE_OPENSSH_CLIENT", "BR2_PACKAGE_OPENSSH_GEN_KEYS",
    "BR2_PACKAGE_SYSTEMD_NETWORKD", "BR2_PACKAGE_SYSTEMD_RESOLVED", "BR2_PACKAGE_SYSTEMD_TIMESYNCD",
    "BR2_PACKAGE_NETWORK_MANAGER_MODEM_MANAGER", "BR2_PACKAGE_QT5", "BR2_PACKAGE_WESTON",
    "BR2_PACKAGE_XORG7", "BR2_PACKAGE_CHROMIUM", "BR2_PACKAGE_PYTHON3", "BR2_PACKAGE_STRONGSWAN",
    "BR2_PACKAGE_RAUC", "BR2_PACKAGE_BLUEZ5_UTILS", "BR2_PACKAGE_WPA_SUPPLICANT", "BR2_PACKAGE_MODEM_MANAGER",
    "BR2_PACKAGE_LIBOPENSSL_ENABLE_SSL3", "BR2_PACKAGE_LIBOPENSSL_ENABLE_WEAK_SSL",
    "BR2_PACKAGE_LIBOPENSSL_UNSECURE",
    "BR2_PACKAGE_FORLINX", "BR2_PACKAGE_FORLINX_CMD", "BR2_PACKAGE_IFUPDOWN_SCRIPTS",
}
PRESERVE = {
    "parameter.txt", "MiniLoaderAll.bin", "uboot.img", "env.img", "misc.img", "boot.img",
    "recovery.img", "userdata.img",
}


def check_config(path):
    enabled = set(re.findall(r"^(BR2_[A-Za-z0-9_]+)=y$", path.read_text(), re.MULTILINE))
    missing, unwanted = REQUIRED - enabled, FORBIDDEN & enabled
    if missing or unwanted:
        raise ValueError(f"Headless config is missing {sorted(missing)} or enables {sorted(unwanted)}")


def check_base(work, source, baseline, manifest, lock_sha):
    base = json.loads((baseline / "build-manifest.json").read_text(encoding="utf-8"))
    if (base["verification"] != "passed" or base["role"] != "stock-board-test"
            or base["bsp_lock_sha256"] != lock_sha or base["bsp"] != manifest):
        raise ValueError("Baseline must be a verified stock build of the same BSP lock")
    for name in sorted(PRESERVE | {"rootfs.img"}):
        if measure(staged_file(work, source / "rockdev" / name)) != base["components"][name]:
            raise ValueError(f"Prepared work differs from verified baseline: {name}")
    if measure(baseline / "parameter.txt") != base["components"]["parameter.txt"]:
        raise ValueError("Baseline parameter file differs from the verified manifest")
    return base


def prepare_overlay(repo, external, policy, key):
    original = repo / "packaging/buildroot"
    external.mkdir()
    for name in ("external.desc", "external.mk", "Config.in"):
        shutil.copyfile(original / name, external / name)
    (external / "configs").mkdir()
    shutil.copyfile(original / "configs" / DEFCONFIG, external / "configs" / DEFCONFIG)
    for name in ("sbk-edge-horus", PROFILE):
        shutil.copytree(original / "board" / name, external / "board" / name)
    for hook in (external / "board").rglob("post-*.sh"):
        hook.chmod(0o755)
    return lab_network.render(external, policy, key)


def build(args, bsp, manifest, lock_sha, stage, build_environment, lock_path):
    check_runner()
    work = args.prepared_work.resolve(strict=True)
    source = work / manifest["source_directory"]
    if staged_file(work, work / ".sbk-linux61-source.sha256").read_text().strip() != lock_sha:
        raise ValueError("Use work prepared by the current R1 lock")
    if not 1 <= args.jobs <= 32 or not re.fullmatch(r"[0-9a-f]{40}", args.repo_commit):
        raise ValueError("Expected 1–32 jobs and the full Windows HEAD")
    repo = args.repo_root.resolve(strict=True)
    output = args.output.resolve()
    cache = args.download_dir.resolve(strict=True)
    build_dir = args.build_dir.resolve()
    if not re.fullmatch(r"[a-z0-9][a-z0-9_.-]{0,63}", output.name):
        raise ValueError("Output directory name must be a build ID")
    if build_dir == work or work in build_dir.parents or not build_dir.is_dir():
        raise ValueError("Build directory must be created separately from the R1 baseline work")
    baseline = args.baseline.resolve(strict=True)
    with build_lock(work), build_lock(build_dir) as build_fd:
        base = check_base(work, source, baseline, manifest, lock_sha)
        output.mkdir(parents=True, exist_ok=False)
        external = build_dir / "recipe"
        # Buildroot's generated files need a stable external-tree path for incremental retries.
        if external.exists():
            with (build_dir / "lab-policy.json").open() as fp:
                policy = json.load(fp)
            current_defconfig = repo / "packaging/buildroot/configs" / DEFCONFIG
            if measure(current_defconfig) != measure(external / "configs" / DEFCONFIG):
                raise ValueError("Defconfig changed. Use a fresh build directory")
        else:
            policy = prepare_overlay(repo, external, args.lab_config, args.lab_public_key)
            (build_dir / "lab-policy.json").write_text(json.dumps(policy) + "\n")
        shutil.copytree(external, output / "recipe-inputs")
        snapshot = output / "recipe-source"
        snapshot.mkdir()
        for path in (Path(__file__), lock_path, *(
                Path(__file__).with_name(name) for name in ("build_linux61.py", "build_bsp.py", "lab_network.py",
                                                          "footprint_model.py", "verify_sbk.py"))):
            shutil.copyfile(path, snapshot / path.name)
        shims = build_dir / "host-bin"
        shims.mkdir(exist_ok=True)
        for name in ("python", "e2fsck"):
            if (shims / name).is_symlink():
                (shims / name).unlink()
        env = build_environment(shims, args.host_tools.resolve(strict=True) if args.host_tools else None)
        env["SBK_R1_MODULES"] = str(build_dir / "modules")
        env["SBK_IMAGE_RELEASE"] = json.dumps({
            "schema_version": 1, "board": manifest["board"], "hardware_base": manifest["hardware_base"],
            "bsp": manifest["release"], "profile": PROFILE, "build_id": output.name,
            "repo_commit": args.repo_commit, "application_integrated": False,
            "production_admission": False, "lab_network": policy,
            "base_manifest": measure(baseline / "build-manifest.json"),
        })
        make = ["make", "-C", str(source / "buildroot"), f"O={build_dir / 'output'}",
                f"BR2_EXTERNAL={external}", f"BR2_DL_DIR={cache}", f"BR2_JLEVEL={args.jobs}"]
        config = build_dir / "output/.config"
        with (output / "build.log").open("wb", buffering=0) as log:
            def run(command):
                stage(command, build_dir, log, build_fd, stdin=subprocess.DEVNULL, environment=env)

            modules = build_dir / "modules"
            rootfs = staged_file(work, source / "rockdev/rootfs.img")
            if not modules.exists():
                run(["debugfs", "-R", f"rdump /lib/modules {build_dir}", str(rootfs)])
            staged_file(build_dir, modules / KERNEL_RELEASE / "modules.dep")
            if not config.exists():
                run([*make, DEFCONFIG])
            check_config(config)
            shutil.copyfile(config, output / "buildroot.config")
            run([*make, "all"])
            run([*make, "sdk"])
            run([*make, "legal-info"])
            publish(args, manifest, lock_sha, work, source, base, baseline, build_dir, output,
                    make, env, run)


def verify_sdk(sdk_archive, root, scratch, run):
    sdk = scratch / "sdk"
    sdk.mkdir()
    run(["tar", "-xzf", str(sdk_archive), "-C", str(sdk), "--strip-components=1", "--no-same-owner"])
    run(["bash", "-c", 'cd "$1" && ./relocate-sdk.sh', "relocate-sdk", str(sdk)])
    compiler = sdk / "bin/aarch64-buildroot-linux-gnu-g++"
    run([str(compiler), "--version"])
    smoke = scratch / "sdk-probe.cpp"
    smoke.write_text(
        '#include <iostream>\n#include <span>\n#include <openssl/crypto.h>\n'
        'int main() { int values[]{6, 1, 118}; std::span<const int> version{values}; '
        'std::cout << OpenSSL_version(0) << "\\n"; return version[2] == 118 ? 0 : 1; }\n')
    executable = scratch / "sdk-probe"
    run([str(compiler), "-std=c++20", str(smoke), "-lcrypto", "-o", str(executable)])
    qemu = shutil.which("qemu-aarch64-static")
    if not qemu or not shutil.which("bwrap"):
        raise ValueError("SDK verification requires qemu-aarch64-static and bwrap")
    (root / "qemu").touch()
    (root / "sdk-probe").touch()
    isolate = ["bwrap", "--unshare-all", "--die-with-parent", "--ro-bind", str(root), "/",
               "--proc", "/proc", "--dev", "/dev", "--ro-bind", qemu, "/qemu",
               "--ro-bind", str(executable), "/sdk-probe", "--chdir", "/",
               "--setenv", "PATH", "/usr/sbin:/usr/bin:/sbin:/bin"]
    run([*isolate, "/qemu", "/sdk-probe"])
    run([*isolate, "/qemu", "/bin/sh", "/usr/libexec/sbk-edge/pre-init.sh", "--check-utilities"])
    run([*isolate, "/qemu", "/usr/sbin/NetworkManager", "--version"])


def verify_rootfs(image, sdk_archive, build_dir, output, run):
    """Inspect the final filesystem after fakeroot rather than target staging."""
    with tempfile.TemporaryDirectory(prefix="rootfs-check-", dir=build_dir) as scratch:
        scratch = Path(scratch)
        root = scratch / "root"
        root.mkdir()
        try:
            run(["debugfs", "-R", f"rdump / {root}", str(image)])
            rows = inventory(root)
            if any(row.get("elf") and (row["elf_class"], row["elf_machine"]) != (2, 183) for row in rows):
                raise ValueError("Rootfs contains a non-AArch64 ELF")
            for path in ("usr/lib/systemd/systemd", "usr/sbin/NetworkManager", "usr/sbin/sshd",
                         "usr/sbin/nft", "usr/sbin/chronyd", "usr/bin/nmcli", "usr/bin/ssh-keygen",
                         "usr/sbin/blkid",
                         "etc/ssl/certs/ca-certificates.crt", "usr/lib/modules/6.1.118/modules.dep"):
                if resolve_in_root(root, path) is None:
                    raise ValueError(f"Required path missing from image: {path}")
            privsep = root / "usr/share/sbk-edge/var-template/empty"
            if privsep.is_symlink() or not privsep.is_dir() or privsep.stat().st_mode & 0o777 != 0o755:
                raise ValueError("Missing SSH privilege separation directory template")
            if (root / "etc/hostname").read_text().strip() != "sbk-edge-horus":
                raise ValueError("Unexpected rootfs hostname")
            if list((root / "data").iterdir()) or list((root / "etc/ssh").glob("ssh_host_*_key")):
                raise ValueError("Rootfs contains persistent data or SSH host keys")
            for name, mode in (("passwd", 0o644), ("shadow", 0o600)):
                if (root / "etc" / name).readlink() != Path("/data/os/console-auth") / name:
                    raise ValueError(f"Unexpected persistent account link: {name}")
                template = root / "usr/share/sbk-edge" / (name + "-template")
                if template.stat().st_mode & 0o777 != mode:
                    raise ValueError(f"Unexpected mode on account template: {name}")
            claims = build_dir / "output/build/packages-file-list.txt"
            measured = account(rows, package_claims(claims.read_text()) if claims.is_file() else {})
            measured["ext4_image_bytes"] = image.stat().st_size
            measured["payload_goal_bytes"] = 100 * 1024 * 1024
            measured["payload_goal_met"] = measured["regular_payload_bytes"] < measured["payload_goal_bytes"]
            measured["arm64_elf_files"] = sum(bool(row.get("elf")) for row in rows)
            verify_sdk(sdk_archive, root, scratch, run)
        finally:
            allow_cleanup(scratch)
    (output / "footprint.json").write_text(json.dumps(measured, indent=2) + "\n")
    with (output / "package-size-stats.csv").open("w", newline="") as fp:
        csv_writer = csv.DictWriter(fp, fieldnames=("package", "payload_bytes", "regular_files"))
        csv_writer.writeheader()
        csv_writer.writerows(measured["packages"])
    return measured


def publish(args, manifest, lock_sha, work, source, base, baseline, build_dir, output, make, env, run):
    """Publish only after checking the artifact and the linked baseline again."""
    br_output = build_dir / "output"
    image = staged_file(build_dir, br_output / "images/rootfs.ext4")
    run([shutil.which("e2fsck", path=env["PATH"]), "-fn", str(image)])
    check_base(work, source, baseline, manifest, lock_sha)
    sdks = list((br_output / "images").glob("*_sdk-buildroot.tar.gz"))
    if len(sdks) != 1:
        raise ValueError(f"Expected one SDK archive, found {len(sdks)}")
    package_report = subprocess.check_output([*make, "--no-print-directory", "-s", "show-info"],
                                             env=env, timeout=120)
    packages = json.loads(package_report)
    (output / "packages.json").write_text(json.dumps(packages, indent=2) + "\n")
    measured = verify_rootfs(image, sdks[0], build_dir, output, run)
    shutil.copytree(br_output / "legal-info", output / "legal-info",
                    ignore=shutil.ignore_patterns("sources", "host-sources"))
    files = {}
    for name, src in (("rootfs.img", image), ("horus-r1-headless-sdk.tar.gz", sdks[0]),
                      ("parameter.txt", baseline / "parameter.txt")):
        files[name] = measure(src)
        pending = output / (name + ".tmp")
        shutil.copyfile(src, pending)
        if measure(pending) != files[name]:
            raise ValueError(f"Copy did not match the verified source: {name}")
        pending.rename(output / name)
    (output / "SHA256SUMS").write_text("".join(f"{v['sha256']}  {k}\n" for k, v in files.items()))
    report = {
        "board": manifest["board"], "bsp": manifest["release"], "profile": PROFILE,
        "bsp_lock_sha256": lock_sha, "build_id": output.name, "repo_commit": args.repo_commit,
        "finished_utc": datetime.now(timezone.utc).isoformat(), "verification": "passed",
        "base_manifest": measure(baseline / "build-manifest.json"),
        "preserved_components": {name: base["components"][name] for name in sorted(PRESERVE)},
        "kernel_release": KERNEL_RELEASE, "rootfs_regular_bytes": measured["regular_payload_bytes"],
        "payload_goal_met": measured["payload_goal_met"],
        "sdk_arm64_smoke": "passed",
        "image": {"name": "rootfs.img", **files["rootfs.img"]}, "files": files,
    }
    (output / "build-manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Published: {output / 'rootfs.img'}", flush=True)
