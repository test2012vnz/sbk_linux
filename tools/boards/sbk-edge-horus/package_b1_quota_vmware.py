#!/usr/bin/env python3
"""Prepare signed B1 r27 LAB bundles with the IEC104 quota fix for VMware."""

import argparse
from configparser import ConfigParser
from pathlib import Path
import shutil
import subprocess

from build_bsp import measure
from horus_ota_bench_layout import CAPACITY, COMPACT_BUNDLE_BYTES, SECTOR, load_layout
from horus_ota_factory import CONFIG, check_keyring_metadata, write_json
from package_a2_quota_update import CA_SHA256, CONNECTOR, RELEASE_ID, SOURCE_ID, extract, readback_manifest
from prepare_wan_nb_cohort import assert_arm64, check_signed_nft_metadata, install_file, read_json, replace_json, run, target_path


B1_SHA256 = "1655be17c789f193b77e7c0a4dfbe7027f0e5819dba61b2f245c206c0503e008"
A2_R29_SHA256 = "1e2875dbfeb8fc89829bcac0c4526302b66bae6bdad81894d76077c0a93bab09"
CONNECTOR_SHA256 = "5127df552c22c2c23b1d84531804db1fb59973d0808820bc8d1d653c0f0bda8b"
BUILD_ID = "horus-r1-ota-compact-r27-iec104-quota-vmware"
ROLLBACK_BUILD_ID = "horus-r1-ota-compact-r27-quota-r29-rollback-lab"
ROLLBACK_RELEASE_ID = "horus-r1-ota-compact-b1-r29-rollback-lab"


def unpack(rauc, ca, bundle, root):
    extract(rauc, ca, bundle, root)
    return read_json(root / "sbk-release.json")


def connector_from(source, output):
    path = output / "sbk-edge-connector"
    with path.open("xb") as stream:
        subprocess.run(["unsquashfs", "-cat", source / "rootfs.img", CONNECTOR], stdout=stream,
                       check=True, timeout=45)
    if measure(path)["sha256"] != CONNECTOR_SHA256:
        raise ValueError("Connector differs from the checked quota build")
    assert_arm64(path)
    return path


def bind_rollback(manifest, confirmed):
    """Bind the signed B payload to a new operation sourced from confirmed A2."""
    if (confirmed["release_id"] != RELEASE_ID or manifest["security_version"] != confirmed["security_version"]
            or any(manifest[key] != confirmed[key] for key in ("platform", "hardware", "data_owners", "storage_support"))):
        raise ValueError("The B payload cannot preserve the confirmed release security and data contracts")
    installed_components = {entry["id"]: entry for entry in manifest["components"]}
    confirmed_components = {entry["id"]: entry for entry in confirmed["components"]}
    for component in ("manager", "runtime", "update-agent"):
        if installed_components[component]["sha256"] != confirmed_components[component]["sha256"]:
            raise ValueError(f"The B payload must retain the confirmed {component}")
    manifest["release_id"] = ROLLBACK_RELEASE_ID
    manifest["build_id"] = ROLLBACK_BUILD_ID
    manifest["release_version"] = dict(confirmed["release_version"])
    manifest["release_version"]["patch"] += 1
    manifest["allowed_sources"] = [RELEASE_ID]
    manifest["recovery"] = {"mode": "compatible_fallback", "allowed_fallbacks": [RELEASE_ID]}


