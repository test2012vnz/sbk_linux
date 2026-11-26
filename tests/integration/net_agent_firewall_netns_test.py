"""NT03 packet checkpoint. The LAN, gateway and WAN use separate anonymous namespaces."""

from contextlib import ExitStack, contextmanager
import ctypes
from dataclasses import dataclass
import hashlib
from ipaddress import ip_address
import json
import os
from pathlib import Path
import re
import secrets
import select
import selectors
import shutil
import signal
import socket
import subprocess
import sys
import time
import unittest

from net_agent_dhcp_netns_test import (
    FIXTURES, IP, LAN, LAN_PEER, PEER, UNSHARE, WAN, Lab, dns_lookup, guard, ip_json, namespace, snapshot, stop, tools,
)

SCRIPT = Path(__file__).resolve()
POLICY = FIXTURES / "nt03-firewall-packet-v1.json"
LAN_HOST, LAN_IP = "hostlan", "198.51.100.10"
LAN_RELAY = "relaylan"
NAT_HOST, ROUTED_HOST, PROTECTED = "203.0.113.10", "203.0.113.11", "203.0.113.145"
WAN_STATIC, WAN_LEASE = "192.0.2.2", "192.0.2.20"
LAN_V6, TEST_V6 = "2001:db8:2::10", "2001:db8:3::20"
SKIP = 77
CAPTURE_LIMIT = 512
SUPERVISOR_BUDGET = 94  # CTest allows 100 seconds including interpreter startup.
CASE_LIMIT = 29
TERM_GRACE = 2
KILL_GRACE = 2
REAP_GRACE = 3
SNAPSHOT_BUDGET = 5
CASES = ("test_static_matrix_and_tcp_revocation", "test_rollback_and_restart", "test_dhcp_renew_and_loss",
         "test_receipt_and_shutdown_retry", "test_deny_audit_and_recovery")


def capture_counts(stderr):
    counts = {}
    for field in ("captured", "received by filter", "dropped by kernel"):
        values = re.findall(rb"(?m)^(\d+) packets? " + field.encode() + rb"\r?$", stderr)
        if len(values) != 1:
            raise RuntimeError(f"missing or duplicate tcpdump count {field}")
        counts[field] = int(values[0])
    return counts


def packet_endpoint(value):
    try:
        return str(ip_address(value)), None
    except ValueError:
        address, separator, port = value.rpartition(".")
        if not separator or not port.isdecimal() or int(port) > 65535:
            raise
        return str(ip_address(address)), int(port)


def parse_packets(text):
    for line in text.splitlines():
        endpoints = re.search(r"\bIP6? (\S+) > (\S+): ", line)
        if not endpoints:
            raise RuntimeError(f"unrecognized captured IP packet: {line}")
        source, destination = (packet_endpoint(value) for value in endpoints.groups())
        yield (*source, *destination)


def enable_subreaper():
    # Linux PR_SET_CHILD_SUBREAPER keeps orphaned fixture descendants under this supervisor,
    # including helpers that started a separate process group.
    if ctypes.CDLL(None, use_errno=True).prctl(36, 1, 0, 0, 0) != 0:
        error = ctypes.get_errno()
        raise OSError(error, os.strerror(error))


def reap_adopted():
    children = Path(f"/proc/self/task/{os.getpid()}/children")
    killed = set()
    deadline = time.monotonic() + REAP_GRACE
    while True:
        pids = [int(value) for value in children.read_text().split()]
        if not pids:
            return killed
        if time.monotonic() >= deadline:
            raise RuntimeError("fixture descendants did not exit after cleanup")
        for pid in pids:
            try:
                reaped, _ = os.waitpid(pid, os.WNOHANG)
            except ChildProcessError:
                continue
            if reaped or pid in killed:
                continue
            descriptor = os.pidfd_open(pid)
            try:
                signal.pidfd_send_signal(descriptor, signal.SIGKILL)
                killed.add(pid)
            finally:
                os.close(descriptor)
        time.sleep(0.01)


def run_case(argv, timeout, stop_requested=lambda: False):
    deadline = time.monotonic() + timeout
    child = subprocess.Popen(argv, start_new_session=True)
    status = 1
    try:
        while not stop_requested():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                print("NT03 packet scenario exceeded its deadline", flush=True)
                break
            try:
                status = child.wait(timeout=min(0.1, remaining))
                break
            except subprocess.TimeoutExpired:
                continue
    finally:
        try:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=TERM_GRACE)
                except subprocess.TimeoutExpired:
                    if child.poll() is None:
                        os.killpg(child.pid, signal.SIGKILL)
                    child.wait(timeout=KILL_GRACE)
        finally:
            leftover = reap_adopted()
    if leftover:
        print(f"NT03 supervisor cleaned up {len(leftover)} leftover child process(es)", flush=True)
        return 1
    return status


