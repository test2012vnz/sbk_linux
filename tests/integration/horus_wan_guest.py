"""Run the real Horus WAN launcher and HTTPS rollback on a disposable guest."""

import argparse
from contextlib import ExitStack
import ctypes
import json
import os
from pathlib import Path
import secrets
import selectors
import shutil
import socket
import subprocess
import sys
import tempfile
import time

from horus_wan_provision import AGENT, ARCHIVE, JOURNAL, OTA, netns
from horus_wan_rollback_https import measure, network_digest


HERE = Path(__file__).resolve().parent
NAMESPACE_NET = 0x40000000
NAMESPACE_MOUNT = 0x00020000
CHARON = "/usr/libexec/ipsec/charon"
SWANCTL = "/usr/sbin/swanctl"
LIBC = ctypes.CDLL(None, use_errno=True)


def checked(result):
    if result != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))


def isolate_network():
    checked(LIBC.unshare(NAMESPACE_NET))


def enter_network(pid):
    with Path(f"/proc/{pid}/ns/net").open("rb") as namespace:
        checked(LIBC.setns(namespace.fileno(), NAMESPACE_NET))


def private_run(path):
    checked(LIBC.unshare(NAMESPACE_MOUNT))
    checked(LIBC.mount(None, b"/", None, ctypes.c_ulong(0x44000), None))
    checked(LIBC.mount(os.fsencode(path), b"/run", None, ctypes.c_ulong(4096), None))


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)


def wait_file(path, process, timeout=10, socket=False):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        if process.poll() is not None:
            raise RuntimeError(f"Service exited while waiting for {path.name}")
        exists = path.is_socket() if socket else path.is_file()
        if exists:
            return
        time.sleep(0.1)
    raise RuntimeError(f"Service did not publish {path.name}")


def run(*argv, pid=None, **kwargs):
    setup = None if pid is None else lambda: enter_network(pid)
    return subprocess.run(argv, preexec_fn=setup, timeout=15, check=True, **kwargs)


def ip(*argv, pid=None, **kwargs):
    return run("/usr/sbin/ip", *argv, pid=pid, **kwargs)


def label(name, tag, pid=None):
    ip("link", "set", name, "alias", f"sbk-net-agent:{tag}:{name}", pid=pid)
    run("/bin/sh", "-ec", 'printf "1\n" > "/proc/sys/net/ipv6/conf/$1/disable_ipv6"', "label", name, pid=pid)


def disable_relay_tx_offload(interface, pid=None):
    # Reinjecting an Ethernet frame from AF_PACKET does not preserve CHECKSUM_PARTIAL.
    # Disable TX offload on the transmitting endpoints of this software relay.
    probe = """
import ctypes
import socket
import sys

class Ifreq(ctypes.Structure):
    _fields_ = [('name', ctypes.c_char * 16), ('data', ctypes.c_void_p), ('padding', ctypes.c_byte * 16)]

libc = ctypes.CDLL(None, use_errno=True)
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as control:
    value = (ctypes.c_uint32 * 2)(0x17, 0)  # ETHTOOL_STXCSUM
    request = Ifreq(sys.argv[1].encode('ascii'), ctypes.addressof(value))
    if libc.ioctl(control.fileno(), 0x8946, ctypes.byref(request)) != 0:  # SIOCETHTOOL
        raise OSError(ctypes.get_errno(), 'Could not disable TX checksum offload')
"""
    run(sys.executable, "-B", "-c", probe, interface, pid=pid)


