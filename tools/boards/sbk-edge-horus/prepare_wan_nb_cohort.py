#!/usr/bin/env python3
"""Stage and seal one Horus compact r22-derived WAN/NB bench set."""

import argparse
from pathlib import Path
import re
import shutil
import stat
import subprocess
from types import SimpleNamespace

from build_bsp import measure
from build_linux61_ab import BOOT_SLOTS, verify_fit_hashes
from build_linux61_compact import extract_fit, unpack_rkfw, write_boot_fit
from horus_ota_bench_layout import COMPACT_BUNDLE_BYTES, COMPACT_PARAMETER, load_layout, SECTOR
from horus_ota_deployment import bundle_content, package, userdata
from horus_ota_factory import CONFIG, check_keyring_metadata, factory_lineage, unique_json, write_json


HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
R22_SHA256 = "fd086032e6b3b9455e8f18c403d56de9a785fcea374f3a37386c502b1d49b807"
R27_SHA256 = "25ff76536c50a6652cf867c3811d233576509a192d683864d47d87aa1feca024"
R27_STAGE_SHA256 = "d3f1192d46d5269b30d22df357594d3c1469ee4762898aeb81d5b661e4ebfdb0"
LAUNCHER = "usr/libexec/sbk-edge/sbk-edge-supervisor.py"
COMPONENTS = {
    "sbk-edge-manager-config-lab": "usr/bin/sbk-edge-manager-config-lab",
    "sbk-edge-runtime-service": "usr/bin/sbk-edge-runtime-service",
    "sbk-edge-horus-web": "usr/bin/sbk-edge-horus-web",
    "sbk-edge-net-agent": "usr/bin/sbk-edge-net-agent",
    "dhcp-event": "usr/libexec/sbk-edge/dhcp-event",
}
DEPENDENCY_PATHS = (
    "usr/lib/",
    "usr/libexec/ipsec/",
    "etc/strongswan.d/",
    "etc/swanctl/",
)
DEPENDENCY_FILES = {
    "usr/libexec/sbk-edge/udhcpc",
    "usr/libexec/ipsec/charon",
    "usr/sbin/swanctl",
    "etc/strongswan.conf",
}
VT_ASSETS = (
    "usr/share/keymaps",
    "usr/share/consolefonts",
    "usr/share/kbd/keymaps",
    "usr/share/kbd/consolefonts",
)
NFT = "usr/sbin/nft"
NFT_LIBRARY = re.compile(r"usr/lib/lib(?:nftables|jansson)\.so(?:\.[0-9]+)*")
NFT_VERSION = "1.0.9"
KERNEL_FRAGMENT = COMPACT_PARAMETER.with_name("wan-kernel.fragment")
KERNEL_RELEASE = "6.1.118"
ROLES = (
    ("A0", "A", "boot.img", "factory", 0, "factory"),
    ("B0", "B", "boot_b.img", "factory", 0, "factory"),
    ("B1", "B", "boot_b.img", "b1", 1, "factory"),
    ("A2", "A", "boot.img", "a2", 2, "b1"),
)


def run(command, cwd=None, *, umask=-1):
    subprocess.run(list(map(str, command)), cwd=cwd, check=True, timeout=240, umask=umask)


def read_json(path):
    return unique_json(path.read_bytes())


def replace_json(path, value):
    replacement = path.with_suffix(path.suffix + ".new")
    write_json(replacement, value)
    replacement.chmod(stat.S_IMODE(path.stat().st_mode))
    replacement.replace(path)


def assert_arm64(path):
    with path.open("rb") as fd:
        header = fd.read(20)
    if header[:6] != b"\x7fELF\x02\x01" or header[18:20] != b"\xb7\x00":
        raise ValueError(f"Expected a little-endian ARM64 ELF at {path}")


def target_path(root, relative):
    target = root / relative
    if not target.parent.resolve().is_relative_to(root):
        raise ValueError(f"Path leaves the rootfs at {relative}")
    if target.is_symlink() and not target.resolve().is_relative_to(root):
        raise ValueError(f"Symlink leaves the rootfs at {relative}")
    return target


