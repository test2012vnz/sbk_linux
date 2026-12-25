"""WAN schema 2 against the real VP02 backend in private Linux namespaces."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import ctypes
import json
import os
from pathlib import Path
import secrets
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time


def wait(check, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        time.sleep(0.25)
    raise AssertionError(f"timed out: {check.__name__}")


def capture_wan(device, path):
    counts = {"esp_in": 0, "esp_out": 0, "protected_plaintext": 0, "tcp_control": 0}
    hub = bytes((192, 0, 2, 1))
    protected_network = int.from_bytes(bytes((203, 0, 113, 128)), "big")
    protected_mask = 0xffffff80
    running = True

    def stop(_signal, _frame):
        nonlocal running
        running = False

    signal.signal(signal.SIGTERM, stop)
    with socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3)) as capture, path.open("wb") as pcap:
        capture.bind((device, 3))
        capture.settimeout(0.2)
        pcap.write(struct.pack("<IHHIIII", 0xa1b2c3d4, 2, 4, 0, 0, 72, 1))
        print("capture ready", flush=True)
        while running:
            try:
                frame = capture.recv(65536)
            except TimeoutError:
                continue
            if len(frame) < 34 or frame[12:14] != b"\x08\x00":
                continue
            protocol = frame[23]
            src, dst = frame[26:30], frame[30:34]
            offset = 14 + (frame[14] & 15) * 4
            if protocol == 50:
                counts["esp_in" if dst == hub else "esp_out"] += 1
            elif any(int.from_bytes(address, "big") & protected_mask == protected_network for address in (src, dst)):
                counts["protected_plaintext"] += 1
            elif protocol == 6 and len(frame) >= offset + 4 and 18443 in struct.unpack_from("!HH", frame, offset):
                counts["tcp_control"] += 1
            else:
                continue
            sec, nano = divmod(time.time_ns(), 1_000_000_000)
            head = frame[:72]
            pcap.write(struct.pack("<IIII", sec, nano // 1000, len(head), len(frame)))
            pcap.write(head)
        _, counts["kernel_drops"] = struct.unpack("II", capture.getsockopt(263, 6, 8))
    print(json.dumps(counts), flush=True)


def lab_credentials(base, *, domain="vp01.test"):
    def openssl(*args):
        subprocess.run(["openssl", *args], check=True, capture_output=True, timeout=8)

    ca, key = base / "ca.crt", base / "ca.key"
    openssl("req", "-new", "-newkey", "rsa:2048", "-nodes", "-x509", "-sha256", "-days", "1",
            "-subj", "/CN=Private WAN test CA", "-keyout", key, "-out", ca,
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign")
    for name in ("gateway", "hub"):
        directory = base / name
        for entry in ("private", "x509", "x509ca", "run"):
            (directory / entry).mkdir(mode=0o700, parents=True)
        identity = f"{name}.{domain}"
        ext = directory / "extensions"
        ext.write_text(f"subjectAltName=DNS:{identity}\nkeyUsage=critical,digitalSignature\n")
        csr = directory / "peer.csr"
        openssl("req", "-new", "-newkey", "rsa:2048", "-nodes", "-subj", f"/CN={identity}",
                "-keyout", directory / "private/peer.key", "-out", csr)
        openssl("x509", "-req", "-sha256", "-days", "1", "-in", csr, "-CA", ca, "-CAkey", key,
                "-CAcreateserial", "-extfile", ext, "-out", directory / "x509/peer.crt")
        shutil.copyfile(ca, directory / "x509ca/ca.crt")


def launch_managed_agent(test, hardware, charon, socket_path, gateway_creds, busybox, scratch, log):
    from gateway_permissions import module

    install = Path(os.environ["WAN2_MANAGED_PREFIX"])
    supervisor = module(install / "libexec/sbk-edge/sbk-edge-supervisor.py", "managed_wan_supervisor")
    uid, gid, ipc_group = 23104, 23104, 23103
    identity = {"uid": uid, "gid": gid, "groups": [ipc_group],
                "capabilities": ["net_admin", "net_raw", "net_bind_service"]}

    def copy(source, destination, mode):
        shutil.copyfile(source, destination)
        destination.chmod(mode)
        return str(destination)

    socket_path.chmod(0o660)
    os.chown(socket_path, 0, gid)
    test.dns_dir = scratch / "dns"
    test.dns_dir.mkdir(mode=0o700)
    os.chown(test.dns_dir, uid, gid)
    test.resolver = test.dns_dir / "resolv.conf"
    vault = scratch / "agent-keys"
    vault.mkdir(mode=0o700)
    os.chown(vault, uid, gid)
    for key in ("network.secret", "network.public", "server.public"):
        copy(test.keys / key, vault / key, 0o600)
        os.chown(vault / key, uid, gid)
    config = scratch / "agent.json"
    config.write_text(json.dumps({"ipc": {"endpoint_directory": str(test.endpoint),
        "secret_key_file": str(vault / "network.secret"), "public_key_file": str(vault / "network.public"),
        "server_key_file": str(vault / "server.public")}}))
    config.chmod(0o640)
    os.chown(config, 0, gid)
    protected_bin = scratch / "bin"
    protected_bin.mkdir()
    hook = scratch / "libexec/sbk-edge/dhcp-event"
    hook.parent.mkdir(parents=True)
    copy(install / "libexec/sbk-edge/dhcp-event", hook, 0o755)
    settings = {"tag": test.lab.tag, "upstream_pid": test.lab.peer.pid, "upstream_index": test.lab.peer_index,
                "resolver_directory": str(test.dns_dir), "dhcp_client": copy(busybox, protected_bin / "busybox", 0o755),
                "vici": {"pid": charon.pid, "socket": str(socket_path),
                         "certificate": copy(gateway_creds / "x509/peer.crt", scratch / "gateway.crt", 0o644),
                         "authority": copy(gateway_creds / "x509ca/ca.crt", scratch / "ca.crt", 0o644),
                         "credential_ref": "lab_gateway", "trust_ref": "lab_ca", "interface_id": 42}}
    device, inode = test.lab.dut
    scope = {"device": device, "inode": inode}
    supervisor.production_guard_namespace(scope)
    supervisor.production_backend_settings(settings, identity, protected_bin)
    supervisor.install_production_boot_guard(scope)
    with ExitStack() as owners:
        backend, descriptors = supervisor.production_backend_handoff(owners, scope, settings, protected_bin)
        protected_hardware = copy(hardware, scratch / "hardware.json", 0o600)
        handoff = owners.enter_context(supervisor.production_guard_handoff(scope, protected_hardware, backend))
        with log.open("wb") as output:
            agent = subprocess.Popen([install / "bin/sbk-edge-net-agent", "--config", config, "--wan-guard-fd", str(handoff)],
                                     stdout=output, stderr=output, pass_fds=(handoff, *descriptors),
                                     preexec_fn=lambda: supervisor.enter_credentials(identity, drop_bounding=True))
    test.addCleanup(test.cleanup_child, agent)
    return agent


def exercise(test, manager_binary, hardware, tunnel):
    source = Path(__file__).resolve().parents[2]
    sys.path.insert(0, str(source / "tests/pl10"))
    from https_test import Gateway
    from net_agent_dhcp_netns_test import (IP, LAN, LAN_CLIENT, LAN_PEER, LAN_RELAY, PEER, WAN, UNSHARE,
                                           dns_lookup, guard, ip_json, namespace, setup_veth, tools)

    lab, base = test.lab, test.base
    guard(lab.dut, lab.supervisor)
    managed = bool(os.environ.get("WAN2_MANAGED_PREFIX"))
    if managed:
        resources = test.enterContext(tempfile.TemporaryDirectory(prefix="sbk-wan-managed-", dir="/run"))
        managed_root = Path(resources)
        managed_root.chmod(0o755)
        vici = managed_root / "vici"
        vici.mkdir(mode=0o750)
        os.chown(vici, 0, 23104)
        base.chmod(0o755)
        os.chown(test.endpoint, 0, 23103)
        test.endpoint.chmod(0o750)
    peer_ns = f"/proc/{lab.peer.pid}/ns/net"
    peer_identity = namespace(peer_ns)
    lan = subprocess.Popen([UNSHARE, "--net", "--", "sleep", "160"])
    test.addCleanup(test.cleanup_child, lan)
    lan_ns = f"/proc/{lan.pid}/ns/net"
    lan_identity = wait(lambda: namespace(lan_ns) if namespace(lan_ns) != lab.dut else None)
    test.assertNotIn(lan_identity, (lab.dut, lab.supervisor, peer_identity))

    def in_namespace(path, identity, *args):
        guard(lab.dut, lab.supervisor)
        test.assertEqual(namespace(path), identity)
        return ["nsenter", f"--net={path}", "--", *args]

    def peer(*args):
        return in_namespace(peer_ns, peer_identity, *args)

    def lan_client(*args):
        return in_namespace(lan_ns, lan_identity, *args)

    def command(argv):
        result = subprocess.run(argv, capture_output=True, text=True, timeout=7)
        if result.returncode:
            raise AssertionError(f"{argv[0]} exited {result.returncode}\n{result.stdout}{result.stderr}")
        return result.stdout

    lab.ip("link", "add", LAN_RELAY, "type", "veth", "peer", "name", LAN_CLIENT)
    for name in (LAN_RELAY, LAN_CLIENT):
        setup_veth(lab.dut, (lab.supervisor,), name, lab.tag)
    lab.ip("link", "set", "dev", LAN_CLIENT, "netns", str(lan.pid))
    test.addCleanup(lab.ip, "link", "del", "dev", LAN_RELAY)
    lab.ip("link", "set", "dev", LAN_RELAY, "up")
    lab.ip("link", "set", "dev", "lo", "up")
    command(lan_client(IP, "addr", "add", "198.51.100.10/24", "dev", LAN_CLIENT))
    command(lan_client(IP, "link", "set", LAN_CLIENT, "up"))
    command(lan_client(IP, "route", "add", "default", "via", "198.51.100.2"))
    for inbound, outbound in ((LAN_PEER, LAN_RELAY), (LAN_RELAY, LAN_PEER)):
        command(["tc", "qdisc", "add", "dev", inbound, "clsact"])
        command(["tc", "filter", "add", "dev", inbound, "ingress", "matchall", "action", "mirred", "egress",
                 "redirect", "dev", outbound])
    Path("/proc/sys/net/ipv4/ip_forward").write_text("0\n")
    for flag in Path("/proc/sys/net/ipv4/conf").glob("*/forwarding"):
        flag.write_text("0\n")
    Path("/proc/sys/net/ipv4/conf/all/accept_redirects").write_text("0\n")

    command(peer(IP, "addr", "add", "203.0.113.11/32", "dev", PEER))
    with (base / "peer-http.log").open("wb") as log:
        responder = subprocess.Popen(peer(sys.executable, "-B", "-m", "http.server", "18443"), cwd=base, stdout=log, stderr=log)
    test.addCleanup(test.cleanup_child, responder)

    lab_credentials(base)
    gateway_creds, hub = base / "gateway", base / "hub"
    if tunnel:
        command(peer(IP, "link", "set", "lo", "up"))
        command(peer(IP, "addr", "add", "203.0.113.145/32", "dev", "lo"))
        command(peer(IP, "link", "add", "vpvpn", "type", "xfrm", "dev", PEER, "if_id", "42"))
        command(peer(IP, "link", "set", "vpvpn", "up"))
        command(peer(IP, "route", "add", "198.51.100.0/24", "dev", "vpvpn", "src", "203.0.113.145"))
        (hub / "swanctl.conf").write_text("""