def make_topology(upstream, client, tag):
    target = netns("self")
    if len({target, netns(1), netns(upstream), netns(client)}) != 4:
        raise RuntimeError("Unsafe WAN test topology")
    ip("link", "add", "eth0", "type", "veth", "peer", "name", "peerwan")
    label("eth0", tag)
    ip("link", "set", "peerwan", "netns", str(upstream))
    label("peerwan", tag, upstream)
    ip("addr", "add", "192.0.2.1/24", "dev", "peerwan", pid=upstream)
    ip("link", "set", "peerwan", "up", pid=upstream)
    ip("link", "set", "lo", "up", pid=upstream)
    ip("addr", "add", "203.0.113.145/32", "dev", "lo", pid=upstream)
    ip("link", "add", "vpvpn", "type", "xfrm", "dev", "peerwan", "if_id", "42", pid=upstream)
    ip("link", "set", "vpvpn", "up", pid=upstream)
    ip("route", "add", "198.51.100.0/24", "dev", "vpvpn", "src", "203.0.113.145", pid=upstream)
    ip("link", "add", "eth1", "type", "veth", "peer", "name", "peerlan")
    for name in ("eth1", "peerlan"):
        label(name, tag)
    ip("link", "set", "peerlan", "up", "promisc", "on")
    ip("link", "add", "lanrelay", "type", "veth", "peer", "name", "lanclient")
    label("lanrelay", tag)
    ip("link", "set", "lanclient", "netns", str(client))
    label("lanclient", tag, client)
    ip("link", "set", "lanrelay", "up", "promisc", "on")
    ip("link", "set", "lo", "up")
    ip("addr", "add", "198.51.100.10/24", "dev", "lanclient", pid=client)
    ip("link", "set", "lanclient", "up", pid=client)
    disable_relay_tx_offload("eth1")
    disable_relay_tx_offload("lanclient", client)
    for entry in Path("/proc/sys/net/ipv4/conf").glob("*/forwarding"):
        entry.write_text("0\n")
    Path("/proc/sys/net/ipv4/conf/all/accept_redirects").write_text("0\n")
    return json.loads(ip("-j", "link", "show", "dev", "peerwan", pid=upstream,
                         capture_output=True).stdout)[0]["ifindex"]


def relay():
    if netns("self") == netns(1):
        raise RuntimeError("Refusing LAN relay outside the fixture namespace")
    with (socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3)) as lan,
          socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3)) as client,
          selectors.DefaultSelector() as poll):
        for sock, name, outgoing in ((lan, "peerlan", client), (client, "lanrelay", lan)):
            sock.bind((name, 0))
            sock.setsockopt(263, 23, 1)  # SOL_PACKET/PACKET_IGNORE_OUTGOING
            sock.setblocking(False)
            poll.register(sock, selectors.EVENT_READ, outgoing)
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline:
            for event, _ in poll.select(timeout=1):
                try:
                    event.data.send(event.fileobj.recv(2048))
                except BlockingIOError:
                    continue


def daemon(resources, name, argv, *, setup=None, env=None):
    stream = resources.enter_context(name.open("wb"))
    child = subprocess.Popen(argv, preexec_fn=setup, env=env, stdin=subprocess.DEVNULL, stdout=stream, stderr=stream)
    resources.callback(stop, child)
    return child


def charon(resources, work, credentials, vici, *, upstream=None):
    config = work / "strongswan.conf"
    config.write_text("""charon {
  load = random nonce openssl pem x509 pubkey pkcs1 pkcs8 kernel-netlink socket-default vici
  install_routes = no
  routing_table = 0
  plugins {
    vici {
      socket = unix://%s
    }
  }
}
""" % vici)
    environment = os.environ | {"STRONGSWAN_CONF": str(config)}
    setup = None
    if upstream is not None:
        isolated = work / "run"
        isolated.mkdir()
        shutil.copyfile(config, isolated / "strongswan.conf")
        environment["STRONGSWAN_CONF"] = "/run/strongswan.conf"

        def setup():
            enter_network(upstream)
            private_run(isolated)

    process = daemon(resources, work / "charon.log", [CHARON], env=environment, setup=setup)
    # The hub uses a private /run mount. Its VICI socket is on that mount.
    on_host = vici if upstream is None else isolated / vici.name
    wait_file(on_host, process, socket=True)
    if upstream is None:
        os.chown(vici, 0, AGENT)
        vici.chmod(0o660)
    config_file = credentials / "swanctl.conf"
    run(SWANCTL, "--load-all" if upstream is not None else "--load-creds", "--file", str(config_file),
        "--uri", f"unix://{on_host}", "--noprompt", env=environment | {"STRONGSWAN_CONF": str(config)})
    return process