def install_file(root, relative, origin, mode):
    target = target_path(root, relative)
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.is_symlink():
        target.unlink()
    shutil.copyfile(origin, target)
    target.chmod(mode)


def install_dependencies(root, dependencies):
    members = {item.relative_to(dependencies).as_posix(): item
               for item in dependencies.rglob("*") if item.is_symlink() or not item.is_dir()}
    if not DEPENDENCY_FILES.issubset(members):
        raise ValueError("WAN dependencies must include udhcpc, charon, swanctl and strongswan.conf")
    for relative, origin in sorted(members.items()):
        if relative not in DEPENDENCY_FILES and not relative.startswith(DEPENDENCY_PATHS):
            raise ValueError(f"Unexpected WAN dependency {relative}")
        target = target_path(root, relative)
        if target.exists() or target.is_symlink():
            raise ValueError(f"WAN dependency would overwrite r22 file {relative}")
        if origin.is_symlink():
            link = origin.readlink()
            if link.is_absolute() or not origin.resolve(strict=True).is_relative_to(dependencies):
                raise ValueError(f"Unsafe WAN dependency link {relative}")
            target.parent.mkdir(parents=True, exist_ok=True)
            target.symlink_to(link)
        elif origin.is_file() and origin.suffix not in {".key", ".pem", ".p12"}:
            install_file(root, relative, origin, 0o755 if origin.stat().st_mode & 0o111 else 0o644)
        else:
            raise ValueError(f"Unexpected WAN dependency type {relative}")
    for relative in DEPENDENCY_FILES - {"etc/strongswan.conf"}:
        assert_arm64(root / relative)
    return members


def install_nft(root, overlay):
    entries = {item.relative_to(overlay).as_posix(): item
               for item in overlay.rglob("*") if item.is_symlink() or not item.is_dir()}
    if NFT not in entries or entries[NFT].is_symlink():
        raise ValueError("Expected a regular nft executable")
    for relative, origin in sorted(entries.items()):
        if relative != NFT and not NFT_LIBRARY.fullmatch(relative):
            raise ValueError(f"Unexpected nft overlay member {relative}")
        if origin.is_symlink():
            link = origin.readlink()
            if link.is_absolute() or len(link.parts) != 1 or origin.resolve(strict=True) not in entries.values():
                raise ValueError(f"Unexpected nft library link {relative}")
            target = target_path(root, relative)
            if target.exists() or target.is_symlink():
                target.unlink()
            target.symlink_to(link)
        elif origin.is_file():
            assert_arm64(origin)
            install_file(root, relative, origin, 0o755 if relative == NFT else 0o644)
        else:
            raise ValueError(f"Unexpected nft overlay member type {relative}")
    for directory in (root / "usr", root / "usr/sbin"):
        if not stat.S_ISDIR(directory.lstat().st_mode):
            raise ValueError(f"Expected a real nft ancestor directory at {directory}")
        directory.chmod(stat.S_IMODE(directory.stat().st_mode) & ~0o022)
    return entries


def check_signed_nft_metadata(image):
    entries = subprocess.check_output(
        ["unsquashfs", "-lln", "-strict-errors", "-no-wildcards", str(image), NFT], text=True, timeout=30)
    modes = {}
    for line in entries.splitlines():
        fields = line.split(maxsplit=5)
        if len(fields) == 6 and fields[5] in {"squashfs-root/usr", "squashfs-root/usr/sbin", f"squashfs-root/{NFT}"}:
            if fields[1] != "0/0" or fields[0][5] == "w" or fields[0][8] == "w":
                raise ValueError(f"nft protected path has insecure mode in {image}: {line}")
            modes[fields[5]] = fields[0]
    if len(modes) != 3 or modes[f"squashfs-root/{NFT}"] != "-rwxr-xr-x":
        raise ValueError(f"nft protected path does not contain root-owned 0755 ELF in {image}")


