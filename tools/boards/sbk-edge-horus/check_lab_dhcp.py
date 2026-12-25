#!/usr/bin/env python3
"""Packet contract checks with host NM and ARM helpers in private namespaces.

QEMU user-mode cannot implement the target NM's generic/netfilter netlink.
Target NM DHCP must additionally be checked on a full guest or physical board.
"""
import argparse
import ctypes
import ipaddress
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

from build_bsp import measure, run_checked, stop_group
from verify_sbk import allow_cleanup


def nsid():
    s = Path("/proc/thread-self/ns/net").stat()
    return [s.st_dev, s.st_ino]


def command(args, capture=False):
    return subprocess.check_output(args, text=True, timeout=6) if capture else subprocess.run(args, check=True, timeout=6)


def ip(*args, capture=False):
    if nsid() != EXPECTED or EXPECTED == FORBIDDEN:
        raise ValueError("Refusing network access outside pinned fixture namespace")
    return command(["ip", *args], capture)


def nft(*args, capture=False):
    if nsid() != EXPECTED or EXPECTED == FORBIDDEN:
        raise ValueError("Refusing firewall access outside pinned fixture namespace")
    return command(["nft", *args], capture)


def wait_for(check, timeout, label):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(.2)
    raise ValueError("Timed out: " + label)


def router(work, control_fd):
    global EXPECTED, FORBIDDEN
    config = json.loads((work / "fixture.json").read_text())
    FORBIDDEN = config["parent_namespace"]
    if ctypes.CDLL(None, use_errno=True).unshare(0x40000000):
        raise OSError(ctypes.get_errno(), "router unshare")
    EXPECTED = nsid()
    if EXPECTED == FORBIDDEN or [x["ifname"] for x in json.loads(ip("-j", "link", "show", capture=True))] != ["lo"]:
        raise ValueError("Router namespace is not disposable")
    control = socket.socket(fileno=control_fd).makefile("rwb", buffering=0)
    control.write(b"ready\n")
    server = None
    logs = []
    try:
        for raw in control:
            request = raw.decode().strip().split()
            if request[0] == "setup":
                ip("link", "add", "labbridge", "type", "bridge")
                ip("addr", "add", config["gateway"] + "/" + str(config["prefix"]), "dev", "labbridge")
                ip("addr", "add", config["client"] + "/" + str(config["prefix"]), "dev", "labbridge")
                ip("addr", "add", "198.18.0.1/24", "dev", "labbridge")
                ip("link", "set", "lo", "up")
                ip("link", "set", "labbridge", "up")
                for i, port in enumerate(config["ports"]):
                    peer = "peer" + str(i)
                    link = json.loads(ip("-j", "link", "show", "dev", peer, capture=True))[0]
                    if link.get("ifalias") != config["tag"]:
                        raise ValueError("Fixture peer identity mismatch")
                    ip("link", "set", peer, "master", "labbridge")
                    ip("link", "set", peer, "up")
                control.write(b"ok\n")
            elif request[0] == "server":
                if request[1] == "off":
                    if server: stop_group(server); server = None
                else:
                    handle = (work / "dnsmasq.log").open("a")
                    logs.append(handle)
                    # Debug mode keeps the namespace's UID/GID; setgroups is
                    # deliberately unavailable in a single-ID user namespace.
                    argv = ["dnsmasq", "--conf-file=/dev/null", "--no-daemon", "--user=root",
                            "--port=0", "--no-hosts", "--no-resolv", "--interface=labbridge",
                            "--except-interface=lo", "--bind-interfaces", "--no-ping", "--dhcp-authoritative",
                            "--dhcp-range=" + config["leases"][0] + "," + config["leases"][-1] + "," + config["netmask"] + ",2m",
                            "--dhcp-option=3," + config["gateway"], "--dhcp-option=6," + config["gateway"],
                            "--dhcp-leasefile=" + str(work / "server.leases"), "--log-dhcp", "--log-facility=-"]
                    for i, address in enumerate(config["leases"]):
                        argv.append("--dhcp-host=02:00:00:00:00:%02x,%s" % (i + 1, address))
                    server = subprocess.Popen(argv, stdout=handle, stderr=subprocess.STDOUT, start_new_session=True)
                    time.sleep(.3)
                    if server.poll() is not None: raise ValueError("Fixture DHCP server exited")
                control.write(b"ok\n")
            elif request[0] == "carrier":
                if request[1] not in {"peer" + str(i) for i in range(len(config["ports"]))}:
                    raise ValueError("Unknown fixture peer")
                ip("link", "set", request[1], request[2])
                control.write(b"ok\n")
            elif request[0] == "connect":
                source, destination = request[1:]
                with socket.socket() as client:
                    client.settimeout(2)
                    client.bind((source, 0))
                    try:
                        client.connect((destination, 22))
                        control.write(b"connected\n")
                    except OSError:
                        control.write(b"blocked\n")
            else:
                raise ValueError("Unknown router operation")
    finally:
        if server: stop_group(server)
        for log in logs: log.close()


