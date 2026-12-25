"""Provision the Horus WAN bench launcher in an already isolated network namespace."""

import argparse
import ipaddress
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import uuid


OTA = Path("/etc/sbk-edge/horus-ota")
ARCHIVE = Path("/run/horus/ota/archive")
JOURNAL = Path("/data/horus-wan-bench")
MANAGER, RUNTIME, WEB, AGENT = 1101, 1102, 1104, 1105
PROGRAMS = Path("/usr/bin")


def directory(path, uid, mode):
    path.mkdir(mode=mode)
    os.chown(path, uid, uid, follow_symlinks=False)
    path.chmod(mode)
    return path


def copy(source, destination, uid, gid, mode):
    with source.open("rb") as stream:
        data = stream.read(65537)
    if not 1 <= len(data) <= 65536:
        raise ValueError(f"Unexpected input size for {destination.name}")
    with destination.open("xb") as stream:
        stream.write(data)
        os.fchown(stream.fileno(), uid, gid)
        os.fchmod(stream.fileno(), mode)
    return str(destination)


def write_json(path, value, uid, gid, mode):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(value, stream)
        stream.write("\n")
        os.fchown(stream.fileno(), uid, gid)
        os.fchmod(stream.fileno(), mode)
    return str(path)


def netns(pid):
    value = Path(f"/proc/{pid}/ns/net").stat()
    return value.st_dev, value.st_ino


