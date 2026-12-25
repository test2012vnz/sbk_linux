"""NT02 N3 fixture. Only the anonymous DUT and upstream namespaces may be modified."""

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
import unittest


SCRIPT = Path(__file__).resolve()
FIXTURES = SCRIPT.parents[1] / "fixtures/config/net-agent"
IP = shutil.which("ip")
UNSHARE = shutil.which("unshare")
WAN, PEER, LAN, LAN_PEER = "labeth0", "peerwan", "labeth1", "peerlan"
LAN_RELAY, LAN_CLIENT = "lanrelay", "lanclient"


def namespace(path="/proc/thread-self/ns/net"):
    st = os.stat(path)
    return st.st_dev, st.st_ino


def guard(target, *forbidden):
    if namespace() != target or target in (*forbidden, namespace("/proc/1/ns/net")):
        raise RuntimeError("refusing network write outside pinned test namespace")


def ip_json(*args):
    return json.loads(subprocess.check_output([IP, "-j", *args], timeout=4))


def snapshot():
    return tuple(ip_json(*args) for args in (("link", "show"), ("addr", "show"),
                 ("-4", "route", "show", "table", "all"), ("-6", "route", "show", "table", "all")))


def setup_veth(target, forbidden, name, tag):
    guard(target, *forbidden)
    subprocess.run([IP, "link", "set", "dev", name, "alias", f"sbk-net-agent:{tag}:{name}"],
                   check=True, timeout=4)
    Path(f"/proc/sys/net/ipv6/conf/{name}/disable_ipv6").write_text("1\n")


def ip_write(target, forbidden, *args):
    guard(target, *forbidden)
    subprocess.run([IP, *args], check=True, timeout=4)


def tools(root):
    return root / "busybox/usr/bin/busybox", root / "dnsmasq/usr/sbin/dnsmasq"


def upstream(root, base, tag, supervisor, dut):
    here = namespace()
    forbidden = (supervisor, dut)
    guard(here, *forbidden)
    if [link["ifname"] for link in ip_json("link", "show")] != ["lo"]:
        raise RuntimeError("upstream namespace not empty")
    print(json.dumps(here), flush=True)
    if sys.stdin.readline().strip() != "configure":
        return
    if ip_json("link", "show", "dev", PEER)[0]["ifalias"] != f"sbk-net-agent:{tag}:{PEER}":
        raise RuntimeError("upstream peer identity mismatch")
    setup_veth(here, forbidden, PEER, tag)
    ip_write(here, forbidden, "addr", "add", "192.0.2.1/24", "dev", PEER)
    ip_write(here, forbidden, "link", "set", "dev", PEER, "up")
    _, dnsmasq = tools(root)
    triplet = f"{os.uname().machine}-linux-gnu"
    env = {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "LD_LIBRARY_PATH":
           str(root / "support/usr/lib" / triplet)}
    range_option = "--dhcp-range=192.0.2.20,192.0.2.20,255.255.255.0,"
    argv = [dnsmasq, "--conf-file=/dev/null", "--keep-in-foreground", "--user=root", "--no-hosts",
            "--no-resolv", "--bind-interfaces", f"--interface={PEER}", "--except-interface=lo",
            "--listen-address=192.0.2.1", "--host-record=n3.test,192.0.2.53", "--dhcp-no-override",
            "--dhcp-option=3,192.0.2.1",
            "--dhcp-option=6,192.0.2.1", "--no-ping", "--log-dhcp", "--log-facility=-",
            f"--dhcp-leasefile={base / 'server.leases'}", f"--pid-file={base / 'dnsmasq.pid'}"]
    server = None
    with (base / "dnsmasq.log").open("wb") as log:
        try:
            for command in sys.stdin:
                command = command.strip()
                if command in ("start", "start-long", "start-alt-dns") and server is None:
                    guard(here, *forbidden)
                    duration = "4m" if command == "start-long" else "2m"
                    server_args = argv if command != "start-alt-dns" else [
                        "--dhcp-option=6,192.0.2.1,192.0.2.54" if arg == "--dhcp-option=6,192.0.2.1" else arg
                        for arg in argv
                    ]
                    server = subprocess.Popen([*server_args, range_option + duration], env=env,
                                              stdin=subprocess.DEVNULL, stdout=log, stderr=log)
                    deadline = time.monotonic() + 4
                    while time.monotonic() < deadline:
                        if server.poll() is not None:
                            raise RuntimeError((base / "dnsmasq.log").read_text())
                        sockets = subprocess.check_output(["ss", "-lunH"], timeout=2)
                        if b"192.0.2.1:53 " in sockets and b":67 " in sockets:
                            print("started", flush=True)
                            break
                        time.sleep(0.03)
                    else:
                        raise RuntimeError((base / "dnsmasq.log").read_text())
                elif command == "stop" and server is not None:
                    stop(server)
                    server = None
                    print("stopped", flush=True)
                elif command == "duplicate":
                    ip_write(here, forbidden, "addr", "add", "192.0.2.20/24", "dev", PEER)
                    print("duplicate", flush=True)
                elif command == "setup-lan-client":
                    if ip_json("link", "show", "dev", LAN_CLIENT)[0]["ifalias"] != f"sbk-net-agent:{tag}:{LAN_CLIENT}":
                        raise RuntimeError("LAN peer identity mismatch")
                    ip_write(here, forbidden, "addr", "add", "198.51.100.1/24", "dev", LAN_CLIENT)
                    ip_write(here, forbidden, "link", "set", "dev", LAN_CLIENT, "up")
                    print("lan-client-ready", flush=True)
                else:
                    raise RuntimeError(f"unexpected upstream command {command}")
        finally:
            if server is not None:
                stop(server)


def stop(child):
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=2)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait(timeout=2)


def nsid(fd):
    # RTM_GETNSID + NETNSA_FD on a fresh rtnetlink socket. This request performs no mutation.
    with socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, socket.NETLINK_ROUTE) as netlink:
        netlink.bind((0, 0))
        netlink.settimeout(2)
        port = netlink.getsockname()[0]
        netlink.sendto(struct.pack("=IHHIIBxxxHHi", 28, 90, 1, 1, port, 0, 8, 3, fd), (0, 0))
        raw, sender = netlink.recvfrom(1024)
    size, msg, _, seq, target = struct.unpack_from("=IHHII", raw)
    if (sender, seq, target, size) != ((0, 0), 1, port, len(raw)):
        raise RuntimeError("unexpected NSID response")
    if msg == 2:
        return None
    attr_len, attr_type, identity = struct.unpack_from("=HHi", raw, 20)
    if (msg, attr_len, attr_type) != (88, 8, 1):
        raise RuntimeError("malformed NSID response")
    return identity