def interrupt_fixture(_number, _frame):
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    raise RuntimeError("fixture deadline expired")


def run(argv, *, timeout=5, **kwargs):
    return subprocess.run(argv, check=True, capture_output=True, timeout=timeout, **kwargs)


def read_line(stream, context):
    if not select.select([stream], [], [], 5)[0]:
        raise RuntimeError(f"timed out waiting for {context}")
    result = stream.readline().decode().strip()
    if not result:
        raise RuntimeError(f"missing result from {context}")
    return result


def start_worker(argv):
    return subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)


def stop_worker(child):
    stop(child)
    child.communicate(timeout=2)


def send(child, command):
    child.stdin.write(command.encode() + b"\n")


@dataclass(frozen=True)
class Settings:
    dhcp_tools: Path
    nft: Path
    tcpdump: Path
    nft_lib: Path | None
    capture_libs: tuple[Path, ...]
    tc: str
    nsenter: str
    manager: Path
    agent: Path
    hardware: Path

    def env(self):
        return {"LC_ALL": "C", "LD_LIBRARY_PATH": ":".join(map(str, self.capture_libs))}


def find_settings(arguments):
    dhcp_tools, extracted, manager, agent, hardware = map(lambda name: Path(name).resolve(), arguments)
    bundled_nft = extracted / "usr/sbin/nft"
    bundled_capture = extracted / "usr/bin/tcpdump"
    nft_lib = dhcp_tools / "support/usr/lib/x86_64-linux-gnu"
    nft = bundled_nft if bundled_nft.is_file() else shutil.which("nft")
    tcpdump = bundled_capture if bundled_capture.is_file() else shutil.which("tcpdump")
    tc, nsenter = shutil.which("tc"), shutil.which("nsenter")
    if not (IP and UNSHARE and nft and tcpdump and tc and nsenter and all(binary.is_file() for binary in tools(dhcp_tools))):
        return None
    return Settings(dhcp_tools, Path(nft), Path(tcpdump), nft_lib if bundled_nft.is_file() else None,
                    (extracted / "usr/lib/x86_64-linux-gnu", nft_lib), tc, nsenter, manager, agent, hardware)


class Peer:
    def __init__(self, settings, process, target, supervisor, dut):
        self.settings = settings
        self.process = process
        self.target = target
        self.forbidden = (supervisor, dut, namespace("/proc/1/ns/net"))
        self.marker = f"/proc/{process.pid}/ns/net"
        self.fd = os.open(self.marker, os.O_RDONLY | os.O_CLOEXEC)
        info = os.fstat(self.fd)
        self.pinned = f"/proc/{os.getpid()}/fd/{self.fd}"
        if (info.st_dev, info.st_ino) != target or target in self.forbidden:
            os.close(self.fd)
            raise RuntimeError("refusing unpinned or supervisor network namespace")

    def close(self):
        os.close(self.fd)

    def command(self, *argv):
        if self.process.poll() is not None or namespace(self.marker) != self.target or namespace(self.pinned) != self.target:
            raise RuntimeError("fixture peer namespace changed")
        return [self.settings.nsenter, f"--net={self.pinned}", "--", *argv]

    def ip(self, *argv):
        run(self.command(IP, *argv))

    def worker(self, *argv):
        return start_worker(self.command(sys.executable, "-B", SCRIPT, *argv))


def socket_server(arguments):
    with ExitStack() as stack:
        ready = stack.enter_context(selectors.DefaultSelector())
        for endpoint in arguments:
            address, port = endpoint.split(":")
            server = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_STREAM))
            server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            server.bind((address, int(port)))
            server.listen(8)
            ready.register(server, selectors.EVENT_READ, None)
        print("ready", flush=True)
        while True:
            for key, _ in ready.select():
                if key.data is None:
                    client, peer = key.fileobj.accept()
                    ready.register(client, selectors.EVENT_READ, peer[0])
                    continue
                try:
                    payload = key.fileobj.recv(64)
                    if payload:
                        key.fileobj.sendall(key.data.encode() + b"\n")
                        continue
                except (BrokenPipeError, ConnectionResetError):
                    pass
                ready.unregister(key.fileobj)
                key.fileobj.close()


def stream(address, port, source_port):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as client:
        client.settimeout(0.45)
        client.bind(("0.0.0.0", int(source_port)))
        try:
            client.connect((address, int(port)))
            print("connected", flush=True)
            with client.makefile("rb") as incoming:
                for line in sys.stdin:
                    if line.strip() != "send":
                        break
                    client.sendall(b"nt03\n")
                    reply = incoming.readline(64).decode().strip()
                    print(reply or "closed", flush=True)
        except OSError as error:
            print(f"blocked {error.errno}", flush=True)


