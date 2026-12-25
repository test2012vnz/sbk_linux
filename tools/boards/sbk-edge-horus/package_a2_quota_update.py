#!/usr/bin/env python3
"""Sign a Horus A2 quota/Web update using the exact verified r28 A2 as its base."""

import argparse
from configparser import ConfigParser
from pathlib import Path
import shutil
from types import SimpleNamespace

from build_bsp import measure
from horus_ota_bench_layout import CAPACITY, COMPACT_BUNDLE_BYTES, SECTOR, load_layout
from horus_ota_deployment import bundle_content
from horus_ota_factory import CONFIG, check_keyring_metadata, write_json
from prepare_wan_nb_cohort import (assert_arm64, check_signed_nft_metadata, install_file,
                                  read_json, replace_json, run, target_path)


BASE_SHA256 = "3ee45f3bc10c0838c6f2dfd918595646a35cf2d0cc2cb138fc1a544c8f58123d"
CA_SHA256 = "feb7ae965d5362b75506884cbb31ca66cdfff6f66a3e875c70597301cf649447"
BUILD_ID = "horus-r1-ota-compact-r29-iec104-web"
SOURCE_ID = "horus-r1-ota-compact-b1"
RELEASE_ID = "horus-r1-ota-compact-a2-r29"
CONNECTOR = "usr/bin/sbk-edge-connector"
INGRESS = "usr/libexec/sbk-edge/sbk-horus-web-ota.py"
WEB_PAGE = "usr/share/sbk-edge/horus-ota.html"


def extract(rauc, ca, image, destination):
    run([rauc, "-C", "keyring:check-purpose=codesign", "extract", "--keyring", ca, image, destination])


def readback_manifest(content, readback):
    expected, signed = ConfigParser(interpolation=None), ConfigParser(interpolation=None)
    for parser, directory in ((expected, content), (signed, readback)):
        with (directory / "manifest.raucm").open() as stream:
            parser.read_file(stream)
    for section in ("image.horus-boot", "image.rootfs"):
        payload = measure(content / expected[section]["filename"])
        expected[section]["sha256"] = payload["sha256"]
        expected[section]["size"] = str(payload["bytes"])
    if expected != signed:
        raise ValueError("RAUC readback manifest differs from the intended release")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("base", "connector", "ingress", "web-page", "rauc", "ca", "signer", "key", "output"):
        parser.add_argument("--" + name, type=Path, required=True)
    args = parser.parse_args()
    if measure(args.base)["sha256"] != BASE_SHA256 or measure(args.ca)["sha256"] != CA_SHA256:
        raise ValueError("Expected exact A2 r28 and its original lab CA")
    assert_arm64(args.connector)

    out = args.output.resolve()
    out.mkdir(mode=0o700)
    base = out / "base"
    pinned = out / "base.raucb"
    shutil.copyfile(args.base, pinned)
    pinned.chmod(0o600)
    if measure(pinned)["sha256"] != BASE_SHA256:
        raise ValueError("Base bundle changed while copying")
    extract(args.rauc, args.ca, pinned, base)
    release = read_json(base / "sbk-release.json")
    if release["build_id"] != "horus-r1-ota-compact-wan-physical-r28" or release["allowed_sources"] != [SOURCE_ID]:
        raise ValueError("Unexpected base release lineage")

    root = out / "root"
    run(["unsquashfs", "-processors", "2", "-d", root, base / "rootfs.img"], umask=0)
    config = root / CONFIG.lstrip("/")
    inventory_path = config / "component-inventory.json"
    if measure(inventory_path)["sha256"] != release["sbom_sha256"] or measure(config / "ca.pem")["sha256"] != CA_SHA256:
        raise ValueError("Base root inventory or CA does not match the signed release")
    inventory = read_json(inventory_path)
    for relative, expected in inventory.items():
        if measure(target_path(root, relative))["sha256"] != expected:
            raise ValueError(f"Base component changed at {relative}")

    for relative, source, mode in ((CONNECTOR, args.connector, 0o755), (INGRESS, args.ingress, 0o755),
                                    (WEB_PAGE, args.web_page, 0o644)):
        install_file(root, relative, source, mode)
        path = root / relative
        if relative != CONNECTOR:
            path.write_bytes(path.read_bytes().replace(b"\r\n", b"\n"))
        inventory[relative] = measure(path)["sha256"]
    replace_json(inventory_path, inventory)
    replace_json(config / "image-release.json", {"build_id": BUILD_ID, "release": "a2"})

    partitions, _ = load_layout(True)
    slot_bytes = partitions["rootfs"]["sectors"] * SECTOR
    boot = base / "boot.img"
    if boot.stat().st_size != partitions["boot"]["sectors"] * SECTOR:
        raise ValueError("Unexpected FIT size for compact slot A")
    image = out / "rootfs.squashfs"
    run(["mksquashfs", root, image, "-noappend", "-no-xattrs", "-all-root", "-comp", "xz",
         "-b", "1M", "-mkfs-time", "0", "-processors", "2", "-no-progress"])
    used = image.stat().st_size
    if used > slot_bytes:
        raise ValueError(f"Rootfs exceeds the allocated slot by {used - slot_bytes} bytes")
    with image.open("r+b") as stream:
        stream.truncate(slot_bytes)
    check_keyring_metadata(image)
    check_signed_nft_metadata(image)

    content = out / "content"
    bundle_content(SimpleNamespace(output=content, fit=boot, root=root, rootfs=image,
        platform=config / "platform.json", slot="A", release_id=RELEASE_ID, build_id=BUILD_ID,
        patch=3, source=[SOURCE_ID], wan_schema2=True))
    bundle = out / "A2.raucb"
    run([args.rauc, "bundle", "--cert", args.signer, "--key", args.key, content, bundle])
    bundle.chmod(0o600)
    if bundle.stat().st_size > COMPACT_BUNDLE_BYTES:
        raise ValueError("A2 exceeds the 50 MiB staging limit")
    readback = out / "readback"
    extract(args.rauc, args.ca, bundle, readback)
    for filename in ("boot.img", "rootfs.img", "sbk-release.json"):
        if measure(content / filename) != measure(readback / filename):
            raise ValueError(f"Signed payload readback differs for {filename}")
    readback_manifest(content, readback)
    write_json(out / "report.json", {"build_id": BUILD_ID, "release_id": RELEASE_ID, "fallback": SOURCE_ID,
        "base_sha256": BASE_SHA256, "ca_sha256": CA_SHA256, "disk_capacity_bytes": CAPACITY,
        "boot": measure(boot), "rootfs": measure(image), "rootfs_used_bytes": used, "rootfs_slot_bytes": slot_bytes,
        "manifest": measure(content / "sbk-release.json"), "bundle": measure(bundle),
        "changed_files": {path: inventory[path] for path in (CONNECTOR, INGRESS, WEB_PAGE)}})


if __name__ == "__main__":
    main()