def stage_factory_userdata(factory, root, baseline, output):
    if {item.name for item in factory.iterdir()} != {"legacy", "registry"}:
        raise ValueError("Expected a clean Manager factory state with legacy and registry directories")
    if any(item.is_symlink() or not (item.is_dir() or item.is_file()) for item in factory.rglob("*")):
        raise ValueError("Manager factory state must consist of regular files and directories")
    registry_path = factory / "registry/registry.json"
    registry = read_json(registry_path)
    initial = factory_lineage(registry)
    network = factory / "legacy/generations" / initial["initial_version"]["generation_id"] / "network.json"
    document = read_json(network)
    if document.get("schema_version") != 2:
        raise ValueError("Factory WAN baseline must use network schema 2")

    tree = output / "userdata-tree"
    tree.mkdir()
    run(["debugfs", "-R", f"rdump /horus-ota {tree}", baseline])
    manager = tree / "horus-ota/manager"
    for name in ("legacy", "registry"):
        shutil.rmtree(manager / name)
        shutil.copytree(factory / name, manager / name)
    image = output / "userdata.img"
    userdata(tree, image, compact=True)
    shutil.copyfile(registry_path, output / "registry.json")
    startup = root / CONFIG.lstrip("/") / "startup/manager.json"
    settings = read_json(startup)
    settings["config_branches"]["legacy_branch_id"] = initial["branch_id"]
    replace_json(startup, settings)
    return {"network_sha256": measure(network)["sha256"], "userdata": measure(image),
            "registry": measure(output / "registry.json")}


def stage_target_kernel(kernel, kconfig, modules, root, inputs, vendor, output):
    requested = set(KERNEL_FRAGMENT.read_text().splitlines())
    if not requested.issubset(kconfig.read_text().splitlines()):
        raise ValueError("Horus kernel configuration is missing a WAN built-in")
    module_indexes = ("modules.builtin", "modules.builtin.modinfo", "modules.order")
    if not all(path.is_file() for path in (kernel, *(modules / name for name in module_indexes))):
        raise ValueError("Horus kernel and matching modules must be staged together")
    kbuild_modules = root / "usr/lib/modules" / KERNEL_RELEASE
    original_modules = {path.relative_to(kbuild_modules).as_posix() for path in kbuild_modules.rglob("*.ko")}
    if not original_modules or any(not name.startswith("kernel/") for name in original_modules):
        raise ValueError("Expected the existing Horus compact driver inventory")
    builtin = set((modules / "modules.builtin").read_text().splitlines())
    shutil.rmtree(kbuild_modules)
    kbuild_modules.mkdir()
    retained = original_modules - builtin
    for relative in sorted(retained):
        origin = modules / relative
        if not origin.is_file() or origin.is_symlink():
            raise ValueError(f"Missing rebuilt Horus module: {relative}")
        install_file(root, f"usr/lib/modules/{KERNEL_RELEASE}/{relative}", origin, 0o644)
    for name in ("modules.builtin", "modules.builtin.modinfo"):
        install_file(root, f"usr/lib/modules/{KERNEL_RELEASE}/{name}", modules / name, 0o644)
    ordered = (modules / "modules.order").read_text().splitlines()
    if retained - set(ordered):
        raise ValueError("Rebuilt Horus module order is missing a retained driver")
    order = kbuild_modules / "modules.order"
    order.write_text("".join(f"{name}\n" for name in ordered if name in retained))
    order.chmod(0o644)
    run(["depmod", "-b", root, KERNEL_RELEASE])

    partitions, identities = load_layout(True)
    fits = {}
    for slot, filename, root_partition in BOOT_SLOTS:
        work = output / f"fit-{slot.lower()}"
        work.mkdir()
        dtb, original_kernel, resource = (work / name for name in ("board.dtb", "old-kernel.lz4", "resource.img"))
        original = inputs / filename
        extract_fit(original, (dtb, original_kernel, resource), run)
        verify_fit_hashes(original, (dtb, original_kernel, resource))
        bootargs = subprocess.check_output(["fdtget", "-t", "s", dtb, "/chosen", "bootargs"],
                                           text=True, timeout=30).split()
        expected = {f"sbk.slot={slot}", "console=ttyFIQ0", f"root=PARTUUID={identities[root_partition]}"}
        if expected - set(bootargs) or measure(original_kernel) == measure(kernel):
            raise ValueError(f"Unexpected boot inputs for Horus slot {slot}")
        candidate = work / filename
        write_boot_fit(vendor, work, dtb, kernel, resource, candidate, run)
        verify_fit_hashes(candidate, (dtb, kernel, resource))
        partition = "boot" if slot == "A" else "boot_b"
        capacity = partitions[partition]["sectors"] * SECTOR
        size = candidate.stat().st_size
        if size > capacity:
            raise ValueError(f"FIT {slot} exceeds its partition by {size - capacity} bytes")
        with candidate.open("r+b") as stream:
            stream.truncate(capacity)
        candidate.replace(original)
        fits[filename] = {"fit_bytes": size, "capacity_bytes": capacity, "padded": measure(original)}
    return {"compressed": measure(kernel), "config": measure(kconfig), "fits": fits,
            "modules": len(retained), "now_builtin": sorted(original_modules & builtin)}


