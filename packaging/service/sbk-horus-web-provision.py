#!/usr/bin/env python3
"""Commission a private HTTPS listener on the Horus management port."""

import argparse
import ipaddress
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


UID = 1104
OUTPUT = Path("/data/horus-web")
HARDWARE = Path("/etc/sbk-edge/horus-ota/hardware.json")


def copy_pem(source, destination):
    with source.open("rb") as stream:
        pem = stream.read(65537)
    if not 1 <= len(pem) <= 65536:
        raise ValueError("Tệp TLS vượt giới hạn")
    destination.write_bytes(pem)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--address", required=True, type=ipaddress.IPv4Address)
    parser.add_argument("--cert", required=True, type=Path)
    parser.add_argument("--key", required=True, type=Path)
    parser.add_argument("--admin", required=True)
    args = parser.parse_args()
    if os.geteuid() != 0 or not os.path.ismount("/data"):
        parser.error("Cần quyền root và phân vùng /data")
    if OUTPUT.exists() or OUTPUT.is_symlink():
        parser.error("Horus đã có cấu hình Web OTA")
    profile = json.loads(HARDWARE.read_bytes())
    lan, = (port for port in profile["ethernet_ports"] if port["id"] == "eth_lan" and port["required"])
    interface = lan["match"]["name"]
    address = str(args.address)
    os.umask(0o077)
    directory = Path(tempfile.mkdtemp(prefix=".horus-web-", dir=OUTPUT.parent))
    try:
        copy_pem(args.cert, directory / "tls.pem")
        copy_pem(args.key, directory / "tls.key")
        subprocess.run(["/usr/bin/python3", "-I", "-B", str(Path(__file__).with_name("provision-web-users.py")),
                        "--output", str(directory / "users.json"), "--account", args.admin + ":admin"], check=True)
        config = {"schema_version": 1, "listen_port": 443, "lan": {"address": address, "interface": interface},
                  "origin": f"https://{address}", "session_ttl_seconds": 900, "session_idle_seconds": 300,
                  "tls_cert_file": str(OUTPUT / "tls.pem"), "tls_key_file": str(OUTPUT / "tls.key"),
                  "auth_file": str(OUTPUT / "users.json"),
                  "ota_upload": {"socket": "/run/horus/web-ota/ingress.sock", "uid": 0}}
        (directory / "settings.json").write_text(json.dumps(config) + "\n")
        (directory / "tls.pem").chmod(0o644)
        for item in directory.iterdir():
            with item.open("rb") as stream:
                os.fchown(stream.fileno(), UID, UID)
                os.fsync(stream.fileno())
        fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fchown(fd, UID, UID)
            os.fsync(fd)
        finally:
            os.close(fd)
        directory.rename(OUTPUT)
        fd = os.open(OUTPUT.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
    finally:
        if directory.exists():
            shutil.rmtree(directory)
    print(config["origin"])


if __name__ == "__main__":
    main()
