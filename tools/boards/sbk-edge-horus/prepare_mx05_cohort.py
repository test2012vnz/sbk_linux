#!/usr/bin/env python3
"""Stage the opt-in Horus compact MX05 image before offline LAB signing."""

import argparse
from pathlib import Path
import shutil

from build_bsp import measure
from build_linux61_compact import unpack_rkfw
from horus_ota_factory import CONFIG, write_json
from prepare_wan_nb_cohort import (
    REPO, assert_arm64, install_file, measure_slot_images, read_json, replace_json, run, target_path,
)


R28 = "c0e7b2bc275ca47b7b0a904653294c838ddfeb1792bbd8293a2cc2851911f992"
R28_REPORT = "78dd4d2f958d5de66b0be2b70dc8c3c0d3c2acfede10e5e0d9973fe787aaf7e4"
BUILD = "horus-r1-ota-compact-mx05-vmware"
PROGRAMS = ("sbk-edge-horus-web", "sbk-edge-manager-config", "sbk-edge-runtime-service")
SYSTEMD = "etc/systemd/system"


def install_mx05_group(root):
    relative = "etc/group"
    path = target_path(root, relative)
    content = path.read_text(encoding="ascii")
    passwd = target_path(root, "usr/share/sbk-edge/passwd-template").read_text(encoding="ascii")
    rows = [row.split(":") for row in (content + "\n" + passwd).splitlines()]
    if any(row[0] == "sbk-mx05" or (len(row) > 2 and row[2] == "1105") for row in rows):
        raise ValueError("MX05 identity already assigned")
    path.write_text(content.rstrip("\n") + "\nsbk-mx05:x:1105:\n", encoding="ascii")
    return relative


def stage(baseline, baseline_report, vendor, components, output, vmware_meter_port=None):
    if measure(baseline)["sha256"] != R28 or measure(baseline_report)["sha256"] != R28_REPORT:
        raise ValueError("MX05 requires the published compact r28 factory and its report")
    report = read_json(baseline_report)
    output = output.resolve()
    output.mkdir(mode=0o700)
    extracted = output / "baseline"
    extracted.mkdir()
    outer, inputs = unpack_rkfw(vendor.resolve(strict=True), baseline.resolve(strict=True), extracted, run)
    if inputs != extracted / "unpacked":
        raise ValueError("Unexpected RKFW payload directory")
    shutil.copyfile(outer / "boot.bin", inputs / "MiniLoaderAll.bin")
    for name, row in report["target_kernel"]["fits"].items():
        if measure(inputs / name) != row["padded"]:
            raise ValueError("MX05 boot FIT differs from factory r28")
    if measure(inputs / "rootfs.img") != report["rootfs"]["factory"]["padded"]:
        raise ValueError("MX05 rootfs differs from factory r28")
    userdata = output / "userdata.img"
    registry = output / "registry.json"
    shutil.copyfile(inputs / "userdata.img", userdata)
    run(["debugfs", "-R", f"dump /horus-ota/manager/registry/registry.json {registry}", userdata])
    for kind, item in (("userdata", userdata), ("registry", registry)):
        if measure(item) != report["factory_wan"][kind]:
            raise ValueError(f"MX05 factory {kind} differs from r28")

    root = output / "root"
    run(["unsquashfs", "-processors", "2", "-d", root, inputs / "rootfs.img"], umask=0)
    profile = root / CONFIG.lstrip("/")
    inventory_path = profile / "component-inventory.json"
    if measure(inventory_path)["sha256"] != report["inventory_sha256"]:
        raise ValueError("MX05 factory inventory differs from r28")
    inventory = read_json(inventory_path)
    for relative, digest in inventory.items():
        if measure(target_path(root, relative))["sha256"] != digest:
            raise ValueError(f"Factory inventory mismatch at {relative}")
    touched = [install_mx05_group(root)]
    for name in PROGRAMS:
        origin = components / name
        assert_arm64(origin)
        relative = f"usr/bin/{name}"
        install_file(root, relative, origin, 0o755)
        touched.append(relative)

    units = REPO / "packaging/buildroot/board/horus-r1-ota-bench/overlay" / SYSTEMD
    guard = "sbk-horus-mx05-guard.py"
    service = "sbk-horus-mx05.service"
    drop_in = "sbk-horus-web.service.d/20-mx05.conf"
    for relative, origin, mode in (
        (f"usr/libexec/sbk-edge/{guard}", REPO / "packaging/service" / guard, 0o755),
        (f"{SYSTEMD}/{service}", units / service, 0o644),
        (f"{SYSTEMD}/{drop_in}", units / drop_in, 0o644),
    ):
        path = root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        install_file(root, relative, origin, mode)
        path.write_bytes(path.read_bytes().replace(b"\r\n", b"\n"))
        touched.append(relative)
    (root / SYSTEMD / "multi-user.target.wants" / service).symlink_to(f"../{service}")

    runtime_settings = profile / "startup/runtime.json"
    settings = read_json(runtime_settings)
    settings["mx05_telemetry_peer"] = True
    replace_json(runtime_settings, settings)
    touched.append(runtime_settings.relative_to(root).as_posix())
    if vmware_meter_port is not None:
        if not 1024 <= vmware_meter_port <= 65535:
            raise ValueError("Invalid VMware Modbus fixture port")
        polling_path = profile / "polling-factory.json"
        polling = read_json(polling_path)
        endpoint, = polling["tcp_endpoints"]
        device, = polling["devices"]
        endpoint.update(address="10.0.3.2", port=vmware_meter_port)
        # Preserve the PCC sample that gates OTA health. MX05 reads the PV
        # production sample through the same Runtime and Modbus transport.
        polling["devices"].append({**device, "id": 2, "role": "pv", "unit": 2})
        replace_json(polling_path, polling)
        touched.append(polling_path.relative_to(root).as_posix())
    for relative in touched:
        inventory[relative] = measure(target_path(root, relative))["sha256"]
    replace_json(inventory_path, inventory)
    slot_bytes, sizes = measure_slot_images(output, root, BUILD, True)
    report.update(build_id=BUILD, mx05_base_image_sha256=R28, rootfs=sizes, slot_bytes=slot_bytes,
                  inventory_sha256=measure(inventory_path)["sha256"],
                  mx05_components={relative: inventory[relative] for relative in sorted(touched)},
                  vmware_meter_port=vmware_meter_port)
    write_json(output / "stage-report.json", report)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("baseline", "baseline-report", "vendor", "components", "output"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--vmware-meter-port", type=int, help="Stage isolated Modbus input for the VMware cohort")
    args = parser.parse_args()
    stage(args.baseline, args.baseline_report, args.vendor, args.components, args.output, args.vmware_meter_port)