def stage(args):
    baseline = args.baseline.resolve(strict=True)
    if measure(baseline)["sha256"] != R22_SHA256:
        raise ValueError("Expected the published NB02 r22 update.img")
    output = args.output.resolve()
    output.mkdir(mode=0o700)
    extracted = output / "baseline"
    extracted.mkdir()
    outer, inputs = unpack_rkfw(args.vendor.resolve(strict=True), baseline, extracted, run)
    shutil.copyfile(outer / "boot.bin", inputs / "MiniLoaderAll.bin")
    root = output / "root"
    # Unsquashfs applies the caller's mask to regular files when run as non-root.
    run(["unsquashfs", "-processors", "2", "-d", root, inputs / "rootfs.img"], umask=0)
    config = root / CONFIG.lstrip("/")
    inventory_path = config / "component-inventory.json"
    inventory = read_json(inventory_path)
    for relative, digest in inventory.items():
        if measure(target_path(root, relative))["sha256"] != digest:
            raise ValueError(f"r22 inventory mismatch at {relative}")

    for name, relative in COMPONENTS.items():
        origin = args.components / name
        if name != "dhcp-event":
            assert_arm64(origin)
        elif not origin.read_bytes().startswith(b"#!"):
            raise ValueError("Expected the installed DHCP event hook")
        install_file(root, relative, origin, 0o755)
    launcher = LAUNCHER
    install_file(root, launcher, REPO / "packaging/service/sbk-edge-supervisor.py", 0o755)
    launcher_path = root / launcher
    launcher_path.write_bytes(launcher_path.read_bytes().replace(b"\r\n", b"\n"))
    root_owner = "usr/libexec/sbk-edge/sbk-edge-horus-root"
    if args.root_owner:
        assert_arm64(args.root_owner)
        install_file(root, root_owner, args.root_owner, 0o755)
    dependencies = install_dependencies(root, args.dependencies.resolve(strict=True))
    nft = {}
    nft_version = None
    if args.nft_overlay:
        nft = install_nft(root, args.nft_overlay.resolve(strict=True))
        executable = root / NFT
        if (measure(executable)["sha256"] != args.nft_sha256
                or b"\0" + NFT_VERSION.encode("ascii") + b"\0" not in executable.read_bytes()):
            raise ValueError(f"Expected the verified Horus nft {NFT_VERSION} executable")
        nft_version = NFT_VERSION
    if args.trim_vt_assets:
        for relative in VT_ASSETS:
            path = target_path(root, relative)
            if path.is_dir() and not path.is_symlink():
                shutil.rmtree(path)
                inventory = {key: value for key, value in inventory.items()
                             if not key.startswith(relative + "/")}
        console = target_path(root, "etc/systemd/system/systemd-vconsole-setup.service")
        if console.exists() or console.is_symlink():
            raise ValueError("Unexpected vconsole override in the r22 baseline")
        console.symlink_to("/dev/null")

    trust_path = config / "installed-trust.json"
    trust = read_json(trust_path)
    install_file(root, f"{CONFIG.lstrip('/')}/ca.pem", args.ca, 0o600)
    trust["verifier"]["keyring"]["sha256"] = measure(config / "ca.pem")["sha256"]
    replace_json(trust_path, trust)
    touched = set(COMPONENTS.values()) | set(dependencies) | set(nft) | {launcher}
    if args.root_owner:
        touched.add(root_owner)
    touched.update(f"{CONFIG.lstrip('/')}/{name}" for name in ("ca.pem", "installed-trust.json"))
    factory = None
    if args.factory_state:
        factory = stage_factory_userdata(args.factory_state.resolve(strict=True), root, inputs / "userdata.img", output)
        touched.add(f"{CONFIG.lstrip('/')}/startup/manager.json")
    else:
        registry = output / "registry.json"
        run(["debugfs", "-R", f"dump /horus-ota/manager/registry/registry.json {registry}", inputs / "userdata.img"])
        factory_lineage(read_json(registry))
    kernel = None
    if args.target_kernel:
        kernel = stage_target_kernel(args.target_kernel.resolve(strict=True), args.target_kconfig.resolve(strict=True),
                                     args.target_modules.resolve(strict=True), root, inputs,
                                     args.vendor.resolve(strict=True), output)
    for relative in sorted(touched):
        inventory[relative] = measure(target_path(root, relative))["sha256"]
    replace_json(inventory_path, inventory)

    slot_capacity, sizes = measure_slot_images(output, root, args.build_id, bool(nft))
    write_json(output / "stage-report.json", {
        "build_id": args.build_id, "baseline_sha256": R22_SHA256, "slot_bytes": slot_capacity,
        "rootfs": sizes, "inventory_sha256": measure(inventory_path)["sha256"],
        "ca_sha256": measure(config / "ca.pem")["sha256"], "trim_vt_assets": args.trim_vt_assets,
        "factory_wan": factory,
        "nft_sha256": inventory[NFT] if nft else None,
        "nft_version": nft_version,
        "target_kernel": kernel,
        "root_owner_sha256": inventory.get(root_owner),
    })


