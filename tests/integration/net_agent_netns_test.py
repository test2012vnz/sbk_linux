"""Privileged NT02 fixture. All network writes take place in an anonymous lab namespace."""

import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import unittest

import net_agent_test as harness


FIXTURES = Path(sys.argv.pop(1)).resolve()
INSIDE = len(sys.argv) > 1 and sys.argv[1] == "--inside"
PORTS = (("labeth0", "peerwan"), ("labeth1", "peerlan"))
IP = shutil.which("ip")


def ns_id(path="/proc/thread-self/ns/net"):
    info = os.stat(path)
    return info.st_dev, info.st_ino


def ip_json(*args):
    result = subprocess.check_output([IP, "-j", *args], timeout=4)
    return json.loads(result)


def inside_only():
    if not INSIDE or ns_id() != TARGET or TARGET in (SUPERVISOR, ns_id("/proc/1/ns/net")):
        raise RuntimeError("refusing network write outside the test namespace")


def ip_write(*args):
    inside_only()
    subprocess.run([IP, *args], check=True, timeout=4, stdin=subprocess.DEVNULL)


def install_pair(port, peer):
    ip_write("link", "add", port, "type", "veth", "peer", "name", peer)
    for name in (port, peer):
        ip_write("link", "set", "dev", name, "alias", f"sbk-net-agent:{TAG}:{name}")
        inside_only()
        Path(f"/proc/sys/net/ipv6/conf/{name}/disable_ipv6").write_text("1\n")
    ip_write("link", "set", "dev", peer, "up")
    # Establish the kernel's noqueue qdisc before capturing the admin-down baseline.
    ip_write("link", "set", "dev", port, "up")
    ip_write("link", "set", "dev", port, "down")


def snapshot():
    return (ip_json("link", "show"), ip_json("addr", "show"), ip_json("-4", "route", "show", "table", "all"),
            ip_json("-6", "route", "show", "table", "all"))


