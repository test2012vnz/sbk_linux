"""Compile explicit lab inputs. No private key is accepted or exported."""
import base64
import hashlib
import ipaddress
import json
from pathlib import Path
import re
import struct
import uuid


def unique_object(pairs):
    value = {}
    for name, item in pairs:
        if name in value:
            raise ValueError("Duplicate lab JSON field")
        value[name] = item
    return value


def public_key(text):
    fields = text.strip().split()
    if len(fields) not in (2, 3) or fields[0] != "ssh-ed25519":
        raise ValueError("Lab access requires one OpenSSH Ed25519 public key")
    try:
        wire = base64.b64decode(fields[1], validate=True)
    except ValueError as error:
        raise ValueError("Invalid public key encoding") from error
    expected = struct.pack(">I", 11) + b"ssh-ed25519" + struct.pack(">I", 32)
    if len(wire) != 51 or not wire.startswith(expected):
        raise ValueError("Invalid Ed25519 public key wire format")
    return fields[0] + " " + fields[1], hashlib.sha256(wire).hexdigest()


def validate(config):
    if not isinstance(config, dict) or set(config) != {"schema_version", "mode", "management_cidr", "ports"}:
        raise ValueError("Unknown or missing lab network input field")
    if type(config["schema_version"]) is not int or config["schema_version"] != 1 or config["mode"] != "lab-dhcp":
        raise ValueError("Unsupported lab network schema/mode")
    try:
        network = ipaddress.IPv4Network(config["management_cidr"], strict=True)
    except (ValueError, TypeError) as error:
        raise ValueError("Invalid management IPv4 CIDR") from error
    private = [ipaddress.IPv4Network(s) for s in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")]
    if not 16 <= network.prefixlen <= 30 or not any(network.subnet_of(n) for n in private):
        raise ValueError("Management CIDR must be an RFC1918 /16 through /30")
    ports = config["ports"]
    if not isinstance(ports, list) or not 1 <= len(ports) <= 8:
        raise ValueError("Lab port list must contain 1 through 8 entries")
    ids, interfaces, metrics = set(), set(), set()
    for port in ports:
        if not isinstance(port, dict) or set(port) != {"id", "interface", "route_metric"}:
            raise ValueError("Invalid port fields")
        name, interface, metric = port["id"], port["interface"], port["route_metric"]
        if not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_-]{0,31}", name):
            raise ValueError("Invalid logical port ID")
        if not isinstance(interface, str) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_.-]{0,14}", interface) or interface == "lo":
            raise ValueError("Invalid lab interface selector")
        if type(metric) is not int or not 1 <= metric <= 65535:
            raise ValueError("Invalid route metric")
        if name in ids or interface in interfaces or metric in metrics:
            raise ValueError("Duplicate lab ID/interface/route metric")
        ids.add(name); interfaces.add(interface); metrics.add(metric)
    return network


def render(external, config_path, key_path):
    config_path, key_path = Path(config_path), Path(key_path)
    with config_path.open("rb") as stream:
        config_data = stream.read(16385)
    with key_path.open("rb") as stream:
        key_data = stream.read(4097)
    if len(config_data) > 16384 or len(key_data) > 4096:
        raise ValueError("Lab input exceeds size bound")
    config = json.loads(config_data, object_pairs_hook=unique_object)
    network = validate(config)
    key, key_hash = public_key(key_data.decode())
    canonical = json.dumps(config, sort_keys=True, separators=(",", ":")).encode()
    policy_hash = hashlib.sha256(canonical).hexdigest()
    overlay = external / "board/sbk-edge-horus/overlay"
    directory = overlay / "usr/share/sbk-edge/lab-network"
    directory.mkdir(parents=True, exist_ok=True)
    lines = ["VERSION|1", "POLICY|" + policy_hash, "CLIENT|" + key_hash,
             f"MANAGEMENT|{network}|{int(network.network_address)+1}|{int(network.broadcast_address)-1}"]
    for port in config["ports"]:
        name, interface, metric = port["id"], port["interface"], port["route_metric"]
        identity = str(uuid.uuid5(uuid.NAMESPACE_URL, "sbk-edge/lab-network/" + name))
        filename = name + ".nmconnection"
        lines.append(f"PORT|{name}|{interface}|{identity}|{metric}|{filename}")
        (directory / filename).write_text(
            "[connection]\n" + f"id=SBK lab {name}\nuuid={identity}\ntype=ethernet\n"
            f"interface-name={interface}\nautoconnect=true\nautoconnect-priority=-100\n"
            "autoconnect-retries=3\n[ethernet]\ncloned-mac-address=preserve\n[ipv4]\nmethod=auto\nmay-fail=false\n"
            f"route-metric={metric}\ndns-priority={metric}\ndhcp-timeout=30\n"
            "[ipv6]\nmethod=disabled\n")
    policy = overlay / "etc/sbk-edge/lab-network.policy"
    policy.parent.mkdir(parents=True, exist_ok=True)
    policy.write_text("\n".join(lines) + "\n")
    (directory / "authorized_key").write_text(f'from="{network}",restrict,pty {key} sbk-lab\n')
    firewall = overlay / "etc/nftables.conf"
    marker = "        # SBK_LAB_INPUT_RULES"
    original = firewall.read_text()
    if original.count(marker) != 1:
        raise ValueError("Lab firewall insertion marker missing or ambiguous")
    selectors = ", ".join('"' + p["interface"] + '"' for p in config["ports"])
    rules = f"        iifname {{ {selectors} }} udp sport 67 udp dport 68 accept\n"
    rules += f"        iifname {{ {selectors} }} ip saddr {network} tcp dport 22 accept"
    firewall.write_text(original.replace(marker, rules))
    snapshot = {"config": config, "client_public_key": key, "client_key_sha256": key_hash,
                "policy_sha256": policy_hash}
    (external / "board/sbk-edge-horus/lab-inputs.json").write_text(json.dumps(snapshot, indent=2) + "\n")
    return {"policy_sha256": policy_hash, "client_key_sha256": key_hash,
            "management_cidr": str(network)}