def measure_slot_images(output, root, build_id, check_nft):
    partitions, _ = load_layout(True)
    slot_capacity = partitions["rootfs"]["sectors"] * SECTOR
    config = root / CONFIG.lstrip("/")
    sizes = {}
    for release in ("factory", "b1", "a2"):
        replace_json(config / "image-release.json", {"build_id": build_id, "release": release})
        image = output / f"{release}.squashfs"
        run(["mksquashfs", root, image, "-noappend", "-no-xattrs", "-all-root", "-comp", "xz",
             "-b", "1M", "-mkfs-time", "0", "-processors", "2", "-no-progress"])
        size = image.stat().st_size
        print(f"{release} rootfs_bytes={size} slot_bytes={slot_capacity}", flush=True)
        if size > slot_capacity:
            raise ValueError(f"{release} rootfs exceeds slot by {size - slot_capacity} bytes")
        with image.open("r+b") as stream:
            stream.truncate(slot_capacity)
        check_keyring_metadata(image)
        if check_nft:
            check_signed_nft_metadata(image)
        sizes[release] = {"squashfs_bytes": size, "padded": measure(image)}
    return slot_capacity, sizes


def refresh(args):
    baseline = args.baseline.resolve(strict=True)
    if measure(baseline)["sha256"] != R27_SHA256 or measure(args.baseline_report)["sha256"] != R27_STAGE_SHA256:
        raise ValueError("Expected the published r27 update.img and its stage report")
    report = read_json(args.baseline_report)
    output = args.output.resolve()
    output.mkdir(mode=0o700)
    extracted = output / "baseline"
    extracted.mkdir()
    outer, inputs = unpack_rkfw(args.vendor.resolve(strict=True), baseline, extracted, run)
    shutil.copyfile(outer / "boot.bin", inputs / "MiniLoaderAll.bin")
    fits = report["target_kernel"]["fits"]
    if any(measure(inputs / name) != row["padded"] for name, row in fits.items()):
        raise ValueError("Baseline r27 boot FITs differ from the stage report")
    if measure(inputs / "rootfs.img") != report["rootfs"]["factory"]["padded"]:
        raise ValueError("Baseline r27 rootfs differs from the stage report")
    userdata = output / "userdata.img"
    registry = output / "registry.json"
    shutil.copyfile(inputs / "userdata.img", userdata)
    run(["debugfs", "-R", f"dump /horus-ota/manager/registry/registry.json {registry}", userdata])
    if measure(userdata) != report["factory_wan"]["userdata"] or measure(registry) != report["factory_wan"]["registry"]:
        raise ValueError("Baseline r27 userdata or registry differs from the stage report")

    root = output / "root"
    run(["unsquashfs", "-processors", "2", "-d", root, inputs / "rootfs.img"], umask=0)
    config = root / CONFIG.lstrip("/")
    inventory_path = config / "component-inventory.json"
    if measure(inventory_path)["sha256"] != report["inventory_sha256"]:
        raise ValueError("Baseline r27 inventory differs from the stage report")
    inventory = read_json(inventory_path)
    for relative, expected in inventory.items():
        if measure(target_path(root, relative))["sha256"] != expected:
            raise ValueError(f"Baseline r27 inventory mismatch at {relative}")
    assert_arm64(args.net_agent)
    relative = COMPONENTS["sbk-edge-net-agent"]
    install_file(root, relative, args.net_agent, 0o755)
    install_file(root, LAUNCHER, REPO / "packaging/service/sbk-edge-supervisor.py", 0o755)
    launcher = root / LAUNCHER
    launcher.write_bytes(launcher.read_bytes().replace(b"\r\n", b"\n"))
    for name in (relative, LAUNCHER):
        inventory[name] = measure(root / name)["sha256"]
    replace_json(inventory_path, inventory)
    slot_capacity, sizes = measure_slot_images(output, root, args.build_id, True)
    report.update(build_id=args.build_id, reused_r27_sha256=R27_SHA256, rootfs=sizes, slot_bytes=slot_capacity,
                  inventory_sha256=measure(inventory_path)["sha256"],
                  refreshed_components={name: inventory[name] for name in (relative, LAUNCHER)})
    write_json(output / "stage-report.json", report)