def build(args):
    for path, expected in ((args.base, B1_SHA256), (args.quota_bundle, A2_R29_SHA256), (args.ca, CA_SHA256)):
        if measure(path)["sha256"] != expected:
            raise ValueError(f"Unexpected LAB input {path.name}")
    out = args.output.resolve()
    out.mkdir(mode=0o700)
    base, donor, root = (out / name for name in ("base", "donor", "root"))
    manifest = unpack(args.rauc, args.ca, args.base, base)
    quota = unpack(args.rauc, args.ca, args.quota_bundle, donor)
    if (manifest["release_id"] != SOURCE_ID or manifest["build_id"] != "horus-r1-ota-compact-wan-nb-vmware-r27" or
            next(row for row in quota["components"] if row["id"] == "connector")["sha256"] != CONNECTOR_SHA256):
        raise ValueError("Unexpected source or quota component manifest")
    if args.from_confirmed_r29:
        bind_rollback(manifest, quota)
    else:
        manifest["build_id"] = BUILD_ID
    connector = connector_from(donor, out)
    run(["unsquashfs", "-processors", "2", "-d", root, base / "rootfs.img"], umask=0)
    config = root / CONFIG.lstrip("/")
    inventory_path = config / "component-inventory.json"
    if measure(inventory_path)["sha256"] != manifest["sbom_sha256"] or measure(config / "ca.pem")["sha256"] != CA_SHA256:
        raise ValueError("Unexpected B1 inventory or trust root")
    inventory = read_json(inventory_path)
    if any(measure(target_path(root, relative))["sha256"] != digest for relative, digest in inventory.items()):
        raise ValueError("Base B1 component inventory is inconsistent")
    if (config / "image-release.json").relative_to(root).as_posix() in inventory:
        raise ValueError("Image release marker unexpectedly belongs to component inventory")
    install_file(root, CONNECTOR, connector, 0o755)
    inventory[CONNECTOR] = CONNECTOR_SHA256
    replace_json(inventory_path, inventory)
    marker = read_json(config / "image-release.json")
    marker["build_id"] = manifest["build_id"]
    replace_json(config / "image-release.json", marker)

    content = out / "content"
    content.mkdir()
    boot, image = content / "boot.img", content / "rootfs.img"
    shutil.copyfile(base / "boot.img", boot)
    partitions, _ = load_layout(True)
    slot_bytes = partitions["rootfs_b"]["sectors"] * SECTOR
    if boot.stat().st_size != partitions["boot_b"]["sectors"] * SECTOR:
        raise ValueError("Unexpected FIT size for slot B")
    run(["mksquashfs", root, image, "-noappend", "-no-xattrs", "-all-root", "-comp", "xz",
         "-b", "1M", "-mkfs-time", "0", "-processors", "2", "-no-progress"])
    used = image.stat().st_size
    if used > slot_bytes:
        raise ValueError("Patched B1 rootfs exceeds the compact slot")
    with image.open("r+b") as stream:
        stream.truncate(slot_bytes)
    check_keyring_metadata(image)
    check_signed_nft_metadata(image)

    manifest["sbom_sha256"] = measure(inventory_path)["sha256"]
    next(row for row in manifest["components"] if row["id"] == "connector")["sha256"] = CONNECTOR_SHA256
    write_json(content / "sbk-release.json", manifest)
    rauc = ConfigParser(interpolation=None)
    with (base / "manifest.raucm").open() as stream:
        rauc.read_file(stream)
    if rauc["meta.sbk-edge"]["target-bootname"] != "B":
        raise ValueError("Expected RAUC target slot B")
    if set(rauc.sections()) != {"update", "bundle", "image.horus-boot", "image.rootfs", "meta.sbk-edge"}:
        raise ValueError("Unexpected RAUC manifest sections")
    if (rauc["bundle"]["format"] != "verity" or rauc["image.horus-boot"]["filename"] != "boot.img" or
            rauc["image.rootfs"]["filename"] != "rootfs.img"):
        raise ValueError("Unexpected RAUC format or payload names")
    version = rauc["update"]["version"]
    if args.from_confirmed_r29:
        version = ".".join(str(manifest["release_version"][part]) for part in ("major", "minor", "patch"))
    manifest_sha = measure(content / "sbk-release.json")["sha256"]
    (content / "manifest.raucm").write_text(
        f"[update]\ncompatible={rauc['update']['compatible']}\nversion={version}\n"
        "[bundle]\nformat=verity\n[image.horus-boot]\nfilename=boot.img\n[image.rootfs]\nfilename=rootfs.img\n"
        f"[meta.sbk-edge]\nrelease-manifest-sha256={manifest_sha}\ntarget-bootname=B\n")
    bundle = out / "B1.raucb"
    run([args.rauc, "bundle", "--cert", args.signer, "--key", args.key, content, bundle])
    bundle.chmod(0o600)
    if bundle.stat().st_size > COMPACT_BUNDLE_BYTES:
        raise ValueError("B1 exceeds the 50 MiB staging limit")
    readback = out / "readback"
    extract(args.rauc, args.ca, bundle, readback)
    for filename in ("boot.img", "rootfs.img", "sbk-release.json"):
        if measure(content / filename) != measure(readback / filename):
            raise ValueError(f"Signed readback differs for {filename}")
    readback_manifest(content, readback)
    write_json(out / "report.json", {"build_id": manifest["build_id"], "release_id": manifest["release_id"],
        "allowed_sources": manifest["allowed_sources"], "allowed_fallbacks": manifest["recovery"]["allowed_fallbacks"],
        "release_version": manifest["release_version"], "security_version": manifest["security_version"], "base_sha256": B1_SHA256,
        "donor_sha256": A2_R29_SHA256, "ca_sha256": CA_SHA256, "disk_capacity_bytes": CAPACITY,
        "connector_sha256": CONNECTOR_SHA256, "boot": measure(boot), "rootfs": measure(image),
        "rootfs_used_bytes": used, "rootfs_slot_bytes": slot_bytes, "manifest": measure(content / "sbk-release.json"),
        "bundle": measure(bundle)})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "quota-bundle", "rauc", "ca", "signer", "key", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--from-confirmed-r29", action="store_true",
                        help="Build a distinct signed LAB job targeting B, with A2 r29 as source and fallback")
    build(parser.parse_args())