def worker(mode, arguments):
    if namespace() == namespace("/proc/1/ns/net"):
        raise RuntimeError("packet worker requires an isolated namespace")
    if mode == "--hold-lan":
        print(json.dumps(namespace()), flush=True)
        sys.stdin.read()
    elif mode == "--echo":
        socket_server(arguments)
    elif mode == "--stream":
        stream(*arguments)
    elif mode == "--ipv6":
        with socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as client:
            client.bind((LAN_V6, 42100))
            client.sendto(b"nt03-ipv6", (TEST_V6, 443))


class Capture:
    def __init__(self, settings, peer, link, path):
        self.settings, self.peer, self.link, self.path = settings, peer, link, path
        self.packets = []

    def __enter__(self):
        with self.path.open("wb") as output:
            argv = self.peer.command(self.settings.tcpdump, "-Z", "nobody", "-p", "-n", "-U", "--immediate-mode", "-s", "128",
                                     "-c", str(CAPTURE_LIMIT), "-i", self.link, "-w", "-", "ip or ip6")
            self.process = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.PIPE,
                                            env=self.settings.env(), bufsize=0)
        try:
            if "listening on" not in read_line(self.process.stderr, self.link):
                raise RuntimeError(f"tcpdump did not start on {self.link}")
        except BaseException:
            stop(self.process)
            self.process.stderr.close()
            raise
        return self

    def __exit__(self, *_):
        reached_limit = self.process.poll() is not None
        self.process.send_signal(signal.SIGINT)
        try:
            _, stderr = self.process.communicate(timeout=4)
        except subprocess.TimeoutExpired:
            stop(self.process)
            raise
        counts = capture_counts(stderr)
        self.path.with_suffix(".stats.json").write_text(json.dumps(counts) + "\n")
        if (reached_limit or self.process.returncode or counts["dropped by kernel"] != 0
                or counts["captured"] >= CAPTURE_LIMIT):
            raise RuntimeError(f"invalid capture on {self.link}: {stderr!r}")
        with self.path.open("rb") as source:
            result = run([self.settings.tcpdump, "-Z", "nobody", "-tt", "-nn", "-q", "-r", "-"],
                         stdin=source, env=self.settings.env(), text=True)
        self.packets = list(parse_packets(result.stdout))
        if len(self.packets) != counts["captured"]:
            raise RuntimeError(f"decoded packet count differs from capture on {self.link}")

    def contains(self, source=None, sport=None, destination=None, dport=None):
        query = source, sport, destination, dport
        return any(all(expected is None or expected == actual for expected, actual in zip(query, packet))
                   for packet in self.packets)