def main(args):
    if os.geteuid() or not ARCHIVE.is_mount() or not Path("/run/horus-vmware").is_dir():
        raise RuntimeError("This runner needs a disposable Horus VMware guest after B1")
    root = "/usr/libexec/sbk-edge/sbk-edge-horus-root"
    state = json.loads(run(root, "status", capture_output=True).stdout)
    if state["trial"] or state["remaining_trials"] != 0 or state["stable_generation"] < 2:
        raise RuntimeError("Expected a confirmed OTA slot before starting WAN")
    selection = json.loads((ARCHIVE / "selection/selection.json").read_bytes())
    active, = (row for row in selection["slots"] if row["slot"] == state["slot"])
    fallback, = (row for row in selection["slots"] if row["slot"] != state["slot"])
    owner = json.loads((OTA / "startup/manager.json").read_bytes())

    def binding(row):
        branch = owner["config_branches"]
        directory = Path(owner["store"]) if row["branch_id"] == branch["legacy_branch_id"] else Path(
            branch["branches_root"]) / row["branch_id"]
        return directory / "bindings" / (row["initial_version"]["binding_id"] + ".json")

    with tempfile.TemporaryDirectory(prefix="horus-wan-guest-", dir="/run") as work_name, ExitStack() as resources:
        work = Path(work_name)
        work.chmod(0o755)
        units = ("sbk-horus-web.service", "sbk-horus-ota-supervisor.service")
        run("/usr/bin/systemctl", "stop", *units)
        resources.callback(run, "/usr/bin/systemctl", "start", *reversed(units))
        isolate_network()
        launcher_namespace = netns("self")
        if launcher_namespace == netns(1):
            raise RuntimeError("Failed to isolate guest WAN test")
        upstream = daemon(resources, work / "upstream.log", ["/usr/bin/sleep", "170"], setup=isolate_network)
        client = daemon(resources, work / "client.log", ["/usr/bin/sleep", "170"], setup=isolate_network)
        tag = secrets.token_hex(16)
        upstream_index = make_topology(upstream.pid, client.pid, tag)
        relay_process = daemon(resources, work / "lan-relay.log", [sys.executable, "-B", str(Path(__file__)), "--relay"])
        for name in ("hub", "gateway", "vici"):
            (work / name).mkdir()
        (work / "vici").chmod(0o750)
        os.chown(work / "vici", 0, AGENT)
        vici = work / "vici/s.sock"
        charon(resources, work / "hub", args.credentials / "hub", Path("/run/hub.vici"), upstream=upstream.pid)
        gateway = charon(resources, work / "gateway", args.credentials / "gateway", vici)
        provision = work.with_name("horus-wan-launcher-" + tag[:8])
        command = [sys.executable, "-B", str(HERE / "horus_wan_provision.py"), "--output", str(provision),
                   "--vici-socket", str(vici), "--tls-cert", str(args.credentials / "tls.pem"),
                   "--tls-key", str(args.credentials / "tls.key"), "--users", str(args.credentials / "users.json"),
                   "--ipsec-cert", str(args.credentials / "gateway/x509/peer.crt"),
                   "--ipsec-ca", str(args.credentials / "gateway/x509ca/ca.crt"), "--branch-id", str(active["branch_id"]),
                   "--factory-network-sha256", args.factory_network_sha256, "--tag", tag, "--archive-uuid", args.archive_uuid,
                   "--credential-ref", "lab_gateway", "--trust-ref", "lab_ca", "--upstream-pid", str(upstream.pid),
                   "--upstream-index", str(upstream_index), "--vici-pid", str(gateway.pid), "--interface-id", "42",
                   "--lan", "198.51.100.2"]
        manifest = Path(run(*command, capture_output=True, text=True).stdout.strip())
        if manifest != provision / "supervisor.json":
            raise RuntimeError("Unexpected provisioned manifest path")
        resources.callback(shutil.rmtree, provision)
        supervisor = "/usr/libexec/sbk-edge/sbk-edge-supervisor.py"
        run(sys.executable, "-I", "-B", supervisor, "--validate-production-wan", str(manifest))
        log = work / "launcher.log"
        diagnostics = """
import importlib.util
import sys
source = importlib.util.spec_from_file_location("production_supervisor", sys.argv[1])
supervisor = importlib.util.module_from_spec(source)
source.loader.exec_module(supervisor)
supervisor.run_production(sys.argv[2], wan=True)
"""
        launcher = daemon(resources, log, [sys.executable, "-I", "-B", "-c", diagnostics, supervisor, str(manifest)])
        if args.capture_ipsec_metadata:
            probe = """
for attempt in $(seq 1 35); do
    snapshot=$("$1" --list-sas --raw --uri "unix://$2" 2>/dev/null) || snapshot=''
    case "$snapshot" in
        *INSTALLED*)
            printf '%s\n' "$snapshot"
            /usr/sbin/ip -j xfrm state list nokeys
            /usr/sbin/ip -j xfrm policy list
            /usr/sbin/ip -j -4 route show
            exit 0 ;;
    esac
    sleep 0.5
done
"""
            daemon(resources, work / "ipsec-metadata.log", ["/bin/sh", "-c", probe, "horus-wan", SWANCTL, str(vici)])
        passed = False
        try:
            status_file = provision / "status/services.json"
            wait_file(status_file, launcher, timeout=20)
            deadline = time.monotonic() + 40
            while time.monotonic() < deadline:
                status = json.loads(status_file.read_bytes())["services"]
                if status["manager-config"]["status"].get("wan_write_ready") is True and status["manager-web"]["pid"]:
                    break
                time.sleep(0.25)
            else:
                raise RuntimeError("Horus WAN never reached verified baseline and Web gate")
            # The peer deliberately has no DHCP server. The signed baseline already proves the IPsec path.
            subprocess.run([sys.executable, "-B", HERE / "horus_wan_rollback_https.py", "--address", "198.51.100.2",
                "--ca", args.credentials / "tls.pem", "--admin-login", args.credentials / "admin-login.json",
                "--active", binding(active), "--fallback", binding(fallback)],
                preexec_fn=lambda: enter_network(client.pid), timeout=100, check=True)
            passed = True
        finally:
            print(log.read_text(errors="replace")[-24 * 1024:], flush=True)
            if not passed:
                print(f"HORUS_WAN_LAN_RELAY status={relay_process.poll()}", flush=True)
                print((work / "lan-relay.log").read_bytes()[-2048:].decode(errors="replace"), flush=True)
                flags = Path("/proc/sys/net/ipv4")
                forwarding = (flags / "ip_forward", flags / "conf/all/accept_redirects", *flags.glob("conf/*/forwarding"))
                print(json.dumps({"event": "horus_wan_forwarding", "flags": {
                    str(flag.relative_to(flags)): flag.read_text().strip() for flag in forwarding if flag.is_file()}}), flush=True)
                for path in (binding(active), binding(fallback)):
                    selected = json.loads(path.read_bytes())
                    print(json.dumps({"event": "horus_wan_binding", "path": str(path), "active": selected["active"],
                        "confirmed": selected.get("confirmed"), "binding_sha256": measure(path),
                        "network_sha256": network_digest(path)}), flush=True)
                operation_log = JOURNAL / str(active["branch_id"]) / "wan-operations.json"
                if operation_log.is_file():
                    document = json.loads(operation_log.read_bytes())
                    operations = document["records"]
                    print(json.dumps({"event": "horus_wan_journal", "operations": [
                        {name: operation[name] for name in ("state", "candidate", "restored") if name in operation}
                        for operation in operations if isinstance(operation, dict)]}), flush=True)
                subprocess.run(["/usr/sbin/nft", "-n", "list", "set", "inet", "sbk_nt03_filter", "live_marks"], timeout=5)
                for pid in (None, client.pid):
                    ip("-s", "link", "show", pid=pid, capture_output=False)
                    ip("-4", "neigh", "show", pid=pid, capture_output=False)
                metadata = work / "ipsec-metadata.log"
                if metadata.is_file():
                    print(metadata.read_text(errors="replace")[:8192], flush=True)
                for peer in ("gateway", "hub"):
                    print(f"HORUS_WAN_CHARON {peer}", flush=True)
                    with (work / peer / "charon.log").open("rb") as transcript:
                        transcript.seek(max(0, transcript.seek(0, os.SEEK_END) - 8192))
                        print(transcript.read().decode(errors="replace"), flush=True)
            if launcher.poll() is not None:
                subprocess.run(["/usr/sbin/nft", "-j", "-s", "-n", "list", "table", "inet", "sbk_wan_boot_guard"], timeout=5)


if __name__ == "__main__":
    if sys.argv[1:] == ["--relay"]:
        relay()
        sys.exit(0)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--credentials", type=Path, required=True)
    parser.add_argument("--factory-network-sha256", required=True)
    parser.add_argument("--archive-uuid", required=True)
    parser.add_argument("--capture-ipsec-metadata", action="store_true")
    main(parser.parse_args())
