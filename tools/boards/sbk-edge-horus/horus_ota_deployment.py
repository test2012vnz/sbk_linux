#!/usr/bin/env python3
"""Assemble the nonsecret Horus OTA bench deployment and factory userdata."""

import argparse
from pathlib import Path
import re
import shutil
import stat
import tempfile
import uuid

from build_bsp import measure
from build_linux61_ab import FS_FEATURES
from build_linux61_compact import CAPACITY, seal_package, verify_disk
from horus_ota_bench_layout import COMPACT_PARAMETER, DISK_MODEL_BYTES, FILES, PARAMETER, SECTOR, boot_policy, load_layout, run
from horus_ota_factory import (COMPATIBLE, COMPONENTS, CONFIG, check_keyring_metadata,
                               factory_lineage, unique_json, write_json)


REPO = Path(__file__).resolve().parents[3]
DATA = "/data/horus-ota"
RUN = "/run/horus/ota"
MANAGER = "/usr/bin/sbk-edge-manager-config-lab"
METER = "horus.ota-bench-meter"


def inputs(root):
    config = root / CONFIG.lstrip("/")
    config.mkdir(parents=True, exist_ok=True)
    fixture = config / "inputs"
    fixture.mkdir()
    hardware = REPO / "board_profiles/sbk-edge-horus/hardware.ota-bench.json"
    shutil.copyfile(hardware, config / "hardware.json")
    shutil.copyfile(hardware, fixture / "hardware.json")
    shutil.copyfile(hardware, fixture / "lab-2eth.hardware.json")
    write_json(fixture / "site.json", {"schema_version": 1, "site_id": None, "display_name": "Horus OTA bench", "description": ""})
    shutil.copyfile(REPO / "tests/fixtures/config/site/network-2eth.json", fixture / "network-2eth.json")
    write_json(config / "bindings.json", {"schema_version": 1, "rs485": []})
    write_json(config / "meter.json", {"schema_version": 3, "profile_id": METER, "profile_revision": 1,
        "variant": "horus-ota-bench-meter", "protocol": "modbus_tcp", "function": 4, "invalid": "none", "word_order": "msw_first",
        "blocks": [{"address": 4000, "count": 2, "points": [
            {"point": "ac.active_power.total", "instance": 0, "word_offset": 0, "format": "int32", "scale": 1.0}]}]})
    write_json(config / "polling-catalog.json", {"schema_version": 1, "profiles": [
        {"id": METER, "revision": 1, "path": f"{CONFIG}/meter.json"}]})
    write_json(config / "polling-factory.json", {"schema_version": 1, "poll_interval_ms": 500,
        "max_age_ms": 2500, "max_skew_ms": 1000, "tcp_endpoints": [{"id": "ota-bench-peer", "address": "127.0.0.1", "port": 15020}],
        "devices": [{"id": 1, "role": "pcc", "profile": {"id": METER, "revision": 1}, "transport": "tcp",
                     "endpoint": "ota-bench-peer", "unit": 1, "power_point": "ac.active_power.total", "inverted": False}]})
    write_json(config / "time-factory.json", {"schema_version": 1, "backend": "linux", "policy": {"trust_rtc": False}})