def make_suite(settings, supervisor, case):
    # The established Manager IPC harness initializes its paths from argv at import.
    prior = sys.argv
    try:
        sys.argv = [str(SCRIPT), *map(str, (settings.manager, settings.agent, settings.hardware))]
        from net_agent_test import NetAgentProcessHarness
    finally:
        sys.argv = prior

    class FirewallPackets(NetAgentProcessHarness):
        def setUp(self):
            super().setUp()
            self.network = self.base / "network.json"
            self.resolver = self.base / "dns"
            self.resolver.mkdir(mode=0o700)
            self.lab = Lab(settings.dhcp_tools, self.base, supervisor, secrets.token_hex(16))
            self.lab.__enter__()
            self.addCleanup(self.lab.__exit__)
            self.wan = Peer(settings, self.lab.peer, namespace(f"/proc/{self.lab.peer.pid}/ns/net"), supervisor, self.lab.dut)
            self.addCleanup(self.wan.close)

            runner = start_worker([UNSHARE, "--net", "--", sys.executable, "-B", SCRIPT, "--hold-lan"])
            self.addCleanup(stop_worker, runner)
            lan_id = tuple(json.loads(read_line(runner.stdout, "LAN namespace")))
            self.lan = Peer(settings, runner, lan_id, supervisor, self.lab.dut)
            self.addCleanup(self.lan.close)
            self.lan.command(IP)
            self.lab.ip("link", "add", LAN_RELAY, "type", "veth", "peer", "name", LAN_HOST, "netns", str(runner.pid))
            self.addCleanup(self.remove_relay)
            self.lab.ip("link", "set", "dev", LAN_RELAY, "up")
            # Preserve the exact NT02 LAN veth identity. A fixture-only L2 relay brings frames from the LAN namespace.
            for source, target in ((LAN_PEER, LAN_RELAY), (LAN_RELAY, LAN_PEER)):
                guard(self.lab.dut, supervisor)
                run([settings.tc, "qdisc", "add", "dev", source, "ingress"])
                run([settings.tc, "filter", "add", "dev", source, "ingress", "matchall", "action", "mirred",
                     "egress", "redirect", "dev", target])
            self.lan.ip("addr", "add", f"{LAN_IP}/24", "dev", LAN_HOST)
            self.lan.ip("link", "set", "dev", LAN_HOST, "up")
            self.lan.ip("route", "add", "default", "via", "198.51.100.2")
            for address in (NAT_HOST, ROUTED_HOST, PROTECTED):
                self.wan.ip("addr", "add", f"{address}/32", "dev", PEER)
            self.wan.ip("route", "add", "198.51.100.0/24", "via", WAN_STATIC)
            self.server(self.wan, f"{NAT_HOST}:443", f"{NAT_HOST}:445", f"{ROUTED_HOST}:444", f"{PROTECTED}:443")
            self.server(None, "0.0.0.0:8443")

        def remove_relay(self):
            self.lab.ip("link", "del", "dev", LAN_RELAY)

        def save_evidence(self, name):
            directory = os.environ.get("SBK_NT03_EVIDENCE")
            if directory:
                target = Path(directory).resolve() / self._testMethodName
                target.mkdir(parents=True, exist_ok=True)
                for suffix in ("pcap", "stats.json"):
                    for path in self.base.glob(f"{name}-*.{suffix}"):
                        shutil.copyfile(path, target / path.name)

        @contextmanager
        def capture(self, name):
            try:
                with ExitStack() as stack:
                    lan = stack.enter_context(Capture(settings, self.lan, LAN_HOST, self.base / f"{name}-lan.pcap"))
                    wan = stack.enter_context(Capture(settings, self.wan, PEER, self.base / f"{name}-wan.pcap"))
                    yield lan, wan
            finally:
                self.save_evidence(name)

        def server(self, peer, *endpoints):
            argv = [sys.executable, "-B", SCRIPT, "--echo", *endpoints]
            child = start_worker(peer.command(*argv) if peer else argv)
            self.addCleanup(stop_worker, child)
            self.assertEqual(read_line(child.stdout, "TCP echo"), "ready")

        def connection(self, peer, address, port, source):
            argv = [sys.executable, "-B", SCRIPT, "--stream", address, str(port), str(source)]
            child = start_worker(peer.command(*argv) if peer else argv)
            self.addCleanup(stop_worker, child)
            return child, read_line(child.stdout, f"TCP {address}:{port}")

        def request(self, peer, address, port, source, expected):
            child, result = self.connection(peer, address, port, source)
            try:
                if expected is None:
                    self.assertTrue(result.startswith("blocked "), result)
                else:
                    self.assertEqual(result, "connected")
                    send(child, "send")
                    self.assertEqual(read_line(child.stdout, "echo reply"), expected)
            finally:
                stop_worker(child)

        def manager(self, source="static-2eth.json", dns=False):
            value = json.loads((FIXTURES / source).read_text())
            if dns:
                value["ethernet"][0]["ipv4"]["dns"] = ["192.0.2.1"]
            self.network.write_text(json.dumps(value))
            child = self.start(settings.manager, "serve", self.endpoint, self.keys, self.store, self.network)
            self.event(child, "listening")
            return child

        def agent(self, mode="dhcp", nft=None, policy=POLICY):
            client, _ = tools(settings.dhcp_tools)
            argv = (settings.agent, self.endpoint, self.keys, settings.hardware, mode, *self.lab.dut, *supervisor,
                    self.lab.tag, self.lab.peer_fd, self.lab.peer_index, client, self.lab.hook, self.resolver,
                    "--firewall", policy, nft or settings.nft, settings.nft_lib or "")
            child = subprocess.Popen(list(map(str, argv)), pass_fds=(self.lab.peer_fd,), stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            self.addCleanup(self.cleanup_child, child)
            self.event(child, "registered")
            return child

        def applied(self, manager, agent, revision):
            self.assertEqual(self.event(agent, "applied", 12)["revision"], revision)
            state = self.command(manager, "status", "status")
            self.assertEqual(state["revision"], revision)
            self.assertTrue(state["applied"])
            self.assertFalse(state["confirmed"])
            print(f"NT03 {self._testMethodName}: Manager recorded applied receipt for revision {revision}", flush=True)

        def save(self, manager, change):
            value = json.loads(self.network.read_text())
            change(value["ethernet"])
            self.network.write_text(json.dumps(value))
            self.assertTrue(self.command(manager, "save-fixture", "save")["saved"])

        def signal_dhcp(self, agent, pid, number, wait=False):
            process = os.pidfd_open(pid)
            try:
                self.assertEqual(namespace(f"/proc/{pid}/ns/net"), self.lab.dut)
                self.assertIn(f"PPid:\t{agent.pid}\n", Path(f"/proc/{pid}/status").read_text())
                signal.pidfd_send_signal(process, number)
                if wait:
                    self.assertTrue(select.select([process], [], [], 2)[0], "DHCP child did not exit")
            finally:
                os.close(process)

        def check_nat(self, name, address, port):
            with self.capture(name) as (lan, wan):
                self.request(self.lan, NAT_HOST, 443, port, address)
            self.assertTrue(lan.contains(LAN_IP, port, NAT_HOST, 443), lan.packets)
            self.assertTrue(wan.contains(address, destination=NAT_HOST, dport=443), wan.packets)
            self.assertFalse(wan.contains(LAN_IP, destination=NAT_HOST, dport=443), wan.packets)

        def wait_forwarding(self, expected):
            path = Path("/proc/sys/net/ipv4/ip_forward")
            deadline = time.monotonic() + 3
            while path.read_text().strip() != expected:
                if time.monotonic() >= deadline:
                    self.fail(f"IPv4 forwarding did not reach {expected}")
                time.sleep(0.01)

        def nft_with_read_failure(self, flag):
            wrapper = self.base / "nft-readback-once"
            wrapper.write_text(
                f"#!{sys.executable}\n"
                "import os, sys\n"
                "from pathlib import Path\n"
                f"flag = Path({str(flag)!r})\n"
                "if sys.argv[1:] == ['-j', '-s', '-n', 'list', 'ruleset'] and flag.exists():\n"
                "    flag.unlink()\n"
                "    sys.exit(1)\n"
                f"nft = {str(settings.nft)!r}\n"
                "os.execv(nft, [nft, *sys.argv[1:]])\n"
            )
            wrapper.chmod(0o700)
            return wrapper

        def test_static_matrix_and_tcp_revocation(self):
            read_failure = self.base / "fail-next-readback"
            manager, agent = self.manager(), self.agent(nft=self.nft_with_read_failure(read_failure))
            self.apply(manager)
            self.applied(manager, agent, 1)
            mac = ip_json("link", "show", "dev", LAN)[0]["address"]
            self.lan.ip("-6", "addr", "add", f"{LAN_V6}/64", "dev", LAN_HOST, "nodad")
            self.lan.ip("-6", "neigh", "replace", "2001:db8:2::1", "lladdr", mac, "dev", LAN_HOST, "nud", "permanent")
            self.lan.ip("-6", "route", "add", "2001:db8:3::/64", "via", "2001:db8:2::1", "dev", LAN_HOST)
            self.assertEqual(ip_json("-4", "route", "get", PROTECTED)[0]["dev"], WAN)
            self.assertEqual(Path(f"/proc/sys/net/ipv6/conf/{LAN}/disable_ipv6").read_text().strip(), "1")
            with self.capture("static-matrix") as (lan, wan):
                old, result = self.connection(self.lan, NAT_HOST, 443, 42001)
                self.assertEqual(result, "connected")
                send(old, "send")
                self.assertEqual(read_line(old.stdout, "pre-revoke TCP"), WAN_STATIC)
                self.request(self.lan, ROUTED_HOST, 444, 42002, LAN_IP)
                self.request(self.lan, "198.51.100.2", 8443, 42003, LAN_IP)
                self.request(self.wan, WAN_STATIC, 8443, 42004, None)
                self.request(self.wan, LAN_IP, 8443, 42005, None)
                self.request(self.lan, NAT_HOST, 445, 42006, None)
                self.request(self.lan, PROTECTED, 443, 42007, None)
                self.request(None, PROTECTED, 443, 42008, None)
                run(self.lan.command(sys.executable, "-B", SCRIPT, "--ipv6"))
            self.assertTrue(lan.contains(LAN_IP, 42001, NAT_HOST, 443), lan.packets)
            self.assertTrue(wan.contains(WAN_STATIC, destination=NAT_HOST, dport=443), wan.packets)
            self.assertTrue(lan.contains(LAN_IP, 42002, ROUTED_HOST, 444), lan.packets)
            self.assertTrue(wan.contains(LAN_IP, 42002, ROUTED_HOST, 444), wan.packets)
            self.assertTrue(lan.contains(LAN_IP, 42003, "198.51.100.2", 8443), lan.packets)
            self.assertTrue(wan.contains(sport=42004, destination=WAN_STATIC, dport=8443), wan.packets)
            self.assertFalse(wan.contains(WAN_STATIC, 8443, dport=42004), wan.packets)
            self.assertTrue(wan.contains(sport=42005, destination=LAN_IP, dport=8443), wan.packets)
            self.assertFalse(lan.contains(sport=42005, destination=LAN_IP, dport=8443), lan.packets)
            self.assertTrue(lan.contains(LAN_IP, 42006, NAT_HOST, 445), lan.packets)
            self.assertFalse(wan.contains(destination=NAT_HOST, dport=445), wan.packets)
            self.assertTrue(lan.contains(LAN_IP, 42007, PROTECTED, 443), lan.packets)
            self.assertFalse(wan.contains(destination=PROTECTED), wan.packets)
            self.assertTrue(lan.contains(LAN_V6, 42100, TEST_V6, 443), lan.packets)
            self.assertFalse(wan.contains(destination=TEST_V6), wan.packets)

            self.save(manager, lambda ports: ports[1]["ipv4"].update(address="198.51.100.3"))
            self.apply(manager)
            self.applied(manager, agent, 2)
            self.lan.ip("route", "replace", "default", "via", "198.51.100.3")
            with self.capture("revoke") as (lan, wan):
                send(old, "send")
                self.assertTrue(read_line(old.stdout, "post-revoke TCP").startswith("blocked "))
            self.assertTrue(lan.contains(LAN_IP, 42001, NAT_HOST, 443), lan.packets)
            self.assertFalse(wan.contains(destination=NAT_HOST, dport=443), wan.packets)
            self.check_nat("new-flow", WAN_STATIC, 42009)
            read_failure.touch()
            self.wait_forwarding("0")
            self.assertFalse(read_failure.exists())
            self.wait_forwarding("1")
            self.check_nat("readback-recovered", WAN_STATIC, 42010)
            print("NT03 transient readback: forwarding closed and NAT recovered without apply", flush=True)
            self.finish(agent)
            self.finish(manager)

        def test_dhcp_renew_and_loss(self):
            self.wan.ip("route", "replace", "198.51.100.0/24", "via", WAN_LEASE)
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start-long", "started")
            manager, agent = self.manager("dhcp-2eth.json"), self.agent("dhcp-renew-during-reapply")
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            read_lifetime = lambda: ip_json("-4", "addr", "show", "dev", WAN)[0]["addr_info"][0]["valid_life_time"]
            self.assertGreater(read_lifetime(), 200)
            self.assertEqual(dns_lookup(self.resolver / "resolv.conf"), "192.0.2.53")
            self.check_nat("lease", WAN_LEASE, 42201)
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start", "started")
            self.apply(manager)
            self.event(agent, "reapply_receipt_pending")
            self.signal_dhcp(agent, pid, signal.SIGUSR1)
            self.assertEqual(self.event(agent, "lease_renewed")["revision"], 1)
            self.assertLessEqual(read_lifetime(), 120)
            self.assertEqual(Path("/proc/sys/net/ipv4/ip_forward").read_text().strip(), "0")
            self.send(agent, "release")
            self.event(agent, "fenced")
            self.wait_forwarding("1")
            self.check_nat("renew", WAN_LEASE, 42202)
            print("NT03 shorter DHCP lease during reapply: forwarding closed, then NAT recovered", flush=True)
            self.signal_dhcp(agent, pid, signal.SIGKILL)
            self.assertEqual(self.event(agent, "lease_lost")["revision"], 1)
            self.assertEqual(ip_json("-4", "route", "show", "default"), [])
            self.assertFalse((self.resolver / "resolv.conf").exists())
            with self.capture("loss") as (lan, wan):
                self.request(self.lan, NAT_HOST, 443, 42203, None)
            self.assertTrue(lan.contains(LAN_IP, 42203, NAT_HOST, 443), lan.packets)
            self.assertFalse(wan.contains(destination=NAT_HOST, dport=443), wan.packets)
            self.finish(agent)
            self.finish(manager)

        def test_rollback_and_restart(self):
            manager, agent = self.manager(dns=True), self.agent("dhcp-dns-fail-second")
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.check_nat("baseline", WAN_STATIC, 42301)
            self.save(manager, lambda ports: ports[0]["ipv4"].update(address="192.0.2.3", dns=["192.0.2.53"]))
            self.apply(manager)
            self.event(agent, "dns_written")
            with self.capture("pending") as (lan, wan):
                self.request(self.lan, NAT_HOST, 443, 42302, None)
            self.assertTrue(lan.contains(LAN_IP, 42302, NAT_HOST, 443), lan.packets)
            self.assertFalse(wan.contains(destination=NAT_HOST, dport=443), wan.packets)
            self.send(agent, "release")
            event = self.event(agent, "failed", 12)
            self.assertEqual((event["revision"], event["restore"]), (2, "restored"))
            self.assertTrue(self.command(manager, "status", "status")["failed"])
            self.check_nat("restored", WAN_STATIC, 42303)
            self.finish(agent)
            agent = self.agent()
            self.apply(manager)
            self.applied(manager, agent, 2)
            self.check_nat("restart", "192.0.2.3", 42304)
            self.finish(agent)
            self.finish(manager)
            self.check_readback_admission()

        def nft(self, *args, **options):
            guard(self.lab.dut, supervisor)
            return run([settings.nft, *args], env=settings.env(), **options).stdout

        def firewalls(self):
            return json.loads(self.nft("-j", "-s", "-n", "list", "ruleset"))["nftables"][1:]

        def test_receipt_and_shutdown_retry(self):
            def ipv4_state():
                return ip_json("link", "show"), ip_json("-4", "addr", "show"), ip_json("-4", "route", "show", "table", "all")

            baseline = ipv4_state()
            agent = self.agent("dhcp-admission-loss")
            self.send(agent, "apply")
            dhcp_pid = self.event(agent, "discovering")["pid"]
            self.event(agent, "checkpoint_applied")
            self.command(agent, "reapply", "reapply_admitted")
            self.signal_dhcp(agent, dhcp_pid, signal.SIGKILL, wait=True)
            self.command(agent, "lease-exited", "late_ack_checked")
            self.finish(agent)
            self.assertEqual(ipv4_state(), baseline)
            self.assertEqual(self.firewalls(), [])
            print("NT03 lease withdrawal vetoed admission and a late ACK preserved the rollback baseline", flush=True)

            read_failure = self.base / "fail-shutdown-readback"
            agent = self.agent("dhcp-shutdown-read-retry", nft=self.nft_with_read_failure(read_failure))
            self.command(agent, "apply", "checkpoint_applied")
            self.assertTrue(ip_json("-4", "route", "show", "default"))
            self.assertTrue((self.resolver / "resolv.conf").exists())
            read_failure.touch()
            self.finish(agent)
            self.assertFalse(read_failure.exists())
            self.assertFalse((self.resolver / "resolv.conf").exists())
            self.assertEqual(ipv4_state(), baseline)
            self.assertEqual(self.firewalls(), [])
            print("NT03 shutdown retried a transient read and restored routes, resolver and ruleset", flush=True)

        def test_deny_audit_and_recovery(self):
            manager = self.manager()
            agent = self.agent(policy=FIXTURES / "nt03-firewall-deny-v1.json")
            self.apply(manager)
            self.applied(manager, agent, 1)
            guard(self.lab.dut, supervisor)
            Path("/proc/sys/net/ipv4/ip_forward").write_text("1\n")
            self.assertEqual(self.event(agent, "preflight")["reason"], "firewall_refresh_failed")
            self.wait_forwarding("0")
            self.finish(agent)
            print("NT03 deny-only audit detected and corrected forwarding drift", flush=True)

            agent = self.agent()
            self.apply(manager)
            self.applied(manager, agent, 1)
            batch = ("add table inet foreign_recovery\n"
                     "add chain inet foreign_recovery stopped { type filter hook forward priority 20; policy drop; }\n"
                     "add chain inet foreign_recovery idle\n")
            batch += "add rule inet foreign_recovery idle counter\n" * 1025
            self.nft("-f", "-", input=batch, text=True)
            self.addCleanup(self.nft, "delete", "table", "inet", "foreign_recovery")
            foreign = json.loads(self.nft("-j", "-s", "-n", "list", "table", "inet", "foreign_recovery"))
            self.assertGreater(len(foreign["nftables"]), 1024)
            self.assertEqual(self.event(agent, "preflight")["reason"], "firewall_refresh_failed")
            live_marks = [item["set"] for item in self.firewalls() if item.get("set", {}).get("name") == "live_marks"]
            self.assertEqual(len(live_marks), 1)
            self.assertFalse(live_marks[0].get("elem"))
            self.wait_forwarding("0")
            self.finish(agent)
            self.finish(manager)
            self.assertEqual(self.firewalls(), foreign["nftables"][1:])
            print("NT03 recovery closed the owned gate and preserved the foreign ruleset", flush=True)

        def check_readback_admission(self):
            # Ordinary, unhooked rules share the readback budget but are not owned by net-agent.
            batch = "add table inet foreign_fixture\nadd chain inet foreign_fixture idle\n"
            batch += "".join(f'add rule inet foreign_fixture idle counter comment "{i:03d}-{"x" * 96}"\n'
                             for i in range(160))
            self.nft("-f", "-", input=batch, text=True)
            self.addCleanup(self.nft, "delete", "table", "inet", "foreign_fixture")
            foreign = self.nft("-j", "-s", "-n", "list", "ruleset")
            self.assertLess(len(foreign), 256 * 1024)
            before = snapshot()

            value = json.loads(POLICY.read_text())
            value["local"] = [dict(value["local"][0], destination_port=8400 + port) for port in range(32)]
            value["forwarding"] = [dict(value["forwarding"][0], destination_port=4400 + port) for port in range(32)]
            value["protected_destinations"] = [f"203.0.113.{128 + offset}/32" for offset in range(16)]
            policy = self.base / "full-policy.json"
            policy.write_text(json.dumps(value))
            manager, agent = self.manager(), self.agent(policy=policy)
            self.apply(manager)
            self.assertEqual(self.event(agent, "preflight")["reason"], "firewall_preflight")
            failure = self.event(agent, "failed")
            self.assertEqual((failure["writes"], failure["restore"]), (0, "not_needed"))
            self.assertEqual((snapshot(), self.nft("-j", "-s", "-n", "list", "ruleset")), (before, foreign))
            self.assertEqual(Path("/proc/sys/net/ipv4/ip_forward").read_text().strip(), "0")
            self.finish(agent)
            self.finish(manager)
            print(f"NT03 readback admission: policy rejected before writes with {len(foreign)} foreign bytes",
                  flush=True)

    return unittest.TestSuite([FirewallPackets(case)])


def system_snapshot(settings):
    deadline = time.monotonic() + SNAPSHOT_BUDGET

    def read(argv, **kwargs):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise RuntimeError("supervisor snapshot exceeded its deadline")
        return run(argv, timeout=remaining, **kwargs).stdout

    nft = read([settings.nft, "-j", "-s", "-n", "list", "ruleset"], env=settings.env(), text=True)
    network = tuple(json.loads(read([IP, "-j", *args])) for args in (
        ("link", "show"), ("addr", "show"), ("-4", "route", "show", "table", "all"), ("-6", "route", "show", "table", "all")))
    return network, nft, Path("/proc/sys/net/ipv4/ip_forward").read_bytes(), Path("/etc/resolv.conf").read_bytes()


def main(arguments):
    if arguments and arguments[0] in ("--hold-lan", "--echo", "--stream", "--ipv6"):
        worker(arguments[0], arguments[1:])
        return 0
    dut = bool(arguments and arguments[0] == "--dut")
    paths = arguments[4:] if dut else arguments
    if len(paths) != 5:
        raise RuntimeError("expected DHCP tools, capture tools, Manager, net-agent and hardware paths")
    if not dut and os.geteuid() != 0:
        print("NT03 packet matrix skipped: namespace and packet capture privileges are required", flush=True)
        return SKIP
    settings = find_settings(paths)
    if not settings:
        print("NT03 packet matrix skipped: missing nft/tcpdump, iproute2 or DHCP fixture tools", flush=True)
        return SKIP
    if dut:
        supervisor = tuple(map(int, arguments[1:3]))
        guard(namespace(), supervisor)
        signal.signal(signal.SIGTERM, interrupt_fixture)
        if [link["ifname"] for link in ip_json("link", "show")] != ["lo"]:
            raise RuntimeError("refusing a populated gateway namespace")
        return 0 if unittest.TextTestRunner(verbosity=2).run(make_suite(settings, supervisor, arguments[3])).wasSuccessful() else 1

    deadline = time.monotonic() + SUPERVISOR_BUDGET
    case_deadline = deadline - (TERM_GRACE + KILL_GRACE + REAP_GRACE + SNAPSHOT_BUDGET)
    cancelled = False

    def cancel(_number, _frame):
        nonlocal cancelled
        cancelled = True

    signal.signal(signal.SIGTERM, cancel)
    probe = subprocess.run([UNSHARE, "--net", "--", "true"], capture_output=True, text=True, timeout=5)
    if probe.returncode and "Operation not permitted" in probe.stderr:
        print("NT03 packet matrix skipped: runner cannot create network namespaces", flush=True)
        return SKIP
    probe.check_returncode()
    nft_version = run([settings.nft, "--version"], env=settings.env(), text=True).stdout.strip()
    if not nft_version.startswith("nftables v1.0.9 "):
        print(f"NT03 packet matrix skipped: nft 1.0.9 required, found {nft_version}", flush=True)
        return SKIP
    print(nft_version, run([settings.tcpdump, "--version"], env=settings.env(), text=True).stdout.splitlines()[0], flush=True)
    print(f"NT03 packet policy SHA-256 {hashlib.sha256(POLICY.read_bytes()).hexdigest()}", flush=True)
    before = system_snapshot(settings)
    enable_subreaper()
    try:
        passed = 0
        for case in CASES:
            remaining = min(CASE_LIMIT, case_deadline - time.monotonic())
            if cancelled or remaining <= 0:
                break
            passed += run_case([UNSHARE, "--net", "--", sys.executable, "-B", SCRIPT, "--dut",
                                *map(str, namespace()), case, *paths], remaining, lambda: cancelled) == 0
        if cancelled:
            print("NT03 supervisor cancelled and reaped its case", flush=True)
        print(f"NT03 packet scenarios passed: {passed}/{len(CASES)}", flush=True)
        return 0 if not cancelled and passed == len(CASES) else 1
    finally:
        if system_snapshot(settings) != before:
            raise RuntimeError("supervisor network, firewall, forwarding or resolver changed")
        print("Supervisor network, firewall, forwarding and resolver unchanged", flush=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