def seal(args):
    work = args.staging.resolve(strict=True)
    report = read_json(work / "stage-report.json")
    root = work / "root"
    config = root / CONFIG.lstrip("/")
    inputs = work / "baseline/unpacked"
    if report["baseline_sha256"] != R22_SHA256 or measure(args.ca)["sha256"] != report["ca_sha256"]:
        raise ValueError("Stage baseline or CA differs from the signing inputs")
    factory = report.get("factory_wan")
    if not factory or any(measure(work / file) != factory[key]
                          for file, key in (("userdata.img", "userdata"), ("registry.json", "registry"))):
        raise ValueError("Signing requires the measured factory WAN schema 2 userdata and registry")
    inventory_path = config / "component-inventory.json"
    if measure(inventory_path)["sha256"] != report["inventory_sha256"]:
        raise ValueError("Component inventory changed after sizing")
    inventory = read_json(inventory_path)
    if (not report.get("nft_sha256") or inventory.get(NFT) != report["nft_sha256"]
            or report.get("nft_version") != NFT_VERSION):
        raise ValueError("Signing requires a measured nft overlay with JSON support")
    for relative, expected in inventory.items():
        if measure(target_path(root, relative))["sha256"] != expected:
            raise ValueError(f"Component changed after sizing at {relative}")
    for name, sizes in report["rootfs"].items():
        if measure(work / f"{name}.squashfs") != sizes["padded"]:
            raise ValueError(f"{name} image changed after sizing")
        check_signed_nft_metadata(work / f"{name}.squashfs")
    kernel = report.get("target_kernel")
    if not kernel or set(kernel["fits"]) != {row[1] for row in BOOT_SLOTS} or any(
        measure(inputs / name) != entry["padded"] for name, entry in kernel["fits"].items()
    ):
        raise ValueError("WAN signing requires both measured Horus FITs with the target kernel")
    for role, slot, fit, release, patch, source in ROLES:
        content = work / f"content-{role}"
        bundle_content(SimpleNamespace(
            output=content, fit=inputs / fit, root=root, rootfs=work / f"{release}.squashfs",
            platform=config / "platform.json", slot=slot, release_id=f"horus-r1-ota-compact-{release}",
            build_id=report["build_id"], patch=patch, source=[f"horus-r1-ota-compact-{source}"],
            wan_schema2=True,
        ))
        bundle = work / f"{role}.raucb"
        run([args.rauc, "bundle", "--cert", args.signer, "--key", args.key, content, bundle])
        bundle.chmod(0o600)
        if bundle.stat().st_size > COMPACT_BUNDLE_BYTES:
            raise ValueError(f"Signed bundle {role} exceeds the compact OTA limit")

    volumes = work / "volumes"
    seed_report = work / "seed.json"
    run(["python3", "-B", HERE / "horus_ota_bench_layout.py", "--compact", volumes])
    with seed_report.open("xb") as result:
        subprocess.run(list(map(str, (
            "python3", "-B", HERE / "horus_ota_factory.py", "seed", "--compact",
            "--volumes", volumes, "--reader", args.reader, "--registry", work / "registry.json",
            "--keyring", args.ca, "--platform", config / "platform.json",
            "--slot-a", work / "A0.raucb", inputs / "boot.img", work / "factory.squashfs",
            "--slot-b", work / "B0.raucb", inputs / "boot_b.img", work / "factory.squashfs",
        ))), stdout=result, check=True, timeout=240)
    package(SimpleNamespace(
        compact=True, output=work / "package", vendor=args.vendor, baseline=inputs,
        rootfs=work / "factory.squashfs", volumes=volumes, userdata=work / "userdata.img",
        seed_report=seed_report,
    ))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    verbs = parser.add_subparsers(dest="verb", required=True)
    prepare = verbs.add_parser("stage", help="assemble and measure without signing")
    for name in ("baseline", "vendor", "components", "dependencies", "ca", "output"):
        prepare.add_argument(f"--{name}", type=Path, required=True)
    prepare.add_argument("--build-id", required=True)
    prepare.add_argument("--root-owner", type=Path, help="Rebuilt ARM64 Root owner for both slots")
    prepare.add_argument("--factory-state", type=Path, help="Manager state prepared by the Horus WAN factory tool")
    prepare.add_argument("--nft-overlay", type=Path, help="Horus ARM64 nft with JSON and its runtime libraries")
    prepare.add_argument("--nft-sha256", help="SHA-256 of the nft executable verified in the ARM64 guest")
    for name in ("target-kernel", "target-kconfig", "target-modules"):
        prepare.add_argument(f"--{name}", type=Path)
    prepare.add_argument("--trim-vt-assets", action="store_true")
    refresh_stage = verbs.add_parser("refresh-r27", help="refresh net-agent and launcher on the published r27 base")
    for name in ("baseline", "baseline-report", "vendor", "net-agent", "output"):
        refresh_stage.add_argument(f"--{name}", type=Path, required=True)
    refresh_stage.add_argument("--build-id", required=True)
    sign = verbs.add_parser("seal", help="sign and package the measured staging tree")
    for name in ("staging", "vendor", "rauc", "reader", "ca", "signer", "key"):
        sign.add_argument(f"--{name}", type=Path, required=True)
    args = parser.parse_args()
    if args.verb == "stage" and (bool(args.nft_overlay) != bool(args.nft_sha256)
                                  or args.nft_sha256 and not re.fullmatch(r"[0-9a-f]{64}", args.nft_sha256)):
        parser.error("--nft-overlay requires --nft-sha256 with a lower-case SHA-256")
    if args.verb == "stage" and len({bool(args.target_kernel), bool(args.target_kconfig), bool(args.target_modules)}) != 1:
        parser.error("Specify --target-kernel, --target-kconfig and --target-modules together")
    {"stage": stage, "refresh-r27": refresh, "seal": seal}[args.verb](args)


if __name__ == "__main__":
    main()