def provision(args):
    device, inode = netns("self")
    if (os.geteuid() != 0 or (device, inode) == netns(1) or
            netns(args.vici_pid) != (device, inode) or not ARCHIVE.is_mount() or not Path("/data").is_mount()):
        raise ValueError("Expected root with verified mounts and isolated Horus WAN namespaces")
    if args.physical:
        if args.upstream_pid is not None or args.upstream_index is not None:
            raise ValueError("Physical Ethernet cannot use a veth peer")
    elif (args.upstream_pid is None or args.upstream_pid <= 1 or args.upstream_index is None or args.upstream_index <= 1 or
          len({(device, inode), netns(1), netns(args.upstream_pid)}) != 3):
        raise ValueError("The veth fixture requires a peer in a separate network namespace")
    if (not re.fullmatch("[0-9a-f]{32}", args.branch_id) or not int(args.branch_id, 16) or
            not re.fullmatch("[0-9a-f]{32}", args.tag) or not int(args.tag, 16) or
            not re.fullmatch("[0-9a-f]{64}", args.factory_network_sha256) or not int(args.factory_network_sha256, 16)):
        raise ValueError("Invalid Horus bench identity or baseline digest")
    if args.output.parent != Path("/run") or not args.output.name.startswith("horus-wan-"):
        raise ValueError("Output must be a new Horus bench directory in /run")
    protected = json.loads((OTA / "startup/manager.json").read_bytes())
    branches = protected["config_branches"]
    if branches["boot_policy"]["backend"] != "horus-emmc-misc-v1" or (branches["uid"], branches["gid"]) != (MANAGER, MANAGER):
        raise ValueError("Unexpected Horus Manager startup contract")
    hardware = OTA / "hardware.json"
    profile = json.loads(hardware.read_bytes())
    lan, = (port for port in profile["ethernet_ports"] if port["id"] == "eth_lan" and port["required"])
    interface = lan["match"]["name"]
    if args.physical:
        wan, = (port for port in profile["ethernet_ports"] if port["id"] == "eth_wan" and port["required"])
        link_settings = {"physical_roles": {"wan": wan["id"], "lan": lan["id"]}}
    else:
        link_settings = {"upstream_pid": args.upstream_pid, "upstream_index": args.upstream_index}
    archive_uuid = str(uuid.UUID(args.archive_uuid))
    archive_stat = ARCHIVE.stat()
    partition_sys = Path(f"/sys/dev/block/{os.major(archive_stat.st_dev)}:{os.minor(archive_stat.st_dev)}").resolve(strict=True)
    if (partition_sys.parent / "device/type").read_text().strip() != "MMC":
        raise ValueError("Archive must be mounted from the Horus eMMC")
    archive_partition = {field: int((partition_sys / name).read_text()) for field, name in
                         (("number", "partition"), ("start_sector", "start"), ("sectors", "size"))}
    journal_created = False
    branch_created = False
    journal_branch = JOURNAL / args.branch_id
    directory(args.output, 0, 0o755)
    try:
        if not JOURNAL.exists():
            directory(JOURNAL, 0, 0o755)
            journal_created = True
        info = JOURNAL.lstat()
        if JOURNAL.is_symlink() or not JOURNAL.is_dir() or (info.st_uid, info.st_gid, info.st_mode & 0o7777) != (0, 0, 0o755):
            raise ValueError("Unsafe Horus WAN journal root")
        if not journal_branch.exists():
            directory(journal_branch, MANAGER, 0o700)
            branch_created = True
        branch_info = journal_branch.lstat()
        if (journal_branch.is_symlink() or not journal_branch.is_dir() or
                (branch_info.st_uid, branch_info.st_gid, branch_info.st_mode & 0o7777) != (MANAGER, MANAGER, 0o700)):
            raise ValueError("Unsafe Horus WAN branch journal")
        output = args.output
        directories = {name: directory(output / name, uid, 0o700) for name, uid in
                       (("web", WEB), ("owner", MANAGER), ("runtime", RUNTIME), ("net-agent", AGENT), ("status", 0))}
        manager_rpc = directory(output / "manager-ipc", MANAGER, 0o750)
        runtime_rpc = directory(output / "runtime-ipc", RUNTIME, 0o750)
        resolver = directory(output / "resolver", AGENT, 0o700)
        directory(directories["web"] / "work", WEB, 0o700)
        with tempfile.TemporaryDirectory(prefix="keys-", dir=output) as temp:
            keys = Path(temp)
            subprocess.run([PROGRAMS / "sbk-edge-manager-config-lab", "horus-curve-keys", keys],
                           stdout=subprocess.DEVNULL, check=True, timeout=15)

            def key(scope, source):
                uid = {"web": WEB, "owner": MANAGER, "runtime": RUNTIME, "net-agent": AGENT}[scope]
                return copy(keys / source, directories[scope] / source, uid, uid, 0o600)

            def client(scope, peer, server, endpoint, server_pin=None):
                return {"endpoint_directory": str(endpoint), "secret_key_file": key(scope, peer + ".secret"),
                        "public_key_file": key(scope, peer + ".public"),
                        "server_key_file": server_pin or key(scope, server + ".public")}

            reader = client("web", "observer", "manager", manager_rpc)
            writer = client("web", "prepared", "manager", manager_rpc, reader["server_key_file"])
            # Store separate public pins for the independent Web IPC roles.
            writer["server_key_file"] = copy(keys / "manager.public", directories["web"] / "writer-manager.public", WEB, WEB, 0o600)
            agent_client = client("net-agent", "network", "manager", manager_rpc)
            runtime_client = client("web", "monitor", "runtime", runtime_rpc)
            owner_ipc = {"endpoint_directory": str(manager_rpc), "secret_key_file": key("owner", "manager.secret"),
                         "peers": {"network_read": key("owner", "observer.public"), "wan_write": key("owner", "prepared.public"),
                                   "network_owner": key("owner", "network.public")}}
            runtime_ipc = {"schema_version": 1, "resource_profile": "low_memory_256_mib", "endpoint_directory": str(runtime_rpc),
                           "secret_key_file": key("runtime", "runtime.secret"), "manager_public_key_file": key("runtime", "monitor.public")}
        runtime_config = write_json(directories["runtime"] / "ipc.json", runtime_ipc, RUNTIME, RUNTIME, 0o600)
        owner_config = write_json(output / "owner.json", {"schema_version": 1, "hardware_config": str(hardware),
            "store": protected["store"], "config_branches": branches, "ipc": owner_ipc, "wan_journal_root": str(JOURNAL),
            "factory_wan_baseline_sha256": args.factory_network_sha256,
            "root_wan_archive": {"partition": archive_partition, "mount": str(ARCHIVE), "uuid": archive_uuid}}, 0, 0, 0o600)
        agent_config = write_json(output / "agent.json", {"ipc": agent_client}, 0, AGENT, 0o640)
        web = directories["web"]
        web_config = write_json(web / "settings.json", {"schema_version": 1, "listen_port": 443,
            "lan": {"address": str(args.lan), "interface": interface}, "origin": f"https://{args.lan}",
            "session_ttl_seconds": 300, "session_idle_seconds": 120,
            "tls_cert_file": copy(args.tls_cert, web / "tls.pem", WEB, WEB, 0o644),
            "tls_key_file": copy(args.tls_key, web / "tls.key", WEB, WEB, 0o600),
            "auth_file": copy(args.users, web / "users.json", WEB, WEB, 0o600), "network_read": reader, "wan_write": writer,
            "runtime": dict(runtime_client, resource_profile="low_memory_256_mib", capabilities_source="linux_observer")},
            WEB, WEB, 0o600)

        def service(name, executable, uid, arguments, **privileges):
            return {"id": name, "command": [str(PROGRAMS / executable), *arguments],
                    "credentials": {"uid": uid, "gid": uid, **privileges}}

        record = {"schema_version": 2, "horus_wan_bundle": True, "status_file": str(directories["status"] / "services.json"),
                  "boot_network_guard": {"device": device, "inode": inode},
                  "wan_backend": {"tag": args.tag, **link_settings,
                      "resolver_directory": str(resolver), "dhcp_client": "/usr/libexec/sbk-edge/udhcpc",
                      "vici": {"pid": args.vici_pid, "socket": str(args.vici_socket), "interface_id": args.interface_id,
                          "certificate": copy(args.ipsec_cert, output / "ipsec.crt", 0, 0, 0o644),
                          "authority": copy(args.ipsec_ca, output / "ipsec-ca.crt", 0, 0, 0o644),
                          "credential_ref": args.credential_ref, "trust_ref": args.trust_ref}},
                  "services": [
                      service("runtime", "sbk-edge-runtime-service", RUNTIME, ["--horus-wan-ports", str(hardware), runtime_config]),
                      service("manager-web", "sbk-edge-horus-web", WEB, ["--config", web_config],
                              groups=[RUNTIME, MANAGER], capabilities=["net_bind_service"]),
                      service("manager-config", "sbk-edge-manager-config-lab", MANAGER, ["--config", owner_config]),
                      service("net-agent", "sbk-edge-net-agent", AGENT, ["--config", agent_config],
                              groups=[MANAGER], capabilities=["net_admin", "net_raw", "net_bind_service"]),
                  ]}
        print(write_json(output / "supervisor.json", record, 0, 0, 0o600))
    except Exception:
        shutil.rmtree(args.output)
        if branch_created:
            journal_branch.rmdir()
        if journal_created:
            JOURNAL.rmdir()
        raise


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    for label in ("output", "vici-socket", "tls-cert", "tls-key", "users", "ipsec-cert", "ipsec-ca"):
        parser.add_argument("--" + label, type=Path, required=True)
    for label in ("branch-id", "factory-network-sha256", "tag", "archive-uuid", "credential-ref", "trust-ref"):
        parser.add_argument("--" + label, required=True)
    parser.add_argument("--physical", action="store_true", help="use the verified Horus RJ45 bindings")
    for label in ("upstream-pid", "upstream-index"):
        parser.add_argument("--" + label, type=int)
    for label in ("vici-pid", "interface-id"):
        parser.add_argument("--" + label, type=int, required=True)
    parser.add_argument("--lan", type=ipaddress.IPv4Address, required=True)
    provision(parser.parse_args())