def configure(root, registry, sd_partuuid=None, mqtt_destinations=None):
    branch = factory_lineage(registry)
    identity = uuid.UUID(hex=registry["registry_id"])
    parts, _ = load_layout()
    config = root / CONFIG.lstrip("/")
    startup = config / "startup"
    startup.mkdir()
    ipc = f"{RUN}/ipc"
    vault = f"{DATA}/credentials"
    hardware = f"{CONFIG}/hardware.json"
    catalog = f"{CONFIG}/polling-catalog.json"
    manager_data = f"{DATA}/manager"
    manager_rpc = f"{ipc}/manager"
    runtime_rpc = f"{ipc}/runtime"
    time_store = {"schema_version": 1, "root": f"{manager_data}/time",
        "store_id": uuid.uuid5(identity, "time-store").hex, "config_epoch": uuid.uuid5(identity, "time-epoch").hex,
        "bootstrap": {"seed_file": f"{CONFIG}/time-factory.json", "operation_id": uuid.uuid5(identity, "time-enroll").hex,
                      "actor_id": uuid.uuid5(identity, "time-provisioner").hex, "trace_id": uuid.uuid5(identity, "time-trace").hex}}
    manager_startup = {"schema_version": 2, "health_reporting": True, "catalog_ipc": True,
        "endpoint": manager_rpc, "keys": f"{vault}/manager", "store": f"{manager_data}/legacy",
        "network": f"{CONFIG}/inputs/network-2eth.json", "fixtures": f"{CONFIG}/inputs", "catalog": catalog,
        "polling_store": f"{manager_data}/polling", "polling_factory": f"{CONFIG}/polling-factory.json", "time_store": time_store,
        "archive_catalog": {"connector_config": f"{CONFIG}/startup/connector.json"},
        "config_branches": {"uid": 1101, "gid": 1101, "legacy_branch_id": branch["branch_id"],
            "registry_root": f"{manager_data}/registry", "branches_root": f"{manager_data}/branches",
            "install_context_root": f"{RUN}/archive/install-context", "selection_root": f"{RUN}/archive/selection",
            "abandonment_root": f"{RUN}/archive/abandonment", "installed_trust": f"{CONFIG}/installed-trust.json", "boot_policy": boot_policy(parts)}}
    runtime_startup = {"schema_version": 1, "health_reporting": True, "hardware": hardware,
        "catalog": catalog, "bindings": f"{CONFIG}/bindings.json", "runtime_endpoint": runtime_rpc,
        "runtime_keys": f"{vault}/runtime", "manager_endpoint": manager_rpc, "manager_keys": f"{vault}/runtime-manager"}
    if sd_partuuid is not None:
        sd_id = str(uuid.UUID(sd_partuuid))
        if sd_id != sd_partuuid or uuid.UUID(sd_id).int == 0:
            raise ValueError("Expected the assigned data SD PARTUUID")
        history_socket = f"{ipc}/history/samples.sock"
        manager_startup["storage_media"] = {"socket": history_socket, "runtime_uid": 1102,
            "sd_data": {"mount": "/run/horus/sd", "device": f"/dev/disk/by-partuuid/{sd_id}"},
            "emmc_userdata": {"mount": "/data", "device": f"{RUN}/userdata-device"}}
        runtime_startup["history_socket"] = history_socket
        unit = root / "etc/systemd/system/run-horus-sd.mount"
        unit.parent.mkdir(parents=True, exist_ok=True)
        unit.write_text("[Unit]\nDescription=Horus SD data volume\n\n[Mount]\n"
                        f"What=/dev/disk/by-partuuid/{sd_id}\nWhere=/run/horus/sd\n"
                        "Type=ext4\nOptions=nosuid,nodev,noexec,noatime,errors=remount-ro\n"
                        "DirectoryMode=0555\nTimeoutSec=5\n", encoding="ascii")
        rule = root / "etc/udev/rules.d/88-sbk-horus-data-sd.rules"
        rule.parent.mkdir(parents=True, exist_ok=True)
        rule.write_text('SUBSYSTEM=="block", ENV{DEVTYPE}=="partition", ATTRS{type}=="SD", '
                        f'ENV{{ID_PART_ENTRY_UUID}}=="{sd_id}", TAG+="systemd", '
                        'ENV{SYSTEMD_WANTS}+="run-horus-sd.mount"\n', encoding="ascii")
    write_json(startup / "manager.json", manager_startup)
    write_json(startup / "runtime.json", runtime_startup)

    def connector_ipc(endpoint, directory):
        return {"endpoint_directory": endpoint, "secret_key_file": f"{vault}/{directory}/connector.secret",
                "public_key_file": f"{vault}/{directory}/connector.public", "server_key_file": f"{vault}/{directory}/server.public"}

    connector_startup = {"schema_version": 1, "health_reporting": True,
        "runtime_ipc": connector_ipc(runtime_rpc, "connector"), "time_ipc": connector_ipc(manager_rpc, "connector-manager"),
        "archive_catalog": {"hardware": hardware}, "iec104": {"address": "127.0.0.1", "lan_interface": "lo", "port": 12404,
            "common_address": 4660, "profile": "evn.2026-v1", "utc_offset_minutes": 420, "period_ms": 200, "max_clients": 2,
            "archive": {"path": f"{DATA}/archive/evn.db", "identity": list(uuid.uuid5(identity, "iec104-station").bytes),
                        "replay_address": "127.0.0.1", "max_records": 256, "max_db_pages": 128, "retention_ms": 864000000}}}
    if mqtt_destinations is not None:
        if sd_partuuid is None or not isinstance(mqtt_destinations, list) or not 1 <= len(mqtt_destinations) <= 4:
            raise ValueError("MQTT delivery requires an assigned SD and one to four destinations")
        fields = {"id", "host", "port", "topic", "client_id", "ca_file", "certificate_file", "key_file", "period_seconds"}
        for entry in mqtt_destinations:
            if not isinstance(entry, dict) or set(entry) != fields:
                raise ValueError("Invalid MQTT destination fields")
            for name in ("ca_file", "certificate_file", "key_file"):
                if not isinstance(entry[name], str) or not entry[name].startswith(f"{DATA}/mqtt/") or ".." in Path(entry[name]).parts:
                    raise ValueError("MQTT credentials must be provisioned on userdata")
        connector_startup["mqtt_delivery"] = {"sd_data": manager_startup["storage_media"]["sd_data"],
                                               "destinations": mqtt_destinations}
    write_json(startup / "connector.json", connector_startup)
    services = []
    for index, (component, program, options, groups) in enumerate((
        ("manager", MANAGER, ["run-config-cow"], []), ("runtime", "/usr/bin/sbk-edge-runtime-service", [], [1101]),
        ("connector", "/usr/bin/sbk-edge-connector", [], [1101, 1102]),
    )):
        command = [program, *options, f"{CONFIG}/startup/{component}.json"]
        if component == "connector":
            command.append("--horus-ota-loopback")
        uid = 1101 + index
        service = {"id": component, "command": command, "credentials": {"uid": uid, "gid": uid, "groups": groups},
                   "health": {"component": component, "timeout_ms": 3000}}
        if services:
            service["requires"] = [services[-1]["id"]]
        services.append(service)
    write_json(config / "supervisor.json", {"schema_version": 1, "status_file": f"{RUN}/supervisor/status.json",
        "services": services, "health": {"stable_ms": 500},
        "process_evidence": {"services": ["manager", "runtime", "connector"], "reader_gid": 1101}})
    write_json(config / "manager-update.json", {role: {"directory": manager_rpc, "secret_key": f"{vault}/{role}/client.secret",
        "public_key": f"{vault}/{role}/client.public", "server_key": f"{vault}/{role}/server.public"}
        for role in ("prepared", "source", "catalog")})