class Lab:
    def __init__(self, root, base, supervisor, tag):
        self.root, self.base, self.supervisor, self.tag = root, base, supervisor, tag
        self.dut = namespace()
        self.peer = None
        self.peer_fd = None
        self.peer_index = None
        self.hook = base / "dhcp-event"

    def __enter__(self):
        argv = [UNSHARE, "--net", "--", sys.executable, "-B", SCRIPT, "--upstream",
                self.root, self.base, self.tag, *map(str, (*self.supervisor, *self.dut))]
        guard(self.dut, self.supervisor)
        self.peer = subprocess.Popen(argv, text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        try:
            self.prepare()
        except BaseException:
            self.__exit__()
            raise
        return self

    def prepare(self):
        upstream_id = tuple(json.loads(self.peer.stdout.readline()))
        if upstream_id in (self.dut, self.supervisor, namespace("/proc/1/ns/net")):
            raise RuntimeError("upstream namespace not isolated")
        ns_path = f"/proc/{self.peer.pid}/ns/net"
        self.peer_fd = os.open(ns_path, os.O_RDONLY | os.O_CLOEXEC)
        info = os.fstat(self.peer_fd)
        if (info.st_dev, info.st_ino) != upstream_id or namespace(ns_path) != upstream_id:
            raise RuntimeError("upstream namespace changed")
        for left, right in ((WAN, PEER), (LAN, LAN_PEER)):
            self.ip("link", "add", left, "type", "veth", "peer", "name", right)
            for name in (left, right):
                setup_veth(self.dut, (self.supervisor,), name, self.tag)
        self.ip("link", "set", "dev", LAN_PEER, "up")
        if namespace(ns_path) != upstream_id:
            raise RuntimeError("upstream namespace changed before veth move")
        self.ip("link", "set", "dev", PEER, "netns", str(self.peer.pid))
        self.peer.stdin.write("configure\n")
        self.peer.stdin.flush()
        self.peer_command("start", "started")
        wan = ip_json("link", "show", "dev", WAN)[0]
        self.peer_index = wan["link_index"]
        peer_nsid = nsid(self.peer_fd)
        with os.fdopen(os.open(ns_path, os.O_RDONLY), "rb") as same_peer:
            if nsid(same_peer.fileno()) != peer_nsid:
                raise RuntimeError("unstable NSID for pinned peer")
        with os.fdopen(os.open("/proc/1/ns/net", os.O_RDONLY), "rb") as init:
            if peer_nsid is None or peer_nsid < 0 or wan["link_netnsid"] != peer_nsid or nsid(init.fileno()) == peer_nsid:
                raise RuntimeError("wrong peer namespace mapping")
        for name in (WAN, LAN):
            self.ip("link", "set", "dev", name, "up")
            self.ip("link", "set", "dev", name, "down")
        # BusyBox execs the hook. A Windows checkout can add CR to its shebang.
        hook_source = (FIXTURES / "dhcp_event.py").read_bytes()
        self.hook.write_bytes(hook_source.replace(b"\r\n", b"\n"))
        self.hook.chmod(0o500)
        print(f"pinned DUT {self.dut}, upstream {upstream_id}, nsid {peer_nsid}", flush=True)

    def __exit__(self, *_):
        try:
            # The upstream namespace still pins the peer while we remove the pair.
            for item in ip_json("link", "show"):
                name = item["ifname"]
                if name in (WAN, LAN, LAN_RELAY) and item.get("ifalias") == f"sbk-net-agent:{self.tag}:{name}":
                    self.ip("link", "del", "dev", name)
        finally:
            try:
                if self.peer is not None:
                    self.peer.stdin.close()
                    try:
                        self.peer.wait(timeout=4)
                    except subprocess.TimeoutExpired:
                        stop(self.peer)
                    self.peer.stdout.close()
            finally:
                if self.peer_fd is not None:
                    os.close(self.peer_fd)

    def ip(self, *args):
        ip_write(self.dut, (self.supervisor,), *args)

    def peer_command(self, command, expected):
        self.peer.stdin.write(command + "\n")
        self.peer.stdin.flush()
        actual = self.peer.stdout.readline().strip()
        if actual != expected:
            log = self.base / "dnsmasq.log"
            raise RuntimeError(f"upstream {command}: {actual}\n{log.read_text() if log.exists() else ''}")


def with_client(lab, check):
    """Use the exact bounded hook intended for the agent, with no external default script."""
    receive, send = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    fault = os.eventfd(0, os.EFD_CLOEXEC | os.EFD_NONBLOCK)
    lab.ip("link", "set", "dev", WAN, "up")
    env = {"PATH": "/usr/bin:/bin", "LC_ALL": "C", "SBK_DHCP_EVENT_FD": str(send.fileno()),
           "SBK_DHCP_FAULT_FD": str(fault)}
    busybox, _ = tools(lab.root)
    guard(lab.dut, lab.supervisor)
    with (lab.base / "udhcpc.log").open("wb") as log:
        child = subprocess.Popen([busybox, "udhcpc", "-f", "-n", "-i", WAN, "-s", lab.hook,
                                  "-a250", "-t", "3", "-T", "1", "-o", "-O", "1", "-O", "3", "-O", "6"],
                                 env=env, pass_fds=(send.fileno(), fault), stderr=log, stdout=log)
        send.close()
        try:
            receive.settimeout(6)
            check(child, receive)
            try:
                os.eventfd_read(fault)
            except BlockingIOError:
                pass
            else:
                raise RuntimeError("lease hook reported lost event")
        except BaseException:
            print((lab.base / "udhcpc.log").read_text(), file=sys.stderr)
            print((lab.base / "dnsmasq.log").read_text(), file=sys.stderr)
            raise
        finally:
            stop(child)
            receive.close()
            os.close(fault)


def gate(lab):
    def verify(client, receive):
        def event(expected):
            data = json.loads(receive.recv(1024))
            if data["interface"] != WAN or data["event"] != expected:
                raise RuntimeError(f"expected {expected}: {data}")
            print(json.dumps(data), flush=True)
            return data

        event("deconfig")
        bound = event("bound")
        observed = ip_json("-4", "addr", "show", "dev", WAN)
        if bound["ip"] != "192.0.2.20" or bound["lease"] != "120" or \
                any(link["addr_info"] for link in observed):
            raise RuntimeError("unexpected lease or hook mutated the NIC")
        lab.ip("addr", "add", "192.0.2.20/24", "dev", WAN)
        client.send_signal(signal.SIGUSR1)
        renew = event("renew")
        if renew["time_ns"] <= bound["time_ns"] or renew["ip"] != bound["ip"]:
            raise RuntimeError("renewal metadata not ordered")
        client.send_signal(signal.SIGUSR2)
        event("deconfig")
        lab.ip("addr", "del", "192.0.2.20/24", "dev", WAN)

    with_client(lab, verify)
    lab.peer_command("duplicate", "duplicate")

    def conflict(client, receive):
        messages = []
        while frame := receive.recv(1024):
            messages.append(json.loads(frame)["event"])
        if client.wait(timeout=2) == 0 or "bound" in messages:
            raise RuntimeError(f"duplicate address was accepted: {messages}")
        print(f"duplicate address rejected without bound event: {messages}", flush=True)

    with_client(lab, conflict)
    print("N3.0 bound, renew, deconfig, ARP conflict and child teardown verified", flush=True)


def dns_lookup(path, expected=("192.0.2.1",)):
    servers = tuple(line.removeprefix("nameserver ") for line in path.read_text().splitlines())
    if servers != expected or not servers or servers[0] != "192.0.2.1":
        raise RuntimeError("refusing to query a resolver outside the fixture")
    resolver = servers[0]
    identifier = secrets.randbelow(65536)
    question = struct.pack("!HHHHHH", identifier, 0x100, 1, 0, 0, 0) + b"\x02n3\x04test\x00\x00\x01\x00\x01"
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as dns:
        dns.settimeout(2)
        dns.connect((resolver, 53))
        dns.sendall(question)
        reply = dns.recv(1024)
    response, flags, _, answers, _, _ = struct.unpack_from("!6H", reply)
    if response != identifier or flags & 0x800F != 0x8000 or answers != 1:
        raise RuntimeError(f"unexpected DNS fixture response {reply.hex()}")
    return socket.inet_ntoa(reply[-4:])


def run_integration(root, supervisor, tag, arguments):
    sys.argv = [str(SCRIPT), *arguments]
    from net_agent_test import AGENT, HARDWARE, MANAGER, NetAgentProcessHarness

    class NetworkDhcpProcess(NetAgentProcessHarness):
        def setUp(self):
            super().setUp()
            self.network = self.base / "network.json"
            shutil.copyfile(FIXTURES / "dhcp-2eth.json", self.network)
            self.dns_dir = self.base / "dns"
            self.dns_dir.mkdir(mode=0o700)
            self.resolver = self.dns_dir / "resolv.conf"
            self.lab = Lab(root, self.base, supervisor, tag)
            self.lab.__enter__()
            self.addCleanup(self.lab.__exit__)

        def manager(self):
            manager = self.start(MANAGER, "serve", self.endpoint, self.keys, self.store, self.network)
            self.event(manager, "listening")
            return manager

        def agent(self, mode="dhcp", peer_offset=0, hardware=HARDWARE):
            direct = mode == "dhcp-virtio"
            fd = -1 if direct else self.lab.peer_fd
            index = 0 if direct else self.lab.peer_index + peer_offset
            busybox, _ = tools(root)
            child = subprocess.Popen([str(arg) for arg in (AGENT, self.endpoint, self.keys, hardware,
                                     mode, *self.lab.dut, *supervisor, tag, fd, index,
                                     busybox, self.lab.hook, self.dns_dir)], pass_fds=() if direct else (fd,), stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            self.addCleanup(self.cleanup_child, child)
            self.event(child, "registered")
            return child

        @staticmethod
        def cleanup_child(child):
            if child.poll() is None and child.stdin and not child.stdin.closed:
                try:
                    child.communicate(input=b"quit\n", timeout=5)
                except (OSError, subprocess.TimeoutExpired):
                    pass
            NetAgentProcessHarness.cleanup_child(child)

        @staticmethod
        def addresses(interface):
            return {addr["local"]: addr for link in ip_json("-4", "addr", "show", "dev", interface)
                    for addr in link["addr_info"]}

        def assert_lease(self):
            address = self.addresses(WAN)["192.0.2.20"]
            self.assertEqual(address["prefixlen"], 24)
            self.assertTrue(0 < address["valid_life_time"] <= 120, address)
            self.assertEqual(self.addresses(LAN)["198.51.100.2"]["prefixlen"], 24)
            [route] = ip_json("-4", "route", "show", "default")
            self.assertEqual((route["dev"], route["gateway"], route["protocol"]), (WAN, "192.0.2.1", "dhcp"))
            self.assertEqual(dns_lookup(self.resolver), "192.0.2.53")
            self.assertIn("192.0.2.20", (self.base / "server.leases").read_text())

        def applied(self, manager, agent, revision):
            try:
                receipt = self.event(agent, "applied")
            except AssertionError as error:
                os.set_blocking(agent.stderr.fileno(), False)
                self.fail(f"{error}\n{agent.stderr.read()}\n{(self.base / 'dnsmasq.log').read_text()}")
            self.assertEqual(receipt["revision"], revision)
            status = self.command(manager, "status", "status")
            self.assertTrue(status["applied"])
            self.assertFalse(status["confirmed"])
            return receipt

        def assert_wan_lost(self):
            self.assertEqual(self.addresses(WAN), {})
            self.assertEqual(ip_json("-4", "route", "show", "default"), [])
            self.assertFalse(self.resolver.exists())

        def signal_client(self, agent, pid, sig):
            descriptor = os.pidfd_open(pid)
            try:
                self.assertEqual(namespace(f"/proc/{pid}/ns/net"), self.lab.dut)
                self.assertIn(f"PPid:\t{agent.pid}\n", Path(f"/proc/{pid}/status").read_text())
                signal.pidfd_send_signal(descriptor, sig)
            finally:
                os.close(descriptor)

        def save(self, manager, config):
            self.network.write_text(json.dumps(config))
            self.assertTrue(self.command(manager, "save-fixture", "save")["saved"])

        def test_wan_write_https(self):
            from concurrent.futures import ThreadPoolExecutor
            import ctypes

            source = SCRIPT.parents[2]
            sys.path.insert(0, str(source / "tests/pl10"))
            from https_test import Gateway

            self.lab.ip("link", "set", "dev", "lo", "up")
            # Keep the managed LAN veth identity intact. Relay frames at layer 2
            # into a separate namespace without enslaving the managed veth.
            self.lab.ip("link", "add", LAN_RELAY, "type", "veth", "peer", "name", LAN_CLIENT)
            for name in (LAN_RELAY, LAN_CLIENT):
                setup_veth(self.lab.dut, (self.lab.supervisor,), name, self.lab.tag)
            self.lab.ip("link", "set", "dev", LAN_CLIENT, "netns", str(self.lab.peer.pid))
            self.lab.ip("link", "set", "dev", LAN_RELAY, "up")
            for source_link, destination_link in ((LAN_PEER, LAN_RELAY), (LAN_RELAY, LAN_PEER)):
                guard(self.lab.dut, self.lab.supervisor)
                subprocess.run(["tc", "qdisc", "add", "dev", source_link, "clsact"], check=True, timeout=4)
                subprocess.run(["tc", "filter", "add", "dev", source_link, "ingress", "matchall", "action",
                                "mirred", "egress", "redirect", "dev", destination_link], check=True, timeout=4)
            self.lab.peer_command("setup-lan-client", "lan-client-ready")
            journal = self.base / "wan-journal"
            journal.mkdir(mode=0o700)
            for command in ("network-reader-key", "wan-writer-key"):
                subprocess.run([MANAGER, command, self.keys], check=True, timeout=5)

            def start_manager():
                owner = self.start(MANAGER, "serve-wan", self.endpoint, self.keys, self.store,
                                   self.keys / "network-web.public", self.keys / "wan-web.public",
                                   journal, self.network)
                self.event(owner, "listening")
                return owner

            manager = start_manager()
            subprocess.run([MANAGER, "probe-network-reader", self.endpoint, self.keys], check=True, timeout=12)
            agent = self.agent()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()

            def enter_peer():
                # setns only affects the client thread. Python 3.10 has no os.setns.
                if ctypes.CDLL(None, use_errno=True).setns(self.lab.peer_fd, 0) != 0:
                    raise OSError(ctypes.get_errno(), "LAN client setns")
                if namespace() != namespace(f"/proc/{self.lab.peer.pid}/ns/net"):
                    raise RuntimeError("LAN client started outside its peer namespace")

            client = ThreadPoolExecutor(max_workers=1, initializer=enter_peer)
            self.addCleanup(client.shutdown)

            class LanGateway(Gateway):
                def request(self, *args, **kwargs):
                    return client.submit(super().request, *args, **kwargs).result(timeout=5)

            web_root = self.base / "wan-web"
            web_root.mkdir(mode=0o700)

            def keys(name):
                return {"endpoint_directory": str(self.endpoint), "secret_key_file": str(self.keys / f"{name}.secret"),
                        "public_key_file": str(self.keys / f"{name}.public"), "server_key_file": str(self.keys / "server.public")}

            gateway = LanGateway(web_root, Path(os.environ["PL10_OBSERVED_WEB"]), Path(os.environ["PL10_OBSERVED_IPC"]),
                                 source, "", ttl=120, idle=90, start_runtime=False, host="198.51.100.2",
                                 lan_interface=LAN, wan_endpoint=keys("wan-web"), network_endpoint=keys("network-web"))
            self.addCleanup(gateway.close)
            path = "/api/v2/network/wan"
            reader, admin = gateway.login(), gateway.login("admin")
            static = {"port_id": "eth_wan", "ipv4": {"mode": "static", "address": "192.0.2.2", "prefix": 24,
                                                    "gateway": "192.0.2.1", "dns": ["192.0.2.1"]}}
            dhcp = {"port_id": "eth_wan", "ipv4": {"mode": "dhcp"}}

            def call(method="GET", cookie=None, body=None, headers=None, route=path):
                deadline = time.monotonic() + 5
                while True:
                    status, received, document = gateway.request(route, method, cookie, body, headers)
                    self.assertEqual(received["cache-control"], "no-store")
                    if status != 429:
                        return status, received, document
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.5)

            def get(revision, config, reconnect=False):
                deadline = time.monotonic() + 8
                while True:
                    status, headers, body = call(cookie=reader)
                    if not reconnect or status not in (503, 504) or time.monotonic() >= deadline:
                        break
                    time.sleep(0.5)
                self.assertEqual((status, body), (200, {**config, "revision": str(revision)}))
                return headers["etag"]

            def submit(tag, body, key, cookie=None, **headers):
                return call("POST", cookie or admin, body, {"If-Match": tag, "Idempotency-Key": key, **headers})

            def final(key, expected, candidate, restored=None, reconnect=False):
                route = f"{path}/operations/{key}"
                deadline = time.monotonic() + 26
                while True:
                    code, _, row = call(cookie=admin, route=route)
                    if reconnect and code in (503, 504):
                        self.assertLess(time.monotonic(), deadline, row)
                        time.sleep(0.55)
                        continue
                    self.assertEqual(code, 200, row)
                    if row["state"] == expected:
                        self.assertEqual(row, {"operation_id": key, "state": expected, "candidate_revision": candidate,
                                               "restored_revision": restored})
                        return
                    self.assertIn(row["state"], ("pending", "saved", "applying", "verifying", "rolling_back"))
                    self.assertLess(time.monotonic(), deadline, row)
                    time.sleep(0.55)

            tag1 = get(1, dhcp)
            first, failed, last, no_change = (secrets.token_hex(16) for _ in range(4))
            self.assertEqual(submit(tag1, static, first, cookie=reader)[0], 403)
            self.assertEqual(submit(tag1, static, first, Origin="https://invalid.test")[0], 403)
            self.assertEqual(call("POST", admin, static, {"Idempotency-Key": first})[0], 428)
            self.assertEqual(submit('"' + "1" * 64 + '"', static, first)[0], 412)
            invalid = {**static, "ipv4": {**static["ipv4"], "gateway": "203.0.113.1"}}
            self.assertEqual(submit(tag1, invalid, first)[0], 422)
            self.assertEqual(submit(tag1, dhcp, no_change)[2]["state"], "no_change")
            self.assertEqual(get(1, dhcp), tag1)
            code, headers, body = submit(tag1, static, first)
            self.assertIn(code, (200, 202), body)
            self.assertEqual(headers["location"], f"{path}/operations/{first}")
            self.assertEqual(call(cookie=reader, route=headers["location"])[0], 403)
            final(first, "confirmed", "2")
            self.assertIn("192.0.2.2", self.addresses(WAN))
            self.assertEqual(dns_lookup(self.resolver), "192.0.2.53")
            tag2 = get(2, static)
            self.assertNotEqual(tag1, tag2)
            self.assertEqual(submit(tag1, dhcp, last)[0], 412)
            self.assertEqual(submit(tag1, static, first)[2]["state"], "confirmed")
            self.assertEqual(submit(tag1, dhcp, first)[0], 409)

            self.lab.peer_command("stop", "stopped")
            self.assertIn(submit(tag2, dhcp, failed)[0], (200, 202))
            final(failed, "rolled_back", "3", "4")
            tag4 = get(4, static)
            self.assertIn("192.0.2.2", self.addresses(WAN))
            [route] = ip_json("-4", "route", "show", "default")
            self.assertEqual((route["dev"], route["gateway"]), (WAN, "192.0.2.1"))
            self.assertEqual(self.resolver.read_text().strip(), "nameserver 192.0.2.1")
            self.lab.peer_command("start", "started")
            self.assertEqual(dns_lookup(self.resolver), "192.0.2.53")
            self.assertIn(submit(tag4, dhcp, last)[0], (200, 202))
            final(last, "confirmed", "5")
            self.assert_lease()
            tag5 = get(5, dhcp)
            self.finish(manager)
            manager = start_manager()
            self.assertEqual(get(5, dhcp, reconnect=True), tag5)
            final(failed, "rolled_back", "3", "4")
            final(last, "confirmed", "5")

            self.event(agent, "registered")
            self.apply(manager)
            self.event(agent, "applied")
            self.assert_lease()
            to_static, interrupted, contender = (secrets.token_hex(16) for _ in range(3))
            self.assertIn(submit(tag5, static, to_static)[0], (200, 202))
            final(to_static, "confirmed", "6")
            tag6 = get(6, static)
            self.lab.peer_command("stop", "stopped")
            self.assertIn(submit(tag6, dhcp, interrupted)[0], (200, 202))
            self.assertGreater(self.event(agent, "discovering")["pid"], 0)
            self.assertEqual(submit(tag6, dhcp, contender)[0], 409)
            manager.kill()
            manager.wait(timeout=5)
            manager = start_manager()
            final(interrupted, "rolled_back", "7", "8", reconnect=True)
            get(8, static)
            self.assertIn("192.0.2.2", self.addresses(WAN))
            self.lab.peer_command("start", "started")
            self.assertEqual(dns_lookup(self.resolver), "192.0.2.53")
            print("verified LAN HTTPS, DHCP-static-DHCP, CAS/replay, and rollback including interrupted apply", flush=True)
            self.finish(agent)
            self.finish(manager)

        def test_wan_schema2_firewall(self):
            from network_wan_v2_scenario import exercise
            exercise(self, MANAGER, HARDWARE, tunnel=False)

        def test_wan_schema2_ipsec(self):
            from network_wan_v2_scenario import exercise
            exercise(self, MANAGER, HARDWARE, tunnel=True)

        def test_dhcp_dns_renew_idempotence_static_and_disable(self):
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            applied = self.applied(manager, agent, 1)
            self.assert_lease()
            self.apply(manager)
            self.assertEqual(self.applied(manager, agent, 1)["writes"], applied["writes"])
            self.signal_client(agent, pid, signal.SIGUSR1)
            renewed = self.event(agent, "lease_renewed")
            self.assertEqual((renewed["pid"], renewed["revision"]), (pid, 1))
            self.assert_lease()

            static = json.loads((FIXTURES / "static-2eth.json").read_text())
            static["ethernet"][0]["ipv4"]["dns"] = ["192.0.2.1"]
            for revision, config in enumerate((static, json.loads(self.network.read_text()),
                                                json.loads((FIXTURES / "disabled-2eth.json").read_text())), 2):
                self.save(manager, config)
                self.apply(manager)
                self.applied(manager, agent, revision)
                if revision == 2:
                    self.assertIn("192.0.2.2", self.addresses(WAN))
                    self.assertEqual(dns_lookup(self.resolver), "192.0.2.53")
                    deadline = time.monotonic() + 1
                    while Path(f"/proc/{pid}").exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    self.assertFalse(Path(f"/proc/{pid}").exists(), "replaced DHCP client was not reaped")
                elif revision == 3:
                    self.assert_lease()
                else:
                    self.assert_wan_lost()
                    self.assertNotIn("UP", ip_json("link", "show", "dev", WAN)[0]["flags"])
            self.finish(agent)
            self.finish(manager)

        def test_network_observed_https(self):
            source = SCRIPT.parents[2]
            sys.path.insert(0, str(source / "tests/pl10"))
            from https_test import Gateway

            self.lab.ip("link", "set", "dev", "lo", "up")
            subprocess.run([str(MANAGER), "network-reader-key", str(self.keys)], check=True, timeout=5)

            def start_manager():
                owner = self.start(MANAGER, "serve-network-read", self.endpoint, self.keys, self.store,
                                   self.keys / "network-web.public", HARDWARE.parent, self.network)
                self.event(owner, "listening")
                return owner

            manager = start_manager()
            subprocess.run([str(MANAGER), "probe-network-reader", str(self.endpoint), str(self.keys)], check=True, timeout=12)
            web_root = self.base / "web"
            web_root.mkdir(mode=0o700)
            gateway = Gateway(web_root, Path(os.environ["PL10_OBSERVED_WEB"]), Path(os.environ["PL10_OBSERVED_IPC"]),
                              source, "", ttl=120, idle=90, start_runtime=False,
                              network_endpoint={"endpoint_directory": str(self.endpoint),
                                                "secret_key_file": str(self.keys / "network-web.secret"),
                                                "public_key_file": str(self.keys / "network-web.public"),
                                                "server_key_file": str(self.keys / "server.public")})
            self.addCleanup(gateway.close)
            route = "/api/v2/network"
            self.assertEqual(gateway.request(route)[0], 401)
            denied = gateway.login("denied")
            self.assertEqual(gateway.request(route, cookie=denied)[0], 403)
            reader = gateway.login()

            def wait_for(predicate, timeout=8):
                deadline = time.monotonic() + timeout
                while True:
                    code, headers, body = gateway.request(route, cookie=reader)
                    self.assertEqual(headers["cache-control"], "no-store")
                    self.assertEqual(body["schema_version"], 2)
                    if code == 200 and predicate(body["snapshot"]):
                        return body["snapshot"]
                    self.assertIn(code, (200, 429, 503, 504), body)
                    self.assertLess(time.monotonic(), deadline, (code, body))
                    time.sleep(0.5)

            def observed_port(view, port_id):
                return next(row for row in view["observed_ipv4"]["ports"] if row["id"] == port_id)

            initial = wait_for(lambda view: view["observed_ipv4"]["state"] == "unavailable")
            self.assertIsNone(observed_port(initial, "eth_wan")["address"])
            agent = self.agent()
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            self.assert_lease()
            dhcp = wait_for(lambda view: observed_port(view, "eth_wan")["address"] == "192.0.2.20")
            self.assertEqual(observed_port(dhcp, "eth_wan"), {
                "id": "eth_wan", "state": "current", "address": "192.0.2.20", "prefix": 24, "gateway": "192.0.2.1"
            })
            self.assertEqual(observed_port(dhcp, "eth_lan")["address"], "198.51.100.2")
            self.assertEqual(dhcp["observed_ipv4"]["dns"]["servers"], ["192.0.2.1"])
            self.assertLess(int(dhcp["observed_ipv4"]["age_ns"]), 3_000_000_000)
            self.assertEqual(dhcp["observed_ipv4"]["dns"]["source_port_id"], "eth_wan")

            self.signal_client(agent, pid, signal.SIGUSR1)
            self.event(agent, "lease_renewed")
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start-alt-dns", "started")
            self.signal_client(agent, pid, signal.SIGUSR1)
            # NT02 withdraws a changed lease in the plain DHCP backend. A new
            # apply verifies the new resolver before the API can expose it.
            self.event(agent, "lease_lost")
            self.assert_wan_lost()
            transition = wait_for(lambda view: observed_port(view, "eth_wan")["address"] is None)
            self.assertIsNone(observed_port(transition, "eth_wan")["gateway"])
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            renewed = wait_for(lambda view: view["observed_ipv4"]["dns"]["servers"] == ["192.0.2.1", "192.0.2.54"])
            self.assertEqual(renewed["generation"], dhcp["generation"])
            self.assertEqual(dns_lookup(self.resolver, ("192.0.2.1", "192.0.2.54")), "192.0.2.53")

            self.signal_client(agent, pid, signal.SIGKILL)
            self.event(agent, "lease_lost")
            self.assert_wan_lost()
            lost = wait_for(lambda view: observed_port(view, "eth_wan")["address"] is None)
            self.assertIsNone(observed_port(lost, "eth_wan")["gateway"])
            self.assertNotIn("192.0.2.54", lost["observed_ipv4"]["dns"]["servers"] or [])

            static = json.loads((FIXTURES / "static-2eth.json").read_text())
            static["ethernet"][0]["ipv4"]["dns"] = ["192.0.2.1"]
            self.save(manager, static)
            pending = wait_for(lambda view: view["revision"] != dhcp["revision"])
            self.assertEqual(pending["observed_ipv4"]["state"], "unavailable")
            self.apply(manager)
            self.applied(manager, agent, 2)
            current = wait_for(lambda view: observed_port(view, "eth_wan")["address"] == "192.0.2.2")
            self.assertEqual(observed_port(current, "eth_wan")["gateway"], "192.0.2.1")
            self.lab.ip("-4", "route", "del", "default", "dev", WAN)
            drift = wait_for(lambda view: observed_port(view, "eth_wan")["state"] == "unavailable")
            self.assertIsNone(observed_port(drift, "eth_wan")["gateway"])
            self.assertIsNone(drift["observed_ipv4"]["dns"]["servers"])
            self.lab.ip("-4", "route", "add", "default", "via", "192.0.2.1", "dev", WAN, "proto", "static")
            wait_for(lambda view: observed_port(view, "eth_wan")["gateway"] == "192.0.2.1")

            gateway.close()
            gateway.start_web()
            reader = gateway.login()
            after_web_restart = wait_for(lambda view: observed_port(view, "eth_wan")["address"] == "192.0.2.2")
            self.assertEqual(after_web_restart["generation"], current["generation"])
            agent.send_signal(signal.SIGSTOP)
            try:
                stopped = wait_for(lambda view: view["observed_ipv4"]["state"] in ("stale", "unavailable"), timeout=7)
                self.assertEqual(stopped["revision"], current["revision"])
                self.assertIsNone(observed_port(stopped, "eth_wan")["address"])
            finally:
                agent.send_signal(signal.SIGCONT)
            self.finish(agent)
            paused = wait_for(lambda view: view["observed_ipv4"]["state"] == "unavailable")
            self.assertEqual(paused["generation"], current["generation"])
            self.finish(manager)
            time.sleep(0.55)
            self.assertIn(gateway.request(route, cookie=reader)[0], (503, 504))
            manager = start_manager()
            different_inventory = self.base / "hardware-mismatch.json"
            inventory = json.loads(HARDWARE.read_text())
            inventory["profile_revision"] += 1
            different_inventory.write_text(json.dumps(inventory))
            different = self.agent(hardware=different_inventory)
            self.apply(manager)
            self.event(different, "failed")
            no_match = wait_for(lambda view: view["apply_phase"] == "failed")
            self.assertEqual(no_match["observed_ipv4"]["state"], "unavailable")
            self.finish(different)
            agent = self.agent()
            self.apply(manager)
            self.applied(manager, agent, 2)
            recovered = wait_for(lambda view: observed_port(view, "eth_wan")["address"] == "192.0.2.2")
            self.assertEqual(recovered["generation"], current["generation"])
            time.sleep(0.55)
            code, _, legacy = gateway.request("/api/v1/network", cookie=reader)
            self.assertEqual(code, 200)
            self.assertEqual(legacy["snapshot"]["observed_ipv4"], {"state": "unavailable", "age_ns": None})
            self.finish(agent)
            self.finish(manager)
            print("Network v2 HTTPS: DHCP, DNS renew, lease loss, static, freshness, owner restart and v1 compatibility", flush=True)

        def test_wrong_peer_index_blocks_before_any_write(self):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent(peer_offset=1000)
            self.apply(manager)
            self.assertEqual(self.event(agent, "preflight")["reason"], "missing_or_unowned_link")
            self.assertEqual(self.event(agent, "failed")["writes"], 0)
            self.assertEqual(snapshot(), baseline)

        def test_direct_virtio_rejects_veth_before_any_write(self):
            # Give direct mode the expected shape and MAC selectors but real
            # veth links. The bus identity must still block ownership.
            peer = self.lab.peer.pid
            self.assertEqual(namespace(f"/proc/{peer}/ns/net"), namespace(f"/proc/self/fd/{self.lab.peer_fd}"))
            self.lab.ip("link", "set", "dev", LAN_PEER, "netns", str(peer))
            fixtures = self.base / "direct-fixtures"
            fixtures.mkdir()
            hardware = fixtures / "lab-2eth.hardware.json"
            data = json.loads(HARDWARE.read_text())
            for port in data["ethernet_ports"]:
                name = port["match"]["name"]
                link, = ip_json("link", "show", "dev", name)
                port["match"] = {"mac_address": link["address"]}
            hardware.write_text(json.dumps(data))
            shutil.copyfile(FIXTURES.parent / "site/site.json", fixtures / "site.json")
            shutil.copyfile(self.network, fixtures / "network-2eth.json")

            baseline = snapshot()
            manager = self.start(MANAGER, "serve-256mib", self.endpoint, self.keys, self.store, self.network, fixtures)
            self.event(manager, "listening")
            agent = self.agent("dhcp-virtio", hardware=hardware)
            self.apply(manager)
            self.assertEqual(self.event(agent, "preflight")["reason"], "missing_or_unowned_link")
            self.assertEqual(self.event(agent, "failed")["writes"], 0)
            self.assertEqual(snapshot(), baseline)
            self.finish(agent)
            self.finish(manager)

        def test_graceful_stop_restores_baseline_and_allows_restart(self):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.finish(agent)
            self.assert_wan_lost()
            self.assertEqual(snapshot(), baseline)
            agent = self.agent()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.finish(agent)
            self.finish(manager)

        def test_renew_shortens_kernel_address_lifetime(self):
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start-long", "started")
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            old = self.addresses(WAN)["192.0.2.20"]["valid_life_time"]
            self.assertGreater(old, 200)
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start", "started")
            self.signal_client(agent, pid, signal.SIGUSR1)
            try:
                self.assertEqual(self.event(agent, "lease_renewed")["revision"], 1)
            except AssertionError as error:
                self.fail(f"{error}\n{(self.base / 'dnsmasq.log').read_text()}")
            new = self.addresses(WAN)["192.0.2.20"]["valid_life_time"]
            self.assertLess(new, old)
            self.assert_lease()
            self.finish(agent)
            self.finish(manager)

        def test_rollback_keeps_the_shortened_live_dhcp_lease(self):
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start-long", "started")
            manager, agent = self.manager(), self.agent("dhcp-wan-ack-fail")
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            self.assertGreater(self.addresses(WAN)["192.0.2.20"]["valid_life_time"], 200)
            self.lab.peer_command("stop", "stopped")
            self.lab.peer_command("start", "started")
            self.save(manager, json.loads((FIXTURES / "static-2eth.json").read_text()))
            self.apply(manager)
            self.event(agent, "wan_mutated")
            self.signal_client(agent, pid, signal.SIGUSR1)
            log = self.base / "dnsmasq.log"
            deadline = time.monotonic() + 4
            while time.monotonic() < deadline:
                tail = log.read_text().rsplit("DHCPACK(peerwan) 192.0.2.20", 1)
                if len(tail) == 2 and "lease-time  2m" in tail[-1]:
                    break
                time.sleep(0.02)
            else:
                self.fail(log.read_text())
            # The hook is synchronous and does a BusyBox ARP check first.
            time.sleep(0.5)
            self.send(agent, "release")
            failed = self.event(agent, "failed")
            self.assertEqual((failed["revision"], failed["restore"]), (2, "restored"))
            self.assert_lease()
            print(f"rollback retained DHCP, lifetime={self.addresses(WAN)['192.0.2.20']['valid_life_time']}s",
                  flush=True)
            self.finish(agent)
            self.finish(manager)

        def test_lease_lost_before_receipt_does_not_report_applied(self):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent("dhcp-loss-before-receipt")
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.event(agent, "verified")
            self.kill_dhcp_client(agent, pid)
            self.send(agent, "release")
            self.assertEqual(self.event(agent, "fenced")["restore"], "restored")
            self.assertFalse(self.command(manager, "status", "status")["applied"])
            self.assert_wan_lost()
            self.assertEqual(snapshot(), baseline)
            self.finish(agent)
            self.finish(manager)

        def begin_static_transition(self, mode, gate):
            manager, agent = self.manager(), self.agent(mode)
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            self.save(manager, json.loads((FIXTURES / "static-2eth.json").read_text()))
            self.apply(manager)
            self.event(agent, gate)
            self.kill_dhcp_client(agent, pid)
            self.send(agent, "release")
            return manager, agent

        def kill_dhcp_client(self, agent, pid):
            self.signal_client(agent, pid, signal.SIGKILL)
            deadline = time.monotonic() + 1
            while time.monotonic() < deadline:
                if "State:\tZ" in Path(f"/proc/{pid}/status").read_text():
                    break
                time.sleep(0.005)
            else:
                self.fail("DHCP client did not exit at the fixture fault point")

        def test_old_dhcp_loss_does_not_block_verified_static(self):
            manager, agent = self.begin_static_transition("dhcp-dns-pause-second", "dns_written")
            self.applied(manager, agent, 2)
            self.assertIn("192.0.2.2", self.addresses(WAN))
            self.assertFalse(self.resolver.exists())
            self.finish(agent)
            self.finish(manager)

        def test_lost_lease_cleanup_reconciles_last_kernel_mutation(self):
            manager, agent = self.begin_static_transition("dhcp-wan-ack-fail", "wan_mutated")
            self.assertEqual(self.event(agent, "lease_lost")["revision"], 1)
            self.assertEqual(self.event(agent, "failed")["restore"], "failed")
            self.event(agent, "fenced")
            self.assert_wan_lost()
            self.assertIn("198.51.100.2", self.addresses(LAN))
            self.finish(agent)
            self.finish(manager)

        def test_shutdown_budget_reports_unreaped_client(self):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent("dhcp-no-reap")
            self.apply(manager)
            self.applied(manager, agent, 1)
            end_started = time.monotonic()
            self.send(agent, "quit")
            stdout, stderr = agent.communicate(timeout=4)
            self.assertEqual(agent.returncode, 3, (stdout, stderr))
            self.assertIn(b"network_backend_shutdown_failed", stdout)
            self.assertLess(time.monotonic() - end_started, 4)
            self.assertEqual(snapshot(), baseline)
            self.finish(manager)

        def test_shutdown_removes_staged_dns_after_failed_rollback(self):
            baseline = snapshot()
            config = json.loads((FIXTURES / "static-2eth.json").read_text())
            config["ethernet"][0]["ipv4"]["dns"] = ["192.0.2.1"]
            self.network.write_text(json.dumps(config))
            manager, agent = self.manager(), self.agent("dhcp-dns-fail-second")
            self.apply(manager)
            self.applied(manager, agent, 1)
            config["ethernet"][0]["ipv4"]["dns"] = ["192.0.2.53"]
            self.save(manager, config)
            self.apply(manager)
            self.event(agent, "dns_written")
            foreign = self.dns_dir / "resolv.next"
            foreign.write_text("foreign fixture file\n")
            self.send(agent, "release")
            self.assertEqual(self.event(agent, "failed")["restore"], "failed")
            self.event(agent, "fenced")
            self.assertEqual(self.resolver.read_text(), "nameserver 192.0.2.53\n")
            self.finish(agent)
            self.assertFalse(self.resolver.exists())
            self.assertEqual(foreign.read_text(), "foreign fixture file\n")
            self.assertEqual(snapshot(), baseline)
            self.finish(manager)

        def verify_failure(self, mode="dhcp", prediction=None):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent(mode)
            self.apply(manager)
            if prediction:
                self.event(agent, prediction)
            self.assertEqual(self.event(agent, "failed")["restore"], "restored")
            self.assert_wan_lost()
            self.assertEqual(snapshot(), baseline)
            self.finish(agent)
            self.finish(manager)

        def test_dhcp_timeout_rolls_back(self):
            self.lab.peer_command("stop", "stopped")
            self.verify_failure()

        def test_lease_overlapping_lan_rolls_back(self):
            config = json.loads(self.network.read_text())
            config["ethernet"][1]["ipv4"]["address"] = "192.0.2.55"
            self.network.write_text(json.dumps(config))
            self.verify_failure(prediction="lease_bound")

        def test_failure_after_dns_write_restores_previous_state(self):
            self.verify_failure("dhcp-dns-fail", "dns_written")

        def test_restart_manager_before_ack_restores_and_allows_fresh_apply(self):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent("dhcp-dns-interrupt")
            self.apply(manager)
            self.event(agent, "dns_written")
            self.assert_lease()
            manager.kill()
            manager.wait(timeout=4)
            manager = self.manager()
            self.assertEqual(self.event(agent, "fenced")["restore"], "restored")
            self.assert_wan_lost()
            self.assertEqual(snapshot(), baseline)
            self.event(agent, "registered")
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.finish(agent)
            self.finish(manager)

        def lease_offline(self, mode="dhcp"):
            manager, agent = self.manager(), self.agent(mode)
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            manager.kill()
            manager.wait(timeout=4)
            self.event(agent, "fenced")
            self.assert_lease()
            return agent, pid

        def test_cleanup_retries_after_partial_failure_while_manager_offline(self):
            agent, pid = self.lease_offline("dhcp-cleanup-retry")
            self.signal_client(agent, pid, signal.SIGUSR2)
            self.event(agent, "lease_cleanup_failed")
            self.assertFalse(self.resolver.exists())
            self.assertEqual(self.event(agent, "lease_lost", timeout=2)["revision"], 1)
            self.assert_wan_lost()
            self.assertIn("198.51.100.2", self.addresses(LAN))
            self.finish(agent)

        def test_cleanup_reconciles_a_missing_wan_address_before_expiry(self):
            baseline = snapshot()
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            self.lab.ip("addr", "del", "192.0.2.20/24", "dev", WAN)
            self.signal_client(agent, pid, signal.SIGUSR2)
            self.assertEqual(self.event(agent, "lease_lost")["revision"], 1)
            self.assert_wan_lost()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.finish(agent)
            self.assertEqual(snapshot(), baseline)
            self.finish(manager)

        def test_cleanup_preserves_a_foreign_replacement_address(self):
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            self.lab.ip("addr", "del", "192.0.2.20/24", "dev", WAN)
            self.lab.ip("addr", "add", "192.0.2.90/24", "dev", WAN)
            self.signal_client(agent, pid, signal.SIGUSR2)
            self.event(agent, "lease_cleanup_failed")
            self.assertIn("192.0.2.90", self.addresses(WAN))
            self.apply(manager)
            self.assertEqual(self.event(agent, "preflight")["reason"], "foreign_resolver_or_unhealthy")
            self.assertEqual(self.event(agent, "failed")["writes"], 5)
            self.send(agent, "quit")
            stdout, stderr = agent.communicate(timeout=4)
            self.assertEqual(agent.returncode, 3, (stdout, stderr))
            self.assertIn("192.0.2.90", self.addresses(WAN))
            self.finish(manager)

        def test_release_before_lease_deadline_with_manager_offline(self):
            agent, pid = self.lease_offline()
            self.signal_client(agent, pid, signal.SIGUSR1)
            self.assertEqual(self.event(agent, "lease_renewed")["revision"], 1)
            self.assert_lease()
            self.signal_client(agent, pid, signal.SIGUSR2)
            self.assertEqual(self.event(agent, "lease_lost")["revision"], 1)
            self.assert_wan_lost()
            self.assertIn("198.51.100.2", self.addresses(LAN))
            self.finish(agent)

        def test_client_exit_invalidates_lease_without_replaying_apply(self):
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            self.applied(manager, agent, 1)
            self.signal_client(agent, pid, signal.SIGKILL)
            self.assertEqual(self.event(agent, "lease_lost")["revision"], 1)
            self.assert_wan_lost()
            self.assertIn("198.51.100.2", self.addresses(LAN))
            self.assertTrue(self.command(manager, "status", "status")["applied"])
            self.assert_wan_lost()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.finish(agent)
            self.finish(manager)

        def test_dns_unreachable_is_separate_from_apply(self):
            manager, agent = self.manager(), self.agent()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.lab.peer_command("stop", "stopped")
            with self.assertRaises(OSError):
                dns_lookup(self.resolver)
            print("DNS fixture health unavailable while revision 1 remains applied", flush=True)
            self.assertTrue(self.command(manager, "status", "status")["applied"])
            self.assertIn("192.0.2.20", self.addresses(WAN))
            self.assertTrue(self.resolver.is_file())
            self.finish(agent)
            self.finish(manager)

        def test_real_lease_expiry(self):
            started = time.clock_gettime(time.CLOCK_BOOTTIME)
            agent, pid = self.lease_offline()
            # BusyBox may withdraw early after its last rebind attempt. Pause the
            # client to exercise the agent's own expiry clock with the real lease.
            self.signal_client(agent, pid, signal.SIGSTOP)
            self.lab.peer_command("stop", "stopped")
            self.event(agent, "lease_lost", timeout=128)
            elapsed = time.clock_gettime(time.CLOCK_BOOTTIME) - started
            self.assertTrue(115 <= elapsed <= 125, elapsed)
            print(f"lease removed at {elapsed:.2f}s from scenario start", flush=True)
            self.assert_wan_lost()
            self.assertIn("198.51.100.2", self.addresses(LAN))
            self.lab.peer_command("start", "started")
            manager = self.manager()
            self.event(agent, "registered")
            self.assert_wan_lost()
            self.apply(manager)
            self.applied(manager, agent, 1)
            self.assert_lease()
            self.finish(agent)
            self.finish(manager)

    selected = sys.argv[1:] or [name for name in unittest.defaultTestLoader.getTestCaseNames(NetworkDhcpProcess)
                               if name not in ("test_real_lease_expiry", "test_network_observed_https", "test_wan_write_https",
                                               "test_wan_schema2_firewall", "test_wan_schema2_ipsec")]
    suite = unittest.TestSuite(NetworkDhcpProcess(name) for name in selected)
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


def main():
    args = sys.argv[1:]
    if args[0] == "--upstream":
        root, base, tag = Path(args[1]), Path(args[2]), args[3]
        values = tuple(map(int, args[4:]))
        upstream(root, base, tag, values[:2], values[2:])
        return 0
    if args[0] == "--dut":
        root, tag, supervisor = Path(args[1]), args[2], tuple(map(int, args[3:5]))
        guard(namespace(), supervisor)
        if [link["ifname"] for link in ip_json("link", "show")] != ["lo"]:
            raise RuntimeError("DUT namespace not empty")
        if args[5:]:
            return run_integration(root, supervisor, tag, args[5:])
        with tempfile.TemporaryDirectory(prefix="sbk-n3-") as base:
            with Lab(root, Path(base), supervisor, tag) as lab:
                gate(lab)
        return 0
    if not IP or not UNSHARE or os.geteuid() != 0:
        return 77
    root = Path(args[0]).resolve()
    if not all(binary.is_file() for binary in tools(root)):
        return 77
    wan_schema2 = any(argument.startswith("test_wan_schema2_") for argument in args[1:])
    if wan_schema2:
        os.environ.setdefault("WAN2_CHARON", "/usr/lib/ipsec/charon")
        os.environ.setdefault("WAN2_SWANCTL", "/usr/sbin/swanctl")
        if not all(shutil.which(name) for name in ("nsenter", "tc", "nft", "ping")) or not all(
                Path(os.environ.get(name, "")).is_file() for name in ("WAN2_CHARON", "WAN2_SWANCTL", "WAN2_AGENT")):
            return 77
    supervisor = namespace()
    before, resolver = snapshot(), Path("/etc/resolv.conf").read_bytes()
    tag = secrets.token_hex(16)
    try:
        timeout = 170 if wan_schema2 or "test_real_lease_expiry" in args else (100 if args[1:] else 30)
        return subprocess.run([UNSHARE, "--net", "--", sys.executable, "-B", SCRIPT, "--dut",
                               root, tag, *map(str, supervisor), *args[1:]], timeout=timeout).returncode
    finally:
        if namespace() != supervisor or snapshot() != before or Path("/etc/resolv.conf").read_bytes() != resolver:
            raise RuntimeError("supervisor network state changed")
        print("supervisor link, address, route and resolver unchanged", flush=True)


if __name__ == "__main__":
    sys.exit(main())
