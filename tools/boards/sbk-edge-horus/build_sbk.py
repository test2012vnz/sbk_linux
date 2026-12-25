"""SBK Edge Horus profile preparation using the pinned Forlinx R2 BSP."""
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import threading

LOCK = Path(__file__).with_name("sbk-image.json")


def measure(path):
    data = path.read_bytes()
    return {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def tree_manifest(root):
    if any(p.is_symlink() for p in root.rglob("*")):
        raise ValueError("Profile sources must not contain symlinks")
    return {str(p.relative_to(root)): measure(p) for p in sorted(root.rglob("*"))
            if p.is_file() and p.suffix != ".md" and "__pycache__" not in p.parts}


def config_values(path):
    result = {}
    for line in path.read_text().splitlines():
        match = re.fullmatch(r"(?:# )?((?:CONFIG_|BR2_|RK_)[A-Za-z0-9_]+)(?:=(.*)| is not set)", line)
        if match:
            result[match[1]] = match[2] if match[2] is not None else "n"
    return result


def merge_config(base, fragment):
    additions = config_values(fragment)
    kept = [line for line in base.read_text().splitlines()
            if not any(line.startswith(key + "=") or line == "# " + key + " is not set"
                       for key in additions)]
    kept.extend(key + "=" + value if value != "n" else "# " + key + " is not set"
                for key, value in additions.items())
    base.write_text("\n".join(kept) + "\n")


def prepare(source, work, repo, cache, output, refresh=False, lab_config=None, lab_public_key=None):
    if (lab_config is None) != (lab_public_key is None):
        raise ValueError("Lab config and public key must be supplied together")
    lock = json.loads(LOCK.read_text())
    external = (repo / lock["external_tree"]).resolve(strict=True)
    external.relative_to(repo)
    if lab_config is None:
        return _prepare(source, work, repo, cache, output, refresh, external, None)
    from lab_network import render
    with tempfile.TemporaryDirectory(prefix="profile-input-", dir=work) as temporary:
        candidate = Path(temporary) / "external"
        before = tree_manifest(external)
        shutil.copytree(external, candidate)
        if tree_manifest(candidate) != before:
            raise ValueError("Windows profile changed while snapshotting")
        lab = render(candidate, lab_config, lab_public_key)
        return _prepare(source, work, repo, cache, output, refresh, candidate, lab)


def _prepare(source, work, repo, cache, output, refresh, external, lab):
    lock = json.loads(LOCK.read_text())
    if lock["schema_version"] != 1:
        raise ValueError("Unsupported SBK image lock")
    inputs = {"profile_lock": measure(LOCK), "files": tree_manifest(external),
              "profile_runner": measure(Path(__file__))}
    if lab is not None:
        inputs["lab"] = lab
    application_lock = json.loads((repo / "dependencies.lock.json").read_text())
    sqlite = next(x for x in lock["sources"] if x["package"] == "sqlite")
    if application_lock["dependencies"]["sqlite"]["sha256"] != sqlite["sha256"]:
        raise ValueError("Image and application SQLite locks differ")
    for item in lock["sources"]:
        if measure(cache / item["name"]) != {k: item[k] for k in ("bytes", "sha256")}:
            raise ValueError("Source cache mismatch: " + item["name"])
    stamp = work / ".sbk-profile.json"
    recipe = work / "sbk-recipe"
    pending = work / ".sbk-clean-targets.json"
    clean_targets = set(json.loads(pending.read_text())) if pending.exists() else set()
    if stamp.exists():
        previous = json.loads(stamp.read_text())
        if previous.get("lab") and lab is None:
            raise ValueError("Cannot remove lab inputs from prepared work; use fresh work")
        if previous != inputs:
            if not refresh:
                raise ValueError("Prepared SBK work has different inputs. Use a fresh prepare.")
            changed = {p for p in previous["files"].keys() | inputs["files"].keys()
                       if previous["files"].get(p) != inputs["files"].get(p)}
            timezone_refresh = False
            if lock["defconfig"] in changed:
                before = config_values(recipe / lock["defconfig"])
                after = config_values(external / lock["defconfig"])
                options = {k for k in before.keys() | after.keys() if before.get(k) != after.get(k)}
                directories = list((source / "buildroot/output/OK3562_Linux/build").glob("host-tzdata-*"))
                timezone_refresh = options == {"BR2_TARGET_TZ_ZONELIST"} and len(directories) == 1
                if timezone_refresh:
                    directory = directories[0]
                    directory.resolve().relative_to(source.resolve())
                    timezone_refresh = ((directory / ".stamp_configured").is_file() and
                                        not (directory / ".stamp_built").exists() and
                                        not any(directory.glob(".stamp_*_installed")))
            if previous["profile_lock"] != inputs["profile_lock"] or any(
                    (p.startswith("configs/") and not (p == lock["defconfig"] and timezone_refresh))
                    or p.endswith("kernel.fragment") for p in changed):
                raise ValueError("Changed toolchain/package/kernel configuration requires fresh work")
            if tree_manifest(recipe) != previous["files"]:
                raise ValueError("Staged profile was modified outside the Windows recipe")
            replacements = {}
            if timezone_refresh:
                name = lock["defconfig"]
                target = source / "buildroot/configs/OK3562_Linux_defconfig"
                if measure(target) != previous["files"][name]:
                    raise ValueError("Vendor defconfig was modified outside the Windows recipe")
                replacements[name] = target
                clean_targets.add("host-tzdata")
            for name in changed:
                if not name.startswith("vendor-patches/"):
                    continue
                path = Path(name)
                parser = path.name == "certdata2pem.py"
                package = "ca-certificates" if parser else path.stem
                if not parser and (package not in ("libopenssl", "sqlite", "strongswan", "cmake", "ca-certificates") or path.suffix not in (".mk", ".hash")):
                    raise ValueError("Unsupported recipe refresh: " + name)
                target = None if parser else source / "buildroot/package" / package / path.name
                if target is not None and measure(target) != previous["files"].get(name):
                    raise ValueError("Vendor recipe was modified outside the Windows recipe")
                build = source / "buildroot/output/OK3562_Linux/build"
                for directory in list(build.glob(package + "-*")) + list(build.glob("host-" + package + "-*")):
                    directory.resolve().relative_to(build.resolve())
                    if any(directory.glob(".stamp_*_installed")):
                        raise ValueError("Installed dependency requires a fresh output: " + package)
                    clean_targets.add(("host-" if directory.name.startswith("host-") else "") + package)
                if target is not None:
                    replacements[name] = target
            # Repair only uninstalled packages; installed ABI changes require new work.
            for name in sorted(changed):
                destination = recipe / name
                if name in inputs["files"]:
                    destination.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(external / name, destination)
                    if destination.suffix == ".sh":
                        destination.chmod(0o755)
                else:
                    destination.unlink()
            for name, target in replacements.items():
                shutil.copyfile(recipe / name, target)
            pending.write_text(json.dumps(sorted(clean_targets)) + "\n")
            history = work / "profile-history"
            history.mkdir(exist_ok=True)
            revision = hashlib.sha256(stamp.read_bytes()).hexdigest()
            (history / (revision + ".json")).write_text(json.dumps(previous, indent=2) + "\n")
            stamp.write_text(json.dumps(inputs, indent=2) + "\n")
    else:
        if (source / "buildroot/output/OK3562_Linux/.config").exists():
            raise ValueError("SBK requires a fresh BSP work directory, not the B1 build")
        # Validate every vendor file before modifying any of them.
        for name, digest in lock["vendor_baseline"].items():
            if measure(source / name)["sha256"] != digest:
                raise ValueError("Unexpected vendor baseline: " + name)
        patch_dir = source / "buildroot/package/libopenssl"
        patches = lock["disabled_openssl_1_1_patches"]
        if {p.name for p in patch_dir.glob("*.patch")} != set(patches):
            raise ValueError("Unexpected vendor OpenSSL patch set")
        for name, digest in patches.items():
            if measure(patch_dir / name)["sha256"] != digest:
                raise ValueError("Unexpected vendor OpenSSL patch: " + name)
        shutil.copytree(external, recipe)
        if tree_manifest(recipe) != inputs["files"]:
            raise ValueError("Windows profile changed while snapshotting")
        for p in recipe.rglob("*.sh"):
            p.chmod(0o755)
        replacements = recipe / "vendor-patches/sbk-edge-horus-r2"
        for name in ("libopenssl", "sqlite", "strongswan", "cmake", "ca-certificates"):
            for extension in ("mk", "hash"):
                shutil.copyfile(replacements / (name + "." + extension),
                                source / "buildroot/package" / name / (name + "." + extension))
        for name in patches:
            (patch_dir / name).rename(patch_dir / (name + ".sbk-disabled"))
        shutil.copyfile(recipe / lock["defconfig"],
                        source / "buildroot/configs/OK3562_Linux_defconfig")
        merge_config(source / "kernel/arch/arm64/configs/OK3562_Linux_defconfig",
                     recipe / "board/sbk-edge-horus/kernel.fragment")
        dts = source / "kernel/arch/arm64/boot/dts/rockchip/OK3562-C-Linux.dts"
        old = "root=PARTUUID=614e0000-0000 rw rootwait"
        if dts.read_text().count(old) != 1:
            raise ValueError("Unexpected R2 root boot arguments")
        dts.write_text(dts.read_text().replace(old, old.replace(" rw ", " ro ")))
        stamp.write_text(json.dumps(inputs, indent=2) + "\n")
    for item in lock["sources"]:
        archive = cache / item["name"]
        if measure(archive) != {k: item[k] for k in ("bytes", "sha256")}:
            raise ValueError("Source cache mismatch: " + str(archive))
        destination = source / "buildroot/dl" / item["package"] / item["name"]
        destination.parent.mkdir(parents=True, exist_ok=True)
        if not destination.exists():
            shutil.copyfile(archive, destination)
        elif measure(destination) != measure(archive):
            raise ValueError("Buildroot cache mismatch: " + str(destination))
    (output / "profile-inputs.json").write_text(json.dumps(inputs, indent=2) + "\n")
    sdk_config = source / "device/forlinx/.chips/ok3562/forlinx_sbk_edge_horus_linux_defconfig"
    shutil.copyfile(sdk_config.with_name("forlinx_ok3562_linux_defconfig"), sdk_config)
    merge_config(sdk_config, recipe / "board/sbk-edge-horus/sdk.fragment")
    allowed_clean = {"libopenssl", "host-libopenssl", "sqlite", "strongswan", "host-cmake", "ca-certificates", "host-tzdata"}
    if not clean_targets <= allowed_clean:
        raise ValueError("Invalid pending package cleanup")
    return {"lock": lock, "recipe": recipe, "inputs": inputs,
            "lab": lab,
            "environment": {"BR2_EXTERNAL": str(recipe)},
            "sdk_defconfig": sdk_config.stem, "clean_targets": sorted(clean_targets),
            "pending_cleanup": pending}


def make_command(source, *targets):
    return ["make", "-C", str(source / "buildroot"),
            "O=" + str(source / "buildroot/output/OK3562_Linux"), *targets]


def check_root_config(profile, path):
    cfg = config_values(path)
    if cfg.get("BR2_LEGACY") == "y":
        raise ValueError("Legacy Buildroot symbols must be removed before building")
    for key in profile["lock"]["required_rootfs"]:
        if cfg.get(key) != "y":
            raise ValueError("Missing required rootfs option: " + key)
    for key in profile["lock"]["forbidden_rootfs"]:
        if cfg.get(key) == "y":
            raise ValueError("Forbidden rootfs option: " + key)
    return cfg


def check_sdk_config(profile, source):
    actual = config_values(source / "output/.config")
    expected = config_values(profile["recipe"] / "board/sbk-edge-horus/sdk.fragment")
    for key, value in expected.items():
        if actual.get(key) != value:
            raise ValueError("SDK fragment not effective: " + key)


def package_info(profile, source, output, environment, log, filename, runner=subprocess.run):
    with (output / filename).open("w") as inventory:
        runner(make_command(source, "-s", "show-info"), stdout=inventory,
                       stderr=log, env=environment, check=True)
    packages = json.loads((output / filename).read_text())
    if "" in packages:
        raise ValueError("Package graph has an undefined dependency")
    for name in profile["lock"].get("forbidden_packages", []):
        if name in packages:
            raise ValueError("Forbidden package in graph: " + name)
    for entry in profile["lock"]["sources"]:
        key = "host-cmake" if entry["package"] == "cmake" else entry["package"]
        if packages.get(key, {}).get("version") != entry["version"]:
            raise ValueError("Package graph version mismatch: " + key)
    log.write(f"Package graph verified: {len(packages)} entries\n")


def finish(profile, source, output, environment, log, runner=subprocess.run, rootfs_only=False):
    build = source / "buildroot/output/OK3562_Linux"
    check_root_config(profile, build / ".config")
    busybox = config_values(build / "build/busybox-1.36.0/.config")
    for option in ("CONFIG_STAT", "CONFIG_FEATURE_STAT_FORMAT", "CONFIG_PASSWD", "CONFIG_MKPASSWD",
                   "CONFIG_GROUPS", "CONFIG_FLOCK", "CONFIG_TIMEOUT"):
        if busybox.get(option) != "y":
            raise ValueError("Missing boot/auth utility option: " + option)
    kernel = config_values(source / "kernel/.config")
    strong = next(item for item in profile["lock"]["sources"] if item["package"] == "strongswan")
    strong_config = build / "build" / ("strongswan-" + strong["version"]) / "config.h"
    if not re.search(r"^#\s*define\s+USE_IKEV2(?:\s|$)", strong_config.read_text(), re.MULTILINE):
        raise ValueError("strongSwan has no IKEv2 protocol support")
    for key, value in config_values(profile["recipe"] / "board/sbk-edge-horus/kernel.fragment").items():
        if kernel.get(key) != value:
            raise ValueError("Kernel fragment not effective: " + key)
    shutil.copyfile(build / ".config", output / "buildroot.config")
    shutil.copyfile(source / "kernel/.config", output / "kernel.config")
    release = build / "target/etc/sbk-edge/image-release.json"
    if json.loads(release.read_text()) != json.loads(environment["SBK_IMAGE_RELEASE"]):
        raise ValueError("Rootfs release identity does not match this build")
    shutil.copyfile(release, output / "image-release.json")
    package_info(profile, source, output, environment, log, "packages.json", runner)
    sdks = list((build / "images").glob("*_sdk-buildroot.tar.gz"))
    if not rootfs_only and len(sdks) != 1:
        raise ValueError("Missing or ambiguous application SDK")
    legal = build / "legal-info"
    licenses = source.parent / "sbk-legal-info.tar.gz"
    with tarfile.open(licenses, "w:gz") as archive:
        for name in ("manifest.csv", "host-manifest.csv", "licenses", "host-licenses", "README"):
            p = legal / name
            if p.exists():
                archive.add(p, arcname=name)
    configuration = source.parent / "sbk-configuration.tar.gz"
    with tarfile.open(configuration, "w:gz") as archive:
        archive.add(profile["recipe"], arcname="buildroot")
        archive.add(output / "recipe-source", arcname="tools")
        for name in ("profile-inputs.json", "buildroot.config", "kernel.config", "image-release.json"):
            archive.add(output / name, arcname="evidence/" + name)
        for name in ("kernel/arch/arm64/configs/OK3562_Linux_defconfig",
                     "kernel/arch/arm64/boot/dts/rockchip/OK3562-C-Linux.dts",
                     "device/forlinx/.chips/ok3562/forlinx_sbk_edge_horus_linux_defconfig"):
            archive.add(source / name, arcname="applied/" + name)
    report = {"profile": profile["lock"], "inputs": profile["inputs"],
              "application_integrated": False, "board_tested": False}
    (output / "sbk-profile.json").write_text(json.dumps(report, indent=2) + "\n")
    result = {"legal-info.tar.gz": licenses, "configuration.tar.gz": configuration}
    if not rootfs_only:
        result["application-sdk.tar.gz"] = sdks[0]
        result["rootfs.img"] = build / "images/rootfs.ext4"
    return result


def follow_logs(source, output, stop, positions):
    """Copy new Buildroot log bytes, switching from rootfs to recovery."""
    with (output / "buildroot-live.log").open("ab", buffering=0) as destination:
        while True:
            files = list((source / "output/sessions").glob("*/br-*.log"))
            files = [p for p in files if p.is_file() and not p.is_symlink()]
            for current in sorted(files, key=lambda p: p.stat().st_mtime_ns):
                offset = positions.get(current, 0)
                if current.stat().st_size < offset:
                    offset = 0
                with current.open("rb") as stream:
                    stream.seek(offset)
                    while block := stream.read(65536):
                        destination.write(block)
                    positions[current] = stream.tell()
            if stop.is_set():
                break
            stop.wait(1)


def start_log_follow(source, output):
    positions = {p: p.stat().st_size for p in (source / "output/sessions").glob("*/br-*.log")
                 if p.is_file() and not p.is_symlink()}
    stop = threading.Event()
    thread = threading.Thread(target=follow_logs, args=(source, output, stop, positions), daemon=True)
    thread.start()
    return stop, thread