def protect_root(root):
    subtrees = (root / CONFIG.lstrip("/"), root / "usr/libexec/sbk-edge")
    ancestors = {root / name for name in ("etc", "etc/sbk-edge", "usr", "usr/bin", "usr/libexec")}
    files = {root / path for path in COMPONENTS.values()}
    for subtree in subtrees:
        # The overlay may have been extracted with a permissive host umask.
        for path in (subtree, *subtree.rglob("*")):
            if path.is_symlink() and not path.is_dir() and subtree.name == "sbk-edge" and path.name.startswith("lib"):
                continue
            info = path.lstat()
            if stat.S_ISDIR(info.st_mode):
                ancestors.add(path)
            elif stat.S_ISREG(info.st_mode):
                files.add(path)
            else:
                raise ValueError(f"Invalid protected overlay member: {path}")
    for path in ancestors:
        if not stat.S_ISDIR(path.lstat().st_mode):
            raise ValueError(f"Invalid protected directory: {path}")
        path.chmod(0o755)
    for path in files:
        info = path.lstat()
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError(f"Invalid protected file: {path}")
        path.chmod(stat.S_IMODE(info.st_mode) & ~0o022)


def install_web(root, web, runtime, updater):
    account_tool = REPO / "tools/provision-web-users.py"
    services = REPO / "packaging/service"
    units = REPO / "packaging/buildroot/board/horus-r1-ota-bench/overlay/etc/systemd/system"
    files = {
        "usr/bin/sbk-edge-horus-web": (web, 0o755),
        COMPONENTS["runtime"]: (runtime, 0o755),
        "usr/libexec/sbk-edge/sbk-edge-horus-root": (updater, 0o755),
        "usr/libexec/sbk-edge/sbk-edge-supervisor.py": (services / "sbk-edge-supervisor.py", 0o755),
        "usr/libexec/sbk-edge/sbk-horus-web-ota.py": (services / "sbk-horus-web-ota.py", 0o755),
        "usr/libexec/sbk-edge/sbk-horus-web-provision.py": (services / "sbk-horus-web-provision.py", 0o755),
        "usr/libexec/sbk-edge/provision-web-users.py": (account_tool, 0o755),
        "usr/share/sbk-edge/horus-ota.html": (REPO / "web_ui/horus-ota.html", 0o644),
    }
    for name in ("sbk-horus-web.service", "sbk-horus-web-ota.service"):
        files[f"etc/systemd/system/{name}"] = (units / name, 0o644)
    inventory_path = root / CONFIG.lstrip("/") / "component-inventory.json"
    inventory = unique_json(inventory_path.read_bytes())
    for path, digest in inventory.items():
        if measure(root / path)["sha256"] != digest:
            raise ValueError(f"Base component inventory differs at {path}")
    for relative, (origin, mode) in files.items():
        destination = root / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.parent.chmod(0o755)
        shutil.copyfile(origin, destination)
        destination.chmod(mode)
        inventory[relative] = measure(destination)["sha256"]
    hardware = unique_json((root / CONFIG.lstrip("/") / "hardware.json").read_bytes())
    lan, = (port for port in hardware["ethernet_ports"] if port["id"] == "eth_lan" and port["required"])
    interface = lan["match"]["name"]
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,15}", interface):
        raise ValueError("Invalid Horus management LAN interface")
    firewall = root / "etc/nftables.conf"
    anchor = "        ip protocol icmp accept\n"
    rules = firewall.read_text()
    if rules.count(anchor) != 1:
        raise ValueError("Expected the Horus base input chain")
    lan_web = f'        iifname "{interface}" ip protocol tcp tcp dport {{ 80, 443 }} accept\n'
    firewall.write_text(rules.replace(anchor, lan_web + anchor, 1))
    inventory["etc/nftables.conf"] = measure(firewall)["sha256"]
    wants = root / "etc/systemd/system/multi-user.target.wants"
    (wants / "sbk-horus-web.service").symlink_to("../sbk-horus-web.service")
    updated = inventory_path.with_suffix(".json.new")
    write_json(updated, inventory)
    updated.replace(inventory_path)