connections {
  vp01 {
    version = 2
    local_addrs = 192.0.2.1
    remote_addrs = %any
    proposals = aes256gcm16-prfsha256-ecp256
    mobike = no
    unique = replace
    local { auth = pubkey
      certs = peer.crt
      id = hub.vp01.test
    }
    remote { auth = pubkey
      id = gateway.vp01.test
    }
    children {
      protected {
        local_ts = 203.0.113.128/25
        remote_ts = 198.51.100.0/24
        if_id_in = 42
        if_id_out = 42
        esp_proposals = aes256gcm16
      }
    }
  }
}
""")

    def launch_charon(directory, prefix, managed_socket=None):
        socket_path = managed_socket or directory / "run/charon.vici"
        config = directory / "strongswan.conf"
        config.write_text(f"""
charon {{
  load = random nonce openssl pem x509 pubkey pkcs1 pkcs8 kernel-netlink socket-default vici
  install_routes = no
  routing_table = 0
  plugins {{
    vici {{
      socket = unix://{socket_path}
    }}
  }}
}}
""")
        invocation = ["unshare", "--mount", "--propagation", "private", "sh", "-ec",
                      'mount --bind "$1/run" /run; exec env STRONGSWAN_CONF="$1/strongswan.conf" "$2"', "vp02",
                      directory, os.environ["WAN2_CHARON"]]
        if managed_socket is not None:
            invocation = ["env", f"STRONGSWAN_CONF={config}", os.environ["WAN2_CHARON"]]
        log_file = directory / "charon.log"
        with log_file.open("wb") as log:
            daemon = subprocess.Popen([*prefix, *invocation], stdout=log, stderr=log)
        test.addCleanup(test.cleanup_child, daemon)
        def listening():
            if daemon.poll() is not None:
                raise AssertionError(log_file.read_text())
            return socket_path.is_socket()
        wait(listening)
        swan = ["env", f"STRONGSWAN_CONF={config}", os.environ["WAN2_SWANCTL"]]
        args = ["--load-all", "--file", directory / "swanctl.conf"] if directory == hub else ["--load-creds", "--file", config]
        loaded = command([*swan, *args, "--uri", f"unix://{socket_path}", "--noprompt"])
        if directory == hub:
            test.assertIn("loaded connection 'vp01'", loaded)
        return daemon

    if tunnel:
        # This prefix pins the namespace for both the IKE socket and XFRM access.
        launch_charon(hub, peer())
    managed_socket = vici / "c.sock" if managed else None
    charon = launch_charon(gateway_creds, [], managed_socket)

    pc = base / "wan.pcap"
    with (base / "tcpdump.log").open("wb") as log:
        capture = subprocess.Popen(peer(sys.executable, "-B", __file__, "--capture", PEER, pc),
                                   stdout=log, stderr=log)
    test.addCleanup(test.cleanup_child, capture)
    def capture_ready():
        output = (base / "tcpdump.log").read_text()
        if capture.poll() is not None:
            raise AssertionError(f"tcpdump exited {capture.returncode}: {output}")
        return "capture ready" in output
    wait(capture_ready)

    original = json.loads((hardware.parent / "network-vp02-recovery.json").read_text())
    original["ethernet"][0]["ipv4"]["dns"] = ["192.0.2.1"]
    original["firewall"]["local"].append({"port_id": "eth_wan", "direction": "output", "peer": "192.0.2.1/32",
                                           "protocol": "udp", "destination_port": 53})
    if not tunnel:
        original["ipsec"]["enabled"] = False
        original["firewall"]["vpn_acl"] = []
    test.network.write_text(json.dumps(original))
    journal = base / "wan-journal"
    journal.mkdir(mode=0o700)
    for action in ("network-reader-key", "wan-writer-key"):
        command([manager_binary, action, test.keys])

    def start_manager():
        argv = [manager_binary, "serve-wan-v2", test.endpoint, test.keys, test.store,
                test.keys / "network-web.public", test.keys / "wan-web.public", journal, test.network, hardware.parent]
        if managed:
            process = subprocess.Popen(argv, group=23103, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, bufsize=0)
            test.addCleanup(test.cleanup_child, process)
        else:
            process = test.start(*argv)
        test.event(process, "listening")
        return process

    manager = start_manager()
    commands = base / "commands"
    commands.mkdir(mode=0o700)
    if tunnel:
        (commands / "stage-boot-guard").touch()
    busybox, _ = tools(lab.root)
    argv = [os.environ["WAN2_AGENT"], hardware, *map(str, lab.supervisor), lab.tag,
            gateway_creds / "run/charon.vici", shutil.which("nft"), peer_ns, str(lab.peer_index),
            busybox, lab.hook, test.dns_dir, gateway_creds / "x509/peer.crt", gateway_creds / "x509ca/ca.crt",
            commands, test.endpoint, test.keys]
    agent_log = base / "agent.log"
    if managed:
        agent = launch_managed_agent(test, hardware, charon, managed_socket, gateway_creds, busybox, managed_root, agent_log)
    else:
        with agent_log.open("wb") as log:
            agent = subprocess.Popen(argv, stdout=log, stderr=log)
        test.addCleanup(test.cleanup_child, agent)

    def registered():
        if agent.poll() is not None:
            flags = {str(flag): flag.read_text().strip() for flag in Path("/proc/sys/net/ipv4/conf").glob("*/forwarding")}
            rules = command(["nft", "-j", "-s", "-n", "list", "ruleset"])
            raise AssertionError(f"{agent_log.read_text()}\nforwarding={flags}\nnft={rules}")
        event = "production_net_agent_backend_registered" if managed else "VP02 IPC registered"
        return event in agent_log.read_text()

    def confirm():
        result = test.command(manager, "confirm", "confirm")
        if not result["saved"] and agent.poll() is not None:
            raise AssertionError(agent_log.read_text())
        return result["saved"]

    wait(registered)
    test.apply(manager)
    try:
        wait(confirm, timeout=21)
    except AssertionError as error:
        raise AssertionError(f"{error}\n{agent_log.read_text()}") from error
    [baseline_document] = list(test.store.glob("generations/*/network.json"))
    baseline_policy = json.loads(baseline_document.read_text())

    def wan_row(document):
        return next(port for port in document["ethernet"] if port["port_id"] == "eth_wan")

    def enter_lan():
        fd = os.open(lan_ns, os.O_RDONLY)
        try:
            if ctypes.CDLL(None, use_errno=True).setns(fd, 0) != 0:
                raise OSError(ctypes.get_errno(), "LAN client setns")
            if namespace() != lan_identity:
                raise RuntimeError("LAN client namespace changed")
        finally:
            os.close(fd)

    client = ThreadPoolExecutor(max_workers=1, initializer=enter_lan)
    test.addCleanup(client.shutdown)
    class LanGateway(Gateway):
        def request(self, *args, **kwargs):
            return client.submit(super().request, *args, **kwargs).result(timeout=5)

    web_root = base / "web"
    web_root.mkdir(mode=0o700)
    key_input = {"endpoint_directory": str(test.endpoint), "server_key_file": str(test.keys / "server.public"),
                 "secret_key_file": str(test.keys / "wan-web.secret"), "public_key_file": str(test.keys / "wan-web.public")}
    gateway = LanGateway(web_root, Path(os.environ["PL10_OBSERVED_WEB"]), Path(os.environ["PL10_OBSERVED_IPC"]),
                         source, "", ttl=160, idle=100, start_runtime=False, host="198.51.100.2",
                         lan_interface=LAN, wan_endpoint=key_input, listen_port=8443,
                         unprivileged=(lambda: os.setgroups([23103])) if managed else None)
    test.addCleanup(gateway.close)
    admin = gateway.login("admin")
    path = "/api/v2/network/wan"

    def call(route=path, method="GET", body=None, headers=None):
        deadline = time.monotonic() + 14
        while time.monotonic() < deadline:
            try:
                status, received, data = gateway.request(route, method, admin, body, headers)
            except OSError:
                # The transition guard may briefly close ingress until LAN is verified.
                time.sleep(0.25)
                continue
            if status not in (429, 504):
                test.assertEqual(received["cache-control"], "no-store")
                return status, received, data
            time.sleep(0.5)
        raise AssertionError("WAN HTTPS did not recover within its fixture deadline")

    def read(revision):
        status_detail = None

        def available():
            nonlocal status_detail
            status, headers, data = call()
            status_detail = (status, data)
            if status == 503:
                return None
            test.assertEqual((status, data.get("revision")), (200, str(revision)), data)
            return headers["etag"], data

        try:
            return wait(available)
        except AssertionError as error:
            raise AssertionError(f"{error}: {status_detail}\n{agent_log.read_text()}") from error

    def submit(tag, address):
        key = secrets.token_hex(16)
        result, _, data = call(method="POST", body={"port_id": "eth_wan", "ipv4": address},
                               headers={"If-Match": tag, "Idempotency-Key": key})
        return result, f"{path}/operations/{key}", data

    def phase(route, expected, revision, restored=None):
        def poll():
            status, _, data = call(route)
            if status == 503:
                return False
            test.assertEqual(status, 200, data)
            if data["state"] == expected:
                test.assertEqual((data["candidate_revision"], data["restored_revision"]), (str(revision), restored))
                return True
            test.assertIn(data["state"], ("pending", "saved", "applying", "verifying", "rolling_back"), data)
            return False
        try:
            wait(poll, timeout=42)
        except AssertionError as error:
            raise AssertionError(f"{error}\n{agent_log.read_text()}") from error

    def check_policy():
        rules = command(["nft", "list", "chain", "inet", "sbk_nt03_filter", "output"])
        test.assertIn("ip daddr 203.0.113.128/25 drop", rules)
        probes = (["ping", "-n", "-c", "1", "-W", "1", "-I", "198.51.100.2", "203.0.113.145"],
                  lan_client("ping", "-n", "-c", "1", "-W", "1", "203.0.113.145"))
        for probe in probes:
            result = subprocess.run(probe, capture_output=True, timeout=3)
            test.assertEqual(result.returncode, 0 if tunnel else 1, result.stdout + result.stderr)
        command(lan_client(sys.executable, "-c",
                           'import socket; c=socket.create_connection(("203.0.113.11",18443),2); c.close()'))

    tag1, baseline = read(1)
    check_policy()
    # Keep sending traffic during apply, ACK loss and rollback. Individual
    # control probes above verify that a healthy VPN and normal forwarding work.
    background = subprocess.Popen(lan_client("ping", "-n", "-q", "-i", "0.25", "-w", "140", "203.0.113.145"),
                                  stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    test.addCleanup(test.cleanup_child, background)
    code, operation, payload = submit(tag1, {"mode": "dhcp"})
    test.assertEqual(code, 202, payload)
    phase(operation, "confirmed", 2)
    test.assert_lease()
    check_policy()
    tag2, _ = read(2)
    test.assertEqual(submit(tag1, baseline["ipv4"])[0], 412)
    held = commands / "discard-applied-ack"
    if not managed:
        held.touch()
    code, operation, payload = submit(tag2, baseline["ipv4"])
    test.assertEqual(code, 202, payload)
    if not managed:
        limit = time.monotonic() + 14
        while "VP02 discarded applied ACK 3" not in agent_log.read_text():
            test.assertLess(time.monotonic(), limit, agent_log.read_text())
            time.sleep(0.025)
        status = test.command(manager, "status", "status")
        test.assertEqual((status["revision"], status["applied"], status["confirmed"]), (3, True, False), status)
        held.unlink()
    phase(operation, "confirmed", 3)
    tag3, _ = read(3)
    check_policy()
    lab.peer_command("stop", "stopped")
    code, operation, payload = submit(tag3, {"mode": "dhcp"})
    test.assertEqual(code, 202, payload)
    phase(operation, "rolled_back", 4, "5")
    tag5, restored = read(5)
    test.assertEqual(restored["ipv4"], baseline["ipv4"])
    test.assertIn("192.0.2.2", test.addresses(WAN))
    test.assertEqual(ip_json("-4", "route", "show", "default")[0]["gateway"], "192.0.2.1")
    test.assertEqual(test.resolver.read_text().strip(), "nameserver 192.0.2.1")
    lab.peer_command("start", "started")
    test.assertEqual(dns_lookup(test.resolver), "192.0.2.53")
    check_policy()

    if tunnel and not managed:
        marker = commands / "vici-readback-unavailable"
        marker.touch()
        def vpn_is_closed():
            output = command(["nft", "list", "chain", "inet", "sbk_nt03_filter", "output"])
            return "ip daddr 203.0.113.128/25 drop" in output and "sbk-vp02-vpn" not in output
        wait(vpn_is_closed)
        closed = subprocess.run(lan_client("ping", "-n", "-c", "1", "-W", "1", "203.0.113.145"),
                                capture_output=True, timeout=3)
        test.assertEqual(closed.returncode, 1, closed.stdout + closed.stderr)
        test.assertEqual(submit(tag5, baseline["ipv4"])[0], 503)
        marker.unlink()

        def vpn_and_proof_recovered():
            code, _, data = submit(tag5, baseline["ipv4"])
            if code == 503:
                return False
            test.assertEqual((code, data["state"]), (200, "no_change"), data)
            return True
        wait(vpn_and_proof_recovered)
        check_policy()
        print("VICI readback loss closed VPN and blocked WAN writes until fresh proof", flush=True)

    changed = list(test.store.glob("generations/*/network.json"))
    test.assertTrue(changed)
    for doc in changed:
        actual = json.loads(doc.read_text())
        wan_row(actual)["ipv4"] = wan_row(baseline_policy)["ipv4"]
        test.assertEqual(actual, baseline_policy)

    active_revision, active_tag = 5, tag5
    if not tunnel and not managed:
        discovered = agent_log.read_text().count("VP02 DHCP discovering ")
        lab.peer_command("stop", "stopped")
        code, interrupted, payload = submit(tag5, {"mode": "dhcp"})
        test.assertEqual(code, 202, payload)
        wait(lambda: agent_log.read_text().count("VP02 DHCP discovering ") > discovered)
        manager.kill()
        manager.wait(timeout=5)
        manager = start_manager()
        phase(interrupted, "rolled_back", 6, "7")
        active_revision = 7
        active_tag, after_restart = read(active_revision)
        test.assertEqual(after_restart["ipv4"], baseline["ipv4"])
        lab.peer_command("start", "started")
        check_policy()
        print("Manager SIGKILL during candidate apply: rollback 6 -> 7", flush=True)

    # A configuration writer changing policy uses the same ConfigOwner CAS.
    # Its new revision invalidates the old Web ETag and needs fresh proof.
    changed_policy = json.loads(json.dumps(baseline_policy))
    changed_policy["firewall"]["local"].append({"port_id": "eth_lan", "direction": "input", "peer": "198.51.100.10/32",
                                                "protocol": "tcp", "destination_port": 18444})
    test.network.write_text(json.dumps(changed_policy))
    test.assertTrue(test.command(manager, "save-fixture", "save")["saved"])
    test.assertEqual(submit(active_tag, {"mode": "dhcp"})[0], 412)
    updated_tag, _ = read(active_revision + 1)
    test.assertEqual(submit(updated_tag, {"mode": "dhcp"})[0], 503)
    test.assertIsNone(background.poll(), background.stderr.read() if background.poll() is not None else "")
    background.terminate()
    background.communicate(timeout=3)
    capture.terminate()
    test.assertEqual(capture.wait(timeout=6), 0, (base / "tcpdump.log").read_text())
    counts = json.loads((base / "tcpdump.log").read_text().splitlines()[-1])
    test.assertEqual(counts["protected_plaintext"], 0, counts)
    test.assertEqual(counts["kernel_drops"], 0, counts)
    test.assertEqual(bool(counts["esp_in"] and counts["esp_out"]), tunnel, counts)
    test.assertGreater(counts["tcp_control"], 0, counts)
    if evidence := os.environ.get("WAN2_EVIDENCE"):
        prefix = "wan-schema2-ipsec" if tunnel else "wan-schema2-firewall"
        if managed:
            prefix += "-managed-agent"
        shutil.copyfile(pc, Path(evidence) / f"{prefix}.pcap")
        shutil.copyfile(agent_log, Path(evidence) / f"{prefix}-agent.log")
    if managed:
        agent.terminate()
    else:
        (commands / "stop").touch()
    test.assertEqual(agent.wait(timeout=8), 0, agent_log.read_text())
    test.finish(manager)
    print(f"WAN schema 2 confirmed; rollback 4 -> 5; {counts}")


if __name__ == "__main__" and len(sys.argv) == 4 and sys.argv[1] == "--capture":
    capture_wan(sys.argv[2], Path(sys.argv[3]))