class NetAgentNetns(harness.NetAgentProcessHarness):
    def setUp(self):
        super().setUp()
        self.network = self.base / "network.json"
        shutil.copyfile(FIXTURES / "static-2eth.json", self.network)
        for port, peer in PORTS:
            self.addCleanup(self.remove_pair, port, peer)
            install_pair(port, peer)
        self.addCleanup(self.remove_loopback_address)

    @staticmethod
    def remove_pair(port, peer):
        names = {entry["ifname"] for entry in ip_json("link", "show")}
        for name in (port, peer):
            if name in names:
                ip_write("link", "del", "dev", name)
                break

    def remove_loopback_address(self):
        if "203.0.113.9" in self.addresses("lo"):
            ip_write("addr", "del", "203.0.113.9/32", "dev", "lo")

    def manager(self):
        child = self.start(harness.MANAGER, "serve", self.endpoint, self.keys, self.store, self.network)
        self.event(child, "listening")
        return child

    def agent(self, mode="kernel"):
        child = self.start(harness.AGENT, self.endpoint, self.keys, harness.HARDWARE,
                           mode, *TARGET, *SUPERVISOR, TAG)
        self.event(child, "registered")
        return child

    @staticmethod
    def addresses(name):
        return {entry["local"]: entry["prefixlen"]
                for interface in ip_json("-4", "addr", "show", "dev", name) for entry in interface["addr_info"]}

    @staticmethod
    def up(name):
        return "UP" in ip_json("link", "show", "dev", name)[0]["flags"]

    @staticmethod
    def defaults():
        return [(entry["dev"], entry["gateway"]) for entry in ip_json("-4", "route", "show", "default")]

    def applied(self, manager, agent, revision, writes):
        event = self.event(agent, "applied")
        self.assertEqual((event["revision"], event["writes"]), (revision, writes))
        status = self.command(manager, "status", "status")
        self.assertEqual(status["revision"], revision)
        self.assertTrue(status["applied"])
        self.assertFalse(status["confirmed"])
        return event

    def test_static_reapply_and_disable(self):
        # An address owned by the supervisor must survive all net-agent operations.
        ip_write("addr", "add", "203.0.113.9/32", "dev", "lo")
        baseline = snapshot()
        manager, agent = self.manager(), self.agent()
        self.apply(manager)
        applied = self.applied(manager, agent, 1, 5)
        self.assertEqual(applied["snapshots"], 12)
        self.assertTrue(self.up("labeth0"))
        self.assertTrue(self.up("labeth1"))
        self.assertEqual(self.addresses("labeth0"), {"192.0.2.2": 24})
        self.assertEqual(self.addresses("labeth1"), {"198.51.100.2": 24})
        self.assertEqual(self.defaults(), [("labeth0", "192.0.2.1")])
        before = snapshot()
        self.apply(manager)
        reapplied = self.applied(manager, agent, 1, 5)
        self.assertEqual(reapplied["snapshots"] - applied["snapshots"], 2)
        print(f"kernel snapshots: apply={applied['snapshots']}, reapply={reapplied['snapshots'] - applied['snapshots']}",
              flush=True)
        self.assertEqual(snapshot(), before)

        shutil.copyfile(FIXTURES / "disabled-2eth.json", self.network)
        saved = self.command(manager, "save-fixture", "save")
        self.assertTrue(saved["saved"])
        self.assertEqual(saved["revision"], 2)
        self.apply(manager)
        self.applied(manager, agent, 2, 10)
        self.assertEqual(snapshot(), baseline)
        self.finish(agent)
        self.finish(manager)

    def expect_preflight_failure(self, reason):
        baseline = snapshot()
        manager, agent = self.manager(), self.agent()
        self.apply(manager)
        self.assertEqual(self.event(agent, "preflight")["reason"], reason)
        failed = self.event(agent, "failed")
        self.assertEqual((failed["writes"], failed["restore"]), (0, "not_needed"))
        self.assertEqual(snapshot(), baseline)
        self.assertTrue(self.command(manager, "status", "status")["failed"])
        self.finish(agent)
        self.finish(manager)

    def test_unmanaged_address_blocks_the_entire_plan(self):
        ip_write("addr", "add", "203.0.113.10/24", "dev", "labeth0")
        self.expect_preflight_failure("foreign_port_state")

    def test_unmanaged_default_route_is_preserved(self):
        ip_write("route", "add", "default", "dev", "peerwan")
        self.expect_preflight_failure("foreign_default_route")

    def test_overlapping_route_on_another_port_is_preserved(self):
        ip_write("route", "add", "198.51.100.0/25", "dev", "peerwan")
        self.expect_preflight_failure("foreign_subnet_route")

    def test_missing_interface_blocks_the_entire_plan(self):
        ip_write("link", "del", "dev", "labeth0")
        self.expect_preflight_failure("missing_or_unowned_link")

    def test_dhcp_policy_is_rejected_before_any_write(self):
        shutil.copyfile(harness.HARDWARE.parent / "network-2eth.json", self.network)
        self.expect_preflight_failure("unsupported_ipv4_policy")

    def test_failure_after_route_ack_restores_links_addresses_and_routes(self):
        baseline = snapshot()
        manager, agent = self.manager(), self.agent("kernel-late-fail")
        self.apply(manager)
        failed = self.event(agent, "failed")
        self.assertEqual((failed["writes"], failed["restore"]), (5, "restored"), snapshot())
        self.assertTrue(self.command(manager, "status", "status")["failed"])
        self.assertEqual(snapshot(), baseline)
        self.finish(agent)
        self.finish(manager)

    def test_changed_identity_reports_rollback_failed_and_stops_work(self):
        manager, agent = self.manager(), self.agent("kernel-drift")
        self.apply(manager)
        self.assertEqual(self.event(agent, "partial")["writes"], 1)
        ip_write("link", "del", "dev", "labeth1")
        install_pair(*PORTS[1])
        replacement = snapshot()
        self.send(agent, "release")
        failed = self.event(agent, "failed")
        self.assertEqual((failed["writes"], failed["restore"]), (1, "failed"))
        self.event(agent, "fenced")
        self.assertEqual(snapshot(), replacement)
        self.assertTrue(self.command(manager, "status", "status")["failed"])
        self.send(agent, "quit")
        stdout, stderr = agent.communicate(timeout=5)
        self.assertEqual(agent.returncode, 3, (stdout, stderr))
        self.assertIn(b"network_backend_shutdown_failed", stdout)
        self.assertEqual(snapshot(), replacement)
        self.finish(manager)

    def test_manager_restart_rolls_back_partial_work_then_reapplies(self):
        baseline = snapshot()
        manager, agent = self.manager(), self.agent("kernel-interrupt")
        self.apply(manager)
        self.assertEqual(self.event(agent, "partial")["writes"], 1)
        self.assertTrue(self.up("labeth1"))
        manager.kill()
        self.assertLess(manager.wait(timeout=4), 0)
        manager = self.manager()

        fenced = self.event(agent, "fenced")
        self.assertEqual((fenced["revision"], fenced["restore"]), (1, "restored"))
        self.assertEqual(snapshot(), baseline)
        self.event(agent, "registered")
        self.assertFalse(self.command(manager, "status", "status")["applied"])
        self.apply(manager)
        self.applied(manager, agent, 1, 6)
        self.assertEqual(self.defaults(), [("labeth0", "192.0.2.1")])
        self.finish(agent)
        self.finish(manager)


def supervise():
    unshare = shutil.which("unshare")
    if not IP or not unshare:
        print("net-agent-netns requires ip and unshare", file=sys.stderr)
        return 77
    if os.geteuid() != 0:
        print("net-agent-netns requires a privileged lab runner", file=sys.stderr)
        return 77
    supervisor = ns_id()
    tag = secrets.token_hex(16)
    before = snapshot()
    # The agent must reject an invocation in the supervisor namespace before IPC starts.
    outside = subprocess.run([harness.AGENT, "/dev/null", "/dev/null", harness.HARDWARE, "kernel",
                              *map(str, supervisor), *map(str, supervisor), tag],
                             stdin=subprocess.DEVNULL, capture_output=True, timeout=5)
    if outside.returncode != 3 or json.loads(outside.stdout).get("reason") != "netns_scope":
        raise RuntimeError(f"agent did not reject the supervisor namespace: {outside}")
    command = [unshare, "--net", "--", sys.executable, "-B", Path(__file__).resolve(),
               harness.MANAGER, harness.AGENT, harness.HARDWARE, FIXTURES,
               "--inside", *map(str, supervisor), tag, *sys.argv[1:]]
    result = subprocess.run(command, stdin=subprocess.DEVNULL, check=False, timeout=90)
    if snapshot() != before:
        raise RuntimeError("supervisor network state changed")
    print("namespace guard and unchanged supervisor network state verified")
    return result.returncode


if __name__ == "__main__":
    if not INSIDE:
        sys.exit(supervise())
    SUPERVISOR = (int(sys.argv[2]), int(sys.argv[3]))
    TAG = sys.argv[4]
    del sys.argv[1:5]
    TARGET = ns_id()
    inside_only()
    if [entry["ifname"] for entry in ip_json("link", "show")] != ["lo"]:
        raise RuntimeError("refusing to use a non-empty lab namespace")
    unittest.main(verbosity=2)