def userdata(tree, image, compact=False):
    board = tree / "horus-ota"
    manager = board / "manager"
    factory_lineage(unique_json((manager / "registry/registry.json").read_bytes()))
    if {p.name for p in tree.iterdir()} != {"horus-ota"} or {p.name for p in board.iterdir()} != {"archive", "manager"}:
        raise ValueError("Userdata factory layout includes unexpected content")
    if {p.name for p in manager.iterdir()} != {"legacy", "registry", "branches", "time", "polling"}:
        raise ValueError("Userdata Manager layout includes unexpected content")
    parts, _ = load_layout(compact)
    with image.open("xb") as output:
        output.truncate(parts["userdata"]["sectors"] * SECTOR)
    journal = ["-J", "size=4"] if compact else []
    run(["mke2fs", "-q", "-t", "ext4", "-b", "4096", "-O", FS_FEATURES, "-L", "userdata", *journal,
         "-E", "root_owner=0:0,lazy_itable_init=0,lazy_journal_init=0", "-d", tree, image])
    with tempfile.TemporaryDirectory(prefix="horus-userdata-") as directory:
        commands = []
        for path in (board, *sorted(board.rglob("*"))):
            relative = path.relative_to(tree)
            if path.is_symlink() or not (path.is_dir() or path.is_file()) or not re.fullmatch(r"[A-Za-z0-9_./-]+", relative.as_posix()):
                raise ValueError("Invalid userdata factory member")
            owner = 1101 if manager in (*path.parents, path) else (1103 if board / "archive" in (*path.parents, path) else 0)
            mode = "040755" if path == board else ("040700" if path.is_dir() else "0100600")
            for field, value in (("uid", owner), ("gid", owner), ("mode", mode)):
                commands.append(f"set_inode_field /{relative.as_posix()} {field} {value}")
        batch = Path(directory) / "debugfs.commands"
        batch.write_text("\n".join(commands) + "\n")
        run(["debugfs", "-w", "-f", batch, image])
        run(["e2fsck", "-fn", image])
        recovered = Path(directory) / "registry.json"
        run(["debugfs", "-R", f"dump /horus-ota/manager/registry/registry.json {recovered}", image])
        if measure(recovered) != measure(manager / "registry/registry.json"):
            raise ValueError("Userdata registry differs from factory input")