def namespace_main(work):
    global EXPECTED, FORBIDDEN
    config = json.loads((work / "fixture.json").read_text())
    FORBIDDEN = config["host_namespace"]
    EXPECTED = nsid()
    if EXPECTED == FORBIDDEN or [x["ifname"] for x in json.loads(ip("-j", "link", "show", capture=True))] != ["lo"]:
        raise ValueError("DUT namespace is not disposable")
    root = work / "root"
    native = work / "native"
    processes, handles = [], []
    def spawn(name, args, **kwargs):
        log = (work / (name + ".log")).open("w")
        handles.append(log)
        child = subprocess.Popen(args, stdout=log, stderr=subprocess.STDOUT, start_new_session=True, **kwargs)
        processes.append(child)
        return child
    def target(*args, capture=False):
        return command(["chroot", str(root), "/qemu", *args], capture)
    def rpc(value):
        parent.sendall(value.encode() + b"\n")
        reply = channel.readline().decode().strip()
        if not reply: raise ValueError("Router fixture exited")
        return reply
    def addresses(port):
        try:
            value = target("/usr/bin/nmcli", "-g", "IP4.ADDRESS", "device", "show", port["interface"], capture=True)
            return value.strip().splitlines()
        except subprocess.SubprocessError:
            return []
    parent, child_socket = socket.socketpair()
    parent.settimeout(8)
    channel = parent.makefile("rb")
    try:
        command(["mount", "-t", "sysfs", "-o", "ro,nosuid,nodev,noexec", "sysfs", str(root / "sys")])
        command(["mount", "-t", "sysfs", "-o", "ro,nosuid,nodev,noexec", "sysfs", str(native / "sys")])
        ip("link", "set", "lo", "up")
        (work / "fixture.json").write_text(json.dumps(dict(config, parent_namespace=EXPECTED)))
        peer = spawn("router", [sys.executable, "-B", __file__, "--router", str(work), str(child_socket.fileno())],
                     pass_fds=(child_socket.fileno(),))
        child_socket.close()
        if channel.readline().strip() != b"ready": raise ValueError("Router fixture not ready")
        for i, port in enumerate(config["ports"]):
            interface, remote = port["interface"], "peer" + str(i)
            ip("link", "add", interface, "type", "veth", "peer", "name", remote)
            ip("link", "set", remote, "alias", config["tag"])
            ip("link", "set", interface, "address", "02:00:00:00:00:%02x" % (i + 1))
            ip("link", "set", remote, "netns", str(peer.pid))
            ip("link", "set", interface, "up")
            Path("/proc/sys/net/ipv4/conf/" + interface + "/rp_filter").write_text("0\n")
            # veth is created without a system udev daemon in this fixture.
            # Seed the initialized-device record that udev supplies on a board.
            index = json.loads(ip("-j", "link", "show", "dev", interface, capture=True))[0]["ifindex"]
            udev = work / "run/udev/data"
            udev.mkdir(parents=True, exist_ok=True)
            (udev / ("n" + str(index))).write_text(
                f"I:1\nE:INTERFACE={interface}\nE:IFINDEX={index}\nE:ID_NET_DRIVER=veth\n")
        Path("/proc/sys/net/ipv4/conf/all/rp_filter").write_text("0\n")
        if rpc("setup") != "ok" or rpc("server on") != "ok": raise ValueError("Router setup failed")
        target("/bin/sh", "-c", "install -d -m 0755 /data/os; "
               "printf '%s\\n' 11111111111111111111111111111111 > /data/os/machine-id; "
               ". /usr/libexec/sbk-edge/auth-state.sh; sbk_auth_prepare; "
               "install -d -m 0700 /data/os/network-manager/system-connections /data/os/ssh")
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-network-prepare.sh")
        target("/bin/sh", "/usr/libexec/sbk-edge/ssh-host-keys.sh")
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-provision-key.sh")
        (work / "run/dbus").mkdir(exist_ok=True)
        (work / "tmp/bus.conf").write_text(
            '<busconfig><type>system</type><listen>unix:path=/run/dbus/system_bus_socket</listen>'
            '<policy context="default"><allow own="*"/><allow send_destination="*"/>'
            '<allow receive_sender="*"/></policy></busconfig>')
        spawn("dbus", ["chroot", str(root), "/qemu", "/usr/bin/dbus-daemon", "--nofork", "--config-file=/tmp/bus.conf"])
        wait_for(lambda: (work / "run/dbus/system_bus_socket").exists(), 5, "private D-Bus")
        nft("-f", str(root / "etc/nftables.conf"))
        nft("insert", "rule", "inet", "sbk_base", "input", "ip", "saddr", "198.18.0.1", "counter")
        manager = spawn("NetworkManager", ["chroot", str(native), "/usr/sbin/NetworkManager",
                                          "--debug", "--log-level=DEBUG"])
        for i, port in enumerate(config["ports"]):
            wait_for(lambda p=port, address=config["leases"][i]:
                     address + "/" + str(config["prefix"]) in addresses(p), 45, "DHCP " + port["interface"])
        routes = json.loads(ip("-j", "-4", "route", "show", "default", capture=True))
        for port in config["ports"]:
            if not any(r.get("dev") == port["interface"] and r.get("metric") == port["route_metric"] for r in routes):
                raise ValueError("Wrong default route metric")
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-ssh-listen.sh")
        bindings = (work / "run/sbk-edge-lab/sshd-listen.conf").read_text()
        if any("ListenAddress " + a not in bindings for a in config["leases"]):
            raise ValueError("Missing allowed DHCP SSH binding")
        ssh = spawn("sshd", ["chroot", str(root), "/qemu", "/usr/sbin/sshd", "-D", "-e"])
        wait_for(lambda: "Server listening on" in (work / "sshd.log").read_text(), 5, "sshd startup")
        for address in config["leases"]:
            if rpc("connect " + config["client"] + " " + address) != "connected":
                raise ValueError("Allowed management source blocked")
            if rpc("connect 198.18.0.1 " + address) != "blocked":
                raise ValueError("Outside management CIDR reached SSH")
        rules = json.loads(nft("-j", "list", "chain", "inet", "sbk_base", "input", capture=True))
        if not any(expr.get("counter", {}).get("packets", 0) for item in rules["nftables"]
                   for expr in item.get("rule", {}).get("expr", [])):
            raise ValueError("Negative-source packets did not reach the DUT firewall")
        acknowledgements = (work / "dnsmasq.log").read_text().count("DHCPACK(")
        wait_for(lambda: (work / "dnsmasq.log").read_text().count("DHCPACK(") >=
                 acknowledgements + len(config["ports"]), 75, "lease renewal ACKs")
        for i, port in enumerate(config["ports"]):
            if config["leases"][i] + "/" + str(config["prefix"]) not in addresses(port):
                raise ValueError("Lease lost across renewal")
        rpc("carrier peer0 down")
        wait_for(lambda: not addresses(config["ports"][0]), 10, "carrier-down address withdrawal")
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-ssh-listen.sh", "--event")
        if "ListenAddress " + config["leases"][0] in (work / "run/sbk-edge-lab/sshd-listen.conf").read_text().splitlines():
            raise ValueError("Withdrawn address remained in SSH bindings")
        rpc("carrier peer0 up")
        wait_for(lambda: config["leases"][0] + "/" + str(config["prefix"]) in addresses(config["ports"][0]),
                 45, "carrier reconnect lease")
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-ssh-listen.sh", "--event")
        if not (work / "tmp/systemctl-events").exists():
            raise ValueError("IP lifecycle did not request SSH rebind")
        # A fresh attempt without a server must not silently select static/APIPA.
        rpc("server off")
        target("/usr/bin/nmcli", "device", "disconnect", config["ports"][0]["interface"])
        wait_for(lambda: not addresses(config["ports"][0]), 5, "disconnect before absent-server attempt")
        absent_started = time.monotonic()
        request = spawn("absent-server", ["chroot", str(root), "/qemu", "/usr/bin/nmcli", "--wait", "36",
                                          "connection", "up", "uuid", config["ports"][0]["uuid"]])
        request.wait(timeout=40)
        if request.returncode not in (3, 4) or time.monotonic() - absent_started < 29 or addresses(config["ports"][0]):
            raise ValueError("Absent DHCP server unexpectedly yielded an address")
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-ssh-listen.sh", "--event")
        if "ListenAddress " + config["leases"][0] in (work / "run/sbk-edge-lab/sshd-listen.conf").read_text().splitlines():
            raise ValueError("Absent-server interface retained a remote SSH binding")
        stop_group(manager)
        target("/bin/sh", "/usr/libexec/sbk-edge/lab-network-prepare.sh")
        if not (work / "run/sbk-edge-lab/network-ready").exists():
            raise ValueError("NM connection lifecycle prevented idempotent bootstrap")
        report = {"result": "passed", "leases": config["leases"], "routes": routes,
                  "host_nm_version": command(["/usr/sbin/NetworkManager", "--version"], capture=True).strip(),
                  "checks": ["host NetworkManager internal DHCP with image keyfiles on allowed ports",
                             "configured route metrics", "SSH active-IP bindings",
                             "TCP ingress source CIDR allow/deny", "lease renewal", "carrier loss/reconnect",
                             "absent DHCP server has no fallback address", "bootstrap after NM lifecycle"],
                  "not_tested": ["physical PHY", "SSH user authentication/session", "systemd dispatcher activation",
                                 "ARM nft netlink execution (QEMU user-mode unsupported)"]}
        report["not_tested"].append("target NetworkManager DHCP/netlink (QEMU user-mode unsupported)")
        (work / "network-report.json").write_text(json.dumps(report, indent=2) + "\n")
        print(json.dumps(report), flush=True)
    finally:
        for process in reversed(processes): stop_group(process)
        parent.close()
        for handle in handles: handle.close()


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--router":
        router(Path(sys.argv[2]), int(sys.argv[3])); return
    if len(sys.argv) > 1 and sys.argv[1] == "--namespace":
        namespace_main(Path(sys.argv[2])); return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=Path, required=True)
    parser.add_argument("--scratch-root", type=Path, required=True)
    args = parser.parse_args()
    artifact = args.artifacts.resolve(strict=True)
    manifest = json.loads((artifact / "build-manifest.json").read_text())
    image = artifact / "rootfs.img"
    if measure(image) != manifest["rockdev_components"]["rootfs.img"]:
        raise ValueError("Published rootfs hash mismatch")
    if shutil.which("dnsmasq") is None: raise ValueError("Host DHCP fixture tool dnsmasq missing")
    evidence = Path(tempfile.mkdtemp(prefix="dhcp-", dir=artifact / "checks"))
    for name in ("check_lab_dhcp.py", "build_bsp.py", "verify_sbk.py"):
        shutil.copyfile(Path(__file__).with_name(name), evidence / name)
    with tempfile.TemporaryDirectory(prefix="sbk-dhcp-", dir=args.scratch_root) as temporary:
        work = Path(temporary)
        try:
            root = work / "root"; root.mkdir()
            with (evidence / "fixture.log").open("w") as log:
                run_checked(["debugfs", "-R", "rdump / " + str(root), str(image)], stdout=log, stderr=subprocess.STDOUT)
                policy = (root / "etc/sbk-edge/lab-network.policy").read_text().splitlines()
                ports = []
                for line in policy:
                    fields = line.split("|")
                    if fields[0] == "MANAGEMENT": network = ipaddress.IPv4Network(fields[1])
                    if fields[0] == "PORT": ports.append({"id": fields[1], "interface": fields[2], "uuid": fields[3], "route_metric": int(fields[4])})
                if network.num_addresses < len(ports) + 5: raise ValueError("Fixture subnet too small")
                hosts = network.hosts()
                gateway = str(next(hosts))
                leases = [str(next(hosts)) for _ in ports]
                client = str(next(hosts))
                config = {"ports": ports, "gateway": gateway, "leases": leases, "client": client,
                          "prefix": network.prefixlen, "netmask": str(network.netmask),
                          "tag": work.name, "host_namespace": nsid()}
                (work / "fixture.json").write_text(json.dumps(config))
                for name in ("data", "run", "tmp"): (work / name).mkdir()
                shutil.copytree(root / "usr/share/sbk-edge/var-template", work / "var", symlinks=True)
                (root / "qemu").touch()
                native = work / "native"
                for name in ("etc", "sys", "run", "var", "data", "tmp", "proc", "dev", "usr"):
                    (native / name).mkdir(parents=True, exist_ok=True)
                for name, destination in (("bin", "usr/bin"), ("sbin", "usr/sbin"), ("lib", "usr/lib"), ("lib64", "usr/lib64")):
                    (native / name).symlink_to(destination)
                for name in ("passwd", "group", "nsswitch.conf"):
                    shutil.copyfile(Path("/etc") / name, native / "etc" / name)
                shutil.copytree(root / "etc/NetworkManager", native / "etc/NetworkManager", symlinks=True)
                # Ubuntu host vendor policy marks Ethernet unmanaged. The BSP
                # has no such vendor file; clear it only in the native fixture.
                (native / "etc/NetworkManager/conf.d/99-fixture.conf").write_text(
                    "[keyfile]\nunmanaged-devices=\n")
                (native / "etc/machine-id").symlink_to("/data/os/machine-id")
                (native / "etc/resolv.conf").symlink_to("/run/NetworkManager/resolv.conf")
                (native / "etc/hosts").write_text("127.0.0.1 localhost\n::1 localhost\n")
                stub = work / "systemctl"
                stub.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> /tmp/systemctl-events\n')
                stub.chmod(0o755)
                argv = ["bwrap", "--unshare-user", "--uid", "0", "--gid", "0", "--unshare-pid", "--unshare-net",
                        "--unshare-uts", "--die-with-parent", "--cap-add", "ALL", "--ro-bind", "/", "/", "--proc", "/proc",
                        "--dev", "/dev", "--bind", str(work), str(work),
                        "--bind", str(work / "run"), "/run", "--bind", str(work / "tmp"), "/tmp",
                        "--ro-bind", str(root), str(root), "--proc", str(root / "proc"), "--dev", str(root / "dev"),
                        "--bind", str(work / "run"), str(root / "run"),
                        "--bind", str(work / "tmp"), str(root / "tmp"),
                        "--bind", str(work / "var"), str(root / "var"),
                        "--bind", str(work / "data"), str(root / "data"),
                        "--ro-bind", shutil.which("qemu-aarch64-static"), str(root / "qemu"),
                        "--ro-bind", str(stub), str(root / "usr/bin/systemctl"),
                        "--ro-bind", "/usr", str(native / "usr"),
                        "--proc", str(native / "proc"), "--dev", str(native / "dev"),
                        "--bind", str(work / "run"), str(native / "run"),
                        "--bind", str(work / "tmp"), str(native / "tmp"),
                        "--bind", str(work / "var"), str(native / "var"),
                        "--bind", str(work / "data"), str(native / "data"),
                        sys.executable, "-B", str(evidence / "check_lab_dhcp.py"), "--namespace", str(work)]
                status = "failed"
                try:
                    run_checked(argv, stdout=log, stderr=subprocess.STDOUT, timeout=240)
                    status = "passed"
                finally:
                    for name in ("router.log", "dnsmasq.log", "dbus.log", "NetworkManager.log", "sshd.log", "absent-server.log", "network-report.json"):
                        if (work / name).exists(): shutil.copyfile(work / name, evidence / name)
                    result = {"result": status, "image": measure(image), "evidence": str(evidence.relative_to(artifact)),
                              "backend": "host NM/native nft with image keyfiles and ARM SSH/helpers in isolated namespaces"}
                    (artifact / "lab-network-verification.json").write_text(json.dumps(result, indent=2) + "\n")
                    print(json.dumps(result), flush=True)
        finally:
            allow_cleanup(work)


if __name__ == "__main__":
    main()