def platform_policy(path, libc, compact=False):
    if not re.fullmatch(r"glibc-[0-9]+\.[0-9]+", libc):
        raise ValueError("Expected the SDK glibc version observed on ARM64")
    policy = unique_json((REPO / "tests/fixtures/update/platform-deployment-v1.json").read_bytes())
    policy["platform"].update(compatible=COMPATIBLE, libc=libc, bootloader_profile="horus-r1-emmc-ab",
        layout_sha256=measure(COMPACT_PARAMETER if compact else PARAMETER)["sha256"])
    write_json(path, policy)


def bundle_content(args):
    args.output.mkdir()
    if not re.fullmatch(r"[a-z][a-z0-9.-]{0,60}", args.release_id) or not 0 <= args.patch <= 999:
        raise ValueError("Invalid bench release identity")
    product = unique_json((REPO / "tests/fixtures/update/release-storage-v1.json").read_bytes())
    product["platform"] = unique_json(args.platform.read_bytes())["platform"]
    product["release_id"] = args.release_id
    product["build_id"] = args.build_id
    product["release_version"]["patch"] = args.patch
    product["allowed_sources"] = args.source
    product["recovery"]["allowed_fallbacks"] = args.source
    for entry in product["components"]:
        entry["sha256"] = measure(args.root / COMPONENTS[entry["id"]])["sha256"]
    for owner in product["data_owners"]:
        if owner["id"] == "manager.site":
            owner["schema_id"] = "sbk.config.site"
        elif owner["id"] == "manager.polling":
            owner["schema_id"] = "sbk.polling"
    if args.wan_schema2:
        site_support = next(row for row in product["storage_support"]["owners"]
                            if row["owner"] == "manager.site" and row["component"] == "manager")
        network_support = next(row for row in site_support["formats"] if row["id"] == "sbk.config.network")
        network_support["read"]["max"] = 2
        network_support["write"]["max"] = 2
    # Bind the measured component inventory without bundling any credentials.
    inventory = args.root / CONFIG.lstrip("/") / "component-inventory.json"
    product["sbom_sha256"] = measure(inventory)["sha256"]
    manifest = args.output / "sbk-release.json"
    write_json(manifest, product)
    shutil.copyfile(args.fit, args.output / "boot.img")
    shutil.copyfile(args.rootfs, args.output / "rootfs.img")
    (args.output / "manifest.raucm").write_text(
        f"[update]\ncompatible={COMPATIBLE}\nversion=0.2.{args.patch}\n[bundle]\nformat=verity\n"
        "[image.horus-boot]\nfilename=boot.img\n[image.rootfs]\nfilename=rootfs.img\n"
        f"[meta.sbk-edge]\nrelease-manifest-sha256={measure(manifest)['sha256']}\ntarget-bootname={args.slot}\n")


def package(args):
    parts, ids = load_layout(args.compact)
    disk_bytes = CAPACITY if args.compact else DISK_MODEL_BYTES
    archive = args.volumes / FILES["ota_archive"]
    seed = unique_json(args.seed_report.read_bytes())
    if measure(archive) != seed["archive"] or set(seed["factory_archives"]) != {"A", "B"}:
        raise ValueError("RKFW requires the verified, seeded archive")
    args.output.mkdir()
    inputs_dir = args.output / "inputs"
    inputs_dir.mkdir()
    shutil.copyfile(COMPACT_PARAMETER if args.compact else PARAMETER, inputs_dir / "parameter.txt")
    for name in ("MiniLoaderAll.bin", "uboot.img", "env.img", "misc.img"):
        shutil.copyfile(args.baseline / name, inputs_dir / name)
    for volume in ("ota_stage", "ota_archive"):
        shutil.copyfile(args.volumes / FILES[volume], inputs_dir / FILES[volume])
    shutil.copyfile(args.userdata, inputs_dir / FILES["userdata"])
    if args.userdata.stat().st_size != parts["userdata"]["sectors"] * SECTOR:
        raise ValueError("Userdata image must match the selected layout capacity")
    for slot in ("boot", "rootfs", "boot_b", "rootfs_b"):
        source = args.baseline / FILES[slot] if slot.startswith("boot") else args.rootfs
        capacity = parts[slot]["sectors"] * SECTOR
        if source.stat().st_size > capacity:
            raise ValueError(f"Payload exceeds the Horus {slot} partition")
        with (inputs_dir / FILES[slot]).open("xb") as output, source.open("rb") as payload:
            shutil.copyfileobj(payload, output)
            output.truncate(capacity)

    def pack_tool(command, cwd=None):
        import subprocess
        subprocess.run(list(map(str, command)), check=True, timeout=120, cwd=cwd)

    pack_names = {("ENV" if name == "env" else name): filename for name, filename in FILES.items()}
    firmware, unpacked, payloads = seal_package(args.vendor, inputs_dir, args.output, pack_tool, pack_names, capacity=disk_bytes)
    for slot in ("rootfs", "rootfs_b"):
        check_keyring_metadata(unpacked / FILES[slot])
    verify_disk(parts, ids, unpacked, args.output / "emmc-model.img", pack_tool, FILES, capacity=disk_bytes)
    write_json(args.output / "package-check.json", {"image": measure(firmware), "payloads": payloads, "partitions": parts})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    modes.add_parser("inputs").add_argument("root", type=Path)
    deployment = modes.add_parser("configure")
    deployment.add_argument("root", type=Path)
    deployment.add_argument("registry", type=Path)
    deployment.add_argument("--storage-sd-partuuid")
    deployment.add_argument("--mqtt-destinations", type=Path)
    modes.add_parser("protect-root").add_argument("root", type=Path)
    web = modes.add_parser("install-web")
    for field in ("root", "web", "runtime", "updater"):
        web.add_argument(field, type=Path)
    image = modes.add_parser("userdata")
    image.add_argument("--compact", action="store_true")
    image.add_argument("tree", type=Path)
    image.add_argument("image", type=Path)
    platform = modes.add_parser("platform")
    platform.add_argument("--compact", action="store_true")
    platform.add_argument("output", type=Path)
    platform.add_argument("libc")
    bundle = modes.add_parser("bundle-content")
    for option in ("output", "fit", "root", "rootfs", "platform"):
        bundle.add_argument("--" + option, type=Path, required=True)
    bundle.add_argument("--slot", choices=("A", "B"), required=True)
    bundle.add_argument("--release-id", required=True)
    bundle.add_argument("--build-id", required=True)
    bundle.add_argument("--patch", type=int, required=True)
    bundle.add_argument("--source", action="append", required=True)
    bundle.add_argument("--wan-schema2", action="store_true",
                        help="declare network schema 2 for a Manager built with the managed Horus WAN entrypoint")
    sealed = modes.add_parser("package")
    sealed.add_argument("--compact", action="store_true")
    for option in ("output", "vendor", "baseline", "rootfs", "volumes", "userdata", "seed-report"):
        sealed.add_argument("--" + option, type=Path, required=True)
    args = parser.parse_args()
    if args.mode == "inputs":
        inputs(args.root)
    elif args.mode == "configure":
        destinations = unique_json(args.mqtt_destinations.read_bytes()) if args.mqtt_destinations else None
        configure(args.root, unique_json(args.registry.read_bytes()), args.storage_sd_partuuid, destinations)
    elif args.mode == "protect-root":
        protect_root(args.root)
    elif args.mode == "install-web":
        install_web(args.root, args.web, args.runtime, args.updater)
    elif args.mode == "userdata":
        userdata(args.tree, args.image, args.compact)
    elif args.mode == "platform":
        platform_policy(args.output, args.libc, args.compact)
    elif args.mode == "bundle-content":
        bundle_content(args)
    else:
        package(args)


if __name__ == "__main__":
    main()
