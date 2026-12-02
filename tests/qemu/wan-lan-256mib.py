"""Exercise the C1 image and the NT02 N3 network lab in one 256 MiB guest."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import closing, nullcontext
import json
import os
from pathlib import Path
import secrets
import shlex
import shutil
import signal
import socket
import struct
import subprocess
import sys
from threading import Event
import time
import unittest


sys.path.insert(0, "/tests/integration")
import net_agent_dhcp_netns_test as n3


RUNTIME = "/bin/runtime-lab"
MANAGER = "/bin/manager-lab"
AGENT = "/bin/net-agent-lab"
TCP_LAB = Path("/bin/dv02-tcp-lab")
SNAPSHOT_PROBE = Path("/checkpoint/dv03").is_file()
METER_PROFILE = Path("/checkpoint/pm5300.json")
INVERTER_PROFILE = Path("/checkpoint/sg33cx.json")
PCS_PROFILE = Path("/checkpoint/eh12.json")
FLEET_CONFIG = Path("/checkpoint/fleet.json")
SITE_POWER_CONFIG = Path("/checkpoint/site-power.json")
ARBITRATION_PROBE = Path("/checkpoint/ct02").is_file()
BESS_PROBE = Path("/checkpoint/ct04").is_file()
EVN_FIXTURE = Path("/checkpoint/nb03-evn-read.json")
CONNECTOR_IMAGE = Path("/checkpoint/iec104-connector").is_file()
CONTROL_LIMITS_RTU = Path("/checkpoint/ct03-rtu.json")
FIXTURES = Path("/run/ram-fixtures")
HARDWARE = FIXTURES / "lab-2eth.hardware.json"
ARM64_IMAGE = Path("/checkpoint/arm64").is_file()
DIRECT_IMAGE = Path("/checkpoint/direct-virtio").is_file()
LAN_ADDRESS = "198.51.100.2"
WAN_ADDRESS = "192.0.2.20"
REVISION = 1


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def archive_device_written_bytes():
    # vdc is the dedicated archive image. Linux block stat uses 512-byte sectors.
    return int(Path("/sys/block/vdc/stat").read_text().split()[6]) * 512


def check_nics(links, *, announce=True):
    nics = read_json(Path("/checkpoint/nics.json"))
    hardware = read_json(HARDWARE)
    network = read_json(FIXTURES / "network-2eth.json")
    roles = {port["port_id"]: port["role"] for port in network["ethernet"]}
    ethernet = [link for link in links if link["link_type"] == "ether"]
    discovered = {link["address"]: link["ifname"] for link in ethernet}
    if (set(nics) != {port["id"] for port in hardware["ethernet_ports"]}
            or len(ethernet) != 2 or len(discovered) != 2 or set(nics.values()) != set(discovered)
            or roles != {"eth_1": "wan", "eth_2": "lan"}):
        raise RuntimeError(f"unexpected WAN/LAN inventory: {roles=} {discovered=}")
    if announce:
        for port, mac in nics.items():
            print(f"QEMU_NIC id={port} role={roles[port]} ifname={discovered[mac]} mac={mac}", flush=True)
    return {port: discovered[mac] for port, mac in nics.items()}


def direct_links():
    links = n3.ip_json("-d", "link", "show")
    ports = check_nics(links, announce=False)
    physical = [link for link in links if link["ifname"] in ports.values()]
    if len(links) != 3 or any(link.get("parentbus") != "virtio" or "UP" in link["flags"] for link in physical):
        raise RuntimeError(f"direct NICs must be dedicated admin-down virtio links: {physical}")
    return ports


def run_direct_guest(command, supervisor):
    if (not ARM64_IMAGE or "sbk_direct_virtio=1" not in Path("/proc/cmdline").read_text().split()
            or supervisor != n3.namespace("/proc/1/ns/net")):
        raise RuntimeError("direct virtio requires the dedicated ARM64 guest")
    ports = direct_links()
    with subprocess.Popen(command, stdin=subprocess.PIPE) as child:
        try:
            deadline = time.monotonic() + 5
            while True:
                if child.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("direct DUT namespace was not created")
                target = n3.namespace(f"/proc/{child.pid}/ns/net")
                if target != supervisor:
                    break
                time.sleep(0.02)
            for name in ports.values():
                if n3.namespace() != supervisor or n3.namespace(f"/proc/{child.pid}/ns/net") != target:
                    raise RuntimeError("namespace identity changed before NIC move")
                subprocess.run([n3.IP, "link", "set", "dev", name, "netns", str(child.pid)], check=True, timeout=4)
            child.stdin.write(b"start\n")
            child.stdin.close()
            return child.wait(timeout=230 if Path("/checkpoint/time-service").is_file() else 170 if Path("/checkpoint/service-health").is_file() else
                              120 if Path("/checkpoint/service-permissions").is_file() else
                              90 if Path("/checkpoint/manager-polling").is_file() else 55)
        except BaseException:
            n3.stop(child)
            raise


def arp_from_lan_peer():
    # Send the request across the veth pair. A check via an ordinary local
    # socket could use the kernel local route without traversing the link.
    lan_mac = bytes.fromhex(n3.ip_json("link", "show", "dev", n3.LAN)[0]["address"].replace(":", ""))
    peer_mac = bytes.fromhex(n3.ip_json("link", "show", "dev", n3.LAN_PEER)[0]["address"].replace(":", ""))
    target = socket.inet_aton(LAN_ADDRESS)
    source = socket.inet_aton("198.51.100.3")
    broadcast = b"\xff" * 6
    arp = struct.Struct("!HHBBH6s4s6s4s")
    request = broadcast + peer_mac + b"\x08\x06" + arp.pack(1, 0x0800, 6, 4, 1, peer_mac, source, bytes(6), target)
    deadline = time.monotonic() + 2
    with socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0806)) as peer:
        peer.bind((n3.LAN_PEER, 0))
        peer.send(request)
        while (remaining := deadline - time.monotonic()) > 0:
            peer.settimeout(remaining)
            frame = peer.recv(128)
            if (len(frame) >= 14 + arp.size and frame[:14] == peer_mac + lan_mac + b"\x08\x06"
                    and arp.unpack_from(frame, 14) == (1, 0x0800, 6, 4, 2, lan_mac, target, peer_mac, source)):
                return
    raise RuntimeError("no matching ARP reply from LAN")


def kib_fields(path, names):
    data = {}
    for line in path.read_text().splitlines():
        name, _, value = line.partition(":")
        if name in names:
            data[name] = int(value.split()[0])
    if set(data) != names:
        raise RuntimeError(f"missing memory counters in {path}: {data}")
    return data


class MemorySampler:
    def __init__(self, services):
        self.services = services
        self.phase = "steady"
        self.stop = Event()
        self.stats = {}
        self.total = None

    def run(self):
        pss_deadline = 0.0
        while not self.stop.is_set():
            phase = self.phase
            mem = kib_fields(Path("/proc/meminfo"), {"MemTotal", "MemAvailable", "SwapTotal"})
            available = mem["MemAvailable"]
            self.total = mem["MemTotal"]
            if mem["SwapTotal"] or 4 * available < self.total:
                raise RuntimeError(f"memory gate failed in {phase}: {mem}")
            stats = self.stats.setdefault(phase, {"samples": 0, "min_available_kib": available, "max_pss_kib": {}})
            stats["min_available_kib"] = min(stats["min_available_kib"], available)
            if not stats["max_pss_kib"] or time.monotonic() >= pss_deadline:
                for name, child in self.services.items():
                    pss = kib_fields(Path(f"/proc/{child.pid}/smaps_rollup"), {"Pss"})["Pss"]
                    peak = stats["max_pss_kib"]
                    peak[name] = max(peak.get(name, 0), pss)
                pss_deadline = time.monotonic() + 1.0
            stats["samples"] += 1
            self.stop.wait(0.1)


def run_dut(supervisor):
    tag = secrets.token_hex(16)
    dut = n3.namespace()
    n3.guard(dut, supervisor)
    if DIRECT_IMAGE:
        if sys.stdin.readline().strip() != "start":
            raise RuntimeError("direct NIC preparation did not finish")
        ports = direct_links()
        wan, lan = ports["eth_1"], ports["eth_2"]
        for name in (wan, lan):
            n3.setup_veth(dut, (supervisor,), name, tag)
            n3.ip_write(dut, (supervisor,), "link", "set", "dev", name, "up")
            n3.ip_write(dut, (supervisor,), "link", "set", "dev", name, "down")
    elif [link["ifname"] for link in n3.ip_json("link", "show")] != ["lo"]:
        raise RuntimeError("DUT namespace not empty")
    else:
        wan, lan = n3.WAN, n3.LAN
    if TCP_LAB.is_file():
        n3.ip_write(dut, (supervisor,), "link", "set", "dev", "lo", "up")
        subprocess.run(["/bin/transaction-scheduler-tests"], check=True, timeout=10)
        print("TRANSACTION_SCHEDULER_RESULT ok", flush=True)
        subprocess.run([TCP_LAB, "check"], check=True, timeout=8)
    sys.argv = [sys.argv[0], MANAGER, AGENT, str(HARDWARE)]
    from net_agent_test import NetAgentProcessHarness

    class WanLanCheckpoint(NetAgentProcessHarness):
        @staticmethod
        def cleanup_agent(child):
            if child.poll() is None and child.stdin and not child.stdin.closed:
                try:
                    child.communicate(input=b"quit\n", timeout=5)
                except (OSError, subprocess.TimeoutExpired):
                    pass
            NetAgentProcessHarness.cleanup_child(child)

        def assert_lease(self):
            [route] = n3.ip_json("-4", "route", "show", "default")
            self.assertEqual((route["dev"], route["gateway"], route["protocol"]), (wan, "192.0.2.1", "dhcp"))
            addresses = n3.ip_json("-4", "addr", "show", "dev", wan)[0]["addr_info"]
            self.assertEqual([(addr["local"], addr["prefixlen"]) for addr in addresses], [(WAN_ADDRESS, 24)])
            lease_limit = 600 if Path("/checkpoint/time-service").is_file() else 120
            self.assertTrue(0 < addresses[0]["valid_life_time"] <= lease_limit, addresses)
            self.assertEqual(n3.dns_lookup(self.resolver), "192.0.2.53")

        def assert_lan(self):
            if DIRECT_IMAGE:
                subprocess.run(["/bin/busybox", "ping", "-I", lan, "-W", "2", "-c", "1", "198.51.100.3"],
                               check=True, timeout=4, stdout=subprocess.DEVNULL)
            else:
                arp_from_lan_peer()

        def probe_carrier(self):
            def request_link(action):
                print(f"\nDIRECT_CARRIER={action}", flush=True)
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    link, = n3.ip_json("link", "show", "dev", wan)
                    self.assertIn("UP", link["flags"])
                    if ("LOWER_UP" in link["flags"]) == (action == "up"):
                        return
                    time.sleep(0.05)
                self.fail(f"WAN carrier did not switch {action}")

            request_link("down")
            self.assert_lan()
            print("CARRIER_DOWN_STATE " + json.dumps({
                "addresses": n3.ip_json("-4", "address", "show", "dev", wan),
                "default_routes": n3.ip_json("-4", "route", "show", "default"),
                "lan_peer_reachable": True,
            }), flush=True)
            request_link("up")
            self.assert_lease()

        def apply_dhcp(self, manager, agent):
            self.apply(manager)
            pid = self.event(agent, "discovering")["pid"]
            try:
                self.assertEqual(self.event(agent, "applied")["revision"], REVISION)
            except AssertionError:
                os.set_blocking(agent.stderr.fileno(), False)
                print(f"NET_AGENT_STDERR {agent.stderr.read()!r}", flush=True)
                if manager.poll() is None:
                    try:
                        print("MANAGER_STATUS " + json.dumps(self.command(manager, "status", "status")), flush=True)
                    except (AssertionError, OSError) as error:
                        print(f"MANAGER_STATUS_UNAVAILABLE {error}", flush=True)
                hook_log = self.base / "dhcp-events.log"
                if hook_log.exists():
                    print(f"DHCP_HOOK_EVENTS {hook_log.read_text().splitlines()}", flush=True)
                peer_log = self.base / "dnsmasq.log"
                if peer_log.exists():
                    print(peer_log.read_text(), flush=True)
                raise
            self.assertTrue(self.command(manager, "status", "status")["applied"])
            self.assert_lease()
            return pid

        def assert_load_active(self, load, phase):
            if load.poll() is not None:
                stdout, stderr = load.communicate(timeout=5)
                self.fail((phase, load.returncode, stdout, stderr))

        def run_control_limits(self, rtu, tcp, site_power):
            steps = {}

            def capture(values, after_ns):
                deadline = time.monotonic() + 2.0
                while time.monotonic() < deadline:
                    samples = self.command(rtu, "site-power", "rtu_power")["samples"]
                    by_id = {sample["id"]: sample for sample in samples if sample}
                    pcs = self.command(tcp, "site-power", "tcp_power")["sample"]
                    if pcs and pcs["quality"] == 1 and all(
                        source in by_id and by_id[source]["sampled_ns"] is not None
                        and by_id[source]["sampled_ns"] > after_ns
                        and ((watts is None and by_id[source]["quality"] == 6 and by_id[source]["watts"] is None)
                             or (watts is not None and by_id[source]["quality"] == 1
                                 and round(by_id[source]["watts"]) == watts))
                        for source, watts in zip((101, 102, 103), values, strict=True)
                    ):
                        return samples + [pcs]
                    time.sleep(0.025)
                self.fail(("control limits samples did not settle", values, by_id, pcs))

            def evaluate(samples):
                return self.command(site_power, json.dumps({"samples": samples, "mode": "limits"}), "site_power")

            def apply(name, pcc, pv, branch):
                start = self.command(rtu, "load " + json.dumps({"pcc": pcc, "pv": pv, "branch": branch}),
                                     "load_set")["at_ns"]
                samples = capture((pcc, pv, branch), start)
                event = evaluate(samples)
                elapsed = time.monotonic_ns() - start
                self.assertGreaterEqual(elapsed, 0)
                self.assertLess(elapsed, 2_000_000_000)
                steps[name] = event["limits"] | {"transition_ns": elapsed, "eval_ns": event["eval_ns"]}
                return event, samples

            normal, _ = apply("inside_threshold", -500, 30000, -8000)
            self.assertEqual((normal["limits"]["solar_reason"], normal["limits"]["flow_w"]), ("normal", 7500))
            self.assertEqual(normal["limits"]["target_w"], 29500 + normal["pcs_w"])
            overload, samples = apply("overload", -100, 30000, -30000)
            self.assertEqual((overload["limits"]["flow_w"], overload["limits"]["pv_cap_w"],
                              overload["limits"]["pv_budget_w"]), (29900, 10100, 9500))
            repeated = evaluate(samples)["limits"]
            self.assertEqual((repeated["solar_reason"], repeated["pv_cap_w"]), ("repeated_sample", 10100))
            steps["overload_replay"] = repeated

            lower, _ = apply("pv_followed_cap", 20000, 10100, -10000)
            self.assertEqual((lower["limits"]["flow_w"], lower["limits"]["pv_cap_w"]), (30000, 0))
            self.assertEqual(lower["limits"]["release_reason"], "released")
            ticket = lower["limits"]["ticket"]
            self.assertIsNotNone(ticket)
            missing, _ = apply("branch_fault", 20000, 0, None)
            self.assertEqual((missing["limits"]["solar_reason"], missing["limits"]["pv_cap_w"]), ("unavailable", 0))
            self.assertEqual(missing["limits"]["release_reason"], "pending_effect")
            restored, samples = apply("branch_restored", 2000, 0, 0)
            self.assertEqual((restored["limits"]["solar_reason"], restored["limits"]["pv_cap_w"]), ("rearming", 0))
            self.assertEqual(restored["limits"]["release_reason"], "pending_effect")

            retired = self.command(site_power, json.dumps({"mode": "discard_increase", "ticket": ticket}),
                                   "increase_resolved")
            self.assertTrue(retired["resolved"])
            old_pcc = evaluate(samples)["limits"]
            self.assertEqual(old_pcc["release_reason"], "repeated_pcc")
            self.assertIsNone(old_pcc["target_w"])
            steps["pcc_replay_after_cleanup"] = old_pcc
            released = evaluate(capture((2000, 0, 0), retired["at_ns"]))
            self.assertEqual((released["limits"]["solar_reason"], released["limits"]["pv_cap_w"]), ("released", 800))
            self.assertEqual(released["limits"]["pv_budget_w"], 200)
            self.assertEqual(released["limits"]["release_reason"], "released")
            increase_w = released["limits"]["target_w"] - released["proposal_w"]
            self.assertGreater(increase_w, 0)
            self.assertLessEqual(increase_w, 600)
            steps["release_after_cleanup"] = released["limits"] | {"increase_w": increase_w, "eval_ns": released["eval_ns"]}
            return steps

        def run_evn_master(self, rtu, tcp, site_power):
            config = read_json(EVN_FIXTURE)
            stage_command = json.dumps({"mode": "evn_stats"})
            rtu_command = "solarbk-power" if "solarbk" in config else "evn-power"

            def wait_for_replies(expected, timeout_seen=False):
                deadline = time.monotonic() + 3.0
                while time.monotonic() < deadline:
                    stats = self.command(site_power, stage_command, "evn_stats")
                    if stats["replies"] >= expected and (not timeout_seen or stats["timed_out"] >= 1):
                        return stats
                    time.sleep(0.025)
                self.fail(("EVN LAN master did not finish phase", expected, stats))

            def publish(samples):
                request = json.dumps({"mode": "evn_capture", "samples": samples})
                return self.command(site_power, request, "evn_published")

            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                rtu_samples = self.command(rtu, rtu_command, "rtu_power")["samples"]
                pcs = self.command(tcp, "site-power", "tcp_power")["sample"]
                if pcs and pcs["quality"] == 1 and all(point and point["quality"] == 1 for point in rtu_samples):
                    samples = rtu_samples + [pcs]
                    break
                time.sleep(0.025)
            else:
                self.fail("no live EVN fixture inputs")
            live = publish(samples)
            self.assertEqual((live["p_out_kw"], live["p_out_quality"], live["fault"]), (2.5, 1, False))
            if "solarbk" in config:
                self.assertEqual(live["solarbk_coverage"], {
                    "configured": 4, "inverter_slots": 1, "meter_slots": 2,
                    "irradiation_configured": 0, "unmapped_device_ids": [203]})
            print("\nNB03_LAN_PHASE live", flush=True)
            wait_for_replies(config["live_replies"], timeout_seen="iec104" not in config)
            # Capture a fresh projection with the PCC absent. Other devices
            # keep the previously captured readings and their original ages.
            missing = publish([sample for sample in samples if sample["id"] != 101])
            self.assertEqual((missing["p_out_kw"], missing["p_out_quality"], missing["fault"]), (None, 3, True))
            if "solarbk" in config:
                self.assertEqual(missing["solarbk_coverage"], live["solarbk_coverage"])
            print("NB03_LAN_PHASE missing", flush=True)
            stats = wait_for_replies(config["live_replies"] + config["missing_replies"])
            self.assertGreaterEqual(stats["max_clients"], 1 if "iec104" in config else 2)
            self.assertLessEqual(stats["max_clients"], 4)
            return {"live": live, "missing": missing, "socket_stats": stats}

        def run_evn_control(self, rtu, tcp, site_power, previous_replies):
            deadline_refresh = 0.0
            config = read_json(EVN_FIXTURE)
            rtu_command = "solarbk-power" if "solarbk" in config else "evn-power"

            def refresh_capture(missing_pcs=False):
                nonlocal deadline_refresh
                now = time.monotonic()
                if now < deadline_refresh and not missing_pcs:
                    return False
                rtu_samples = self.command(rtu, rtu_command, "rtu_power")["samples"]
                pcs = self.command(tcp, "site-power", "tcp_power")["sample"]
                if not pcs or pcs["quality"] != 1 or not all(point and point["quality"] == 1 for point in rtu_samples):
                    return False
                request = json.dumps({"mode": "evn_capture", "samples": rtu_samples if missing_pcs else rtu_samples + [pcs]})
                result = self.command(site_power, request, "evn_published")
                if not missing_pcs:
                    self.assertFalse(result["fault"])
                deadline_refresh = now + 0.15
                return True

            def pause(value):
                self.command(site_power, json.dumps({"mode": "evn_control_pause", "paused": value}), "evn_control_paused")

            def wait_for(predicate, refresh=True):
                deadline = time.monotonic() + 4.0
                while time.monotonic() < deadline:
                    if refresh:
                        refresh_capture()
                    control = self.command(site_power, '{"mode":"evn_control_stats"}', "evn_control_stats")
                    sockets = self.command(site_power, '{"mode":"evn_stats"}', "evn_stats")
                    if predicate(control, sockets):
                        return control, sockets
                    time.sleep(0.025)
                self.fail(("EVN control master did not finish phase", control, sockets))

            def capture(missing_pcs=False):
                deadline = time.monotonic() + 2.0
                while not refresh_capture(missing_pcs):
                    self.assertLess(time.monotonic(), deadline, "no northbound control capture")
                    time.sleep(0.025)

            pause(True)
            capture()
            print("NB03_LAN_PHASE control_wait", flush=True)
            before, _ = wait_for(lambda control, sockets: control["accepted"] == 1 and sockets["replies"] >= previous_replies + 4)
            self.assertEqual((before["committed"], before["stored_import_w"]), (0, -5000))
            pause(False)
            first, _ = wait_for(lambda control, sockets: control["committed"] == 1)
            self.assertEqual(first["stored_import_w"], -12500)
            print("NB03_LAN_PHASE control_committed", flush=True)

            applied, _ = wait_for(lambda control, sockets: control["committed"] == 4)
            self.assertEqual((applied["stored_import_w"], applied["applied_import_w"], applied["revision"]), (-10000, -10000, 5))
            self.assertTrue(applied["setpoint_enabled"])
            pause(True)
            print("NB03_LAN_PHASE control_expiring", flush=True)
            expired, _ = wait_for(lambda control, sockets: control["expired"] == 1)
            self.assertEqual((expired["accepted"], expired["committed"], expired["stored_import_w"]), (5, 4, -10000))
            print("NB03_LAN_PHASE control_expired", flush=True)

            retired, sockets = wait_for(lambda control, sockets: control["revoked"] == 1)
            self.assertEqual((retired["accepted"], retired["committed"], retired["stored_import_w"]), (6, 4, -10000))
            print("NB03_LAN_PHASE control_revoked", flush=True)
            final, final_sockets = wait_for(lambda control, status: status["replies"] > sockets["replies"])
            pause(False)
            report = {"before_commit": before, "first_commit": first, "final": final}
            if "control" not in config.get("solarbk", {}):
                return report

            base = final_sockets["replies"]
            print("NB03_LAN_PHASE solarbk_control", flush=True)
            armed, _ = wait_for(lambda control, _: control["solarbk_external"])
            self.assertEqual((armed["committed"], armed["solarbk_heartbeat"]), (5, False))
            pause(True)
            print("NB03_LAN_PHASE solarbk_armed", flush=True)
            pending, _ = wait_for(lambda control, status: control["accepted"] == 8 and status["replies"] >= base + 11)
            self.assertEqual((pending["committed"], pending["solarbk_heartbeat"]), (5, False))
            pause(False)
            pair, _ = wait_for(lambda control, _: control["committed"] == 6)
            self.assertEqual((pair["solarbk_pv_w"], pair["solarbk_pcs_w"]), (26000, -500))
            print("NB03_LAN_PHASE solarbk_pair", flush=True)
            split, _ = wait_for(lambda control, _: control["committed"] == 7)
            self.assertEqual((split["solarbk_pv_w"], split["solarbk_pcs_w"]), (26000, -600))
            print("NB03_LAN_PHASE solarbk_split", flush=True)
            wait_for(lambda _, status: status["replies"] >= base + 18)
            capture(missing_pcs=True)
            lost, _ = wait_for(lambda control, _: not control["solarbk_heartbeat"], refresh=False)
            print("NB03_LAN_PHASE solarbk_lost", flush=True)
            wait_for(lambda _, status: status["replies"] >= base + 20, refresh=False)
            capture()
            print("NB03_LAN_PHASE solarbk_restored", flush=True)
            pcs_only, _ = wait_for(lambda control, _: control["committed"] == 8)
            self.assertEqual((pcs_only["solarbk_pv_w"], pcs_only["solarbk_pcs_w"]), (None, -300))
            print("NB03_LAN_PHASE solarbk_pcs_only", flush=True)
            closed, _ = wait_for(lambda control, _: control["revoked"] == 2 and not control["solarbk_heartbeat"])
            print("NB03_LAN_PHASE solarbk_closed", flush=True)
            wait_for(lambda _, status: status["replies"] >= base + 24)
            report["solarbk"] = {"pending": pending, "pair": pair, "split": split, "lost": lost, "closed": closed}
            return report

        def recover_connector_runtime(self, runtime, connector, site_power, rtu, tcp, config):
            from nb03_iec104_master import Peer

            def stats():
                return self.command(connector, '{"mode":"iec104_stats"}', "iec104_stats")

            def active_power():
                with socket.create_connection((LAN_ADDRESS, config["port"]), timeout=2,
                                              source_address=(LAN_ADDRESS, 0)) as connection:
                    peer = Peer(connection)
                    peer.set_started(True)
                    peer.gi(config["common_address"])
                    return struct.unpack_from("<fB", peer.asdu(20, 13), 9)

            deadline = time.monotonic() + 3
            while True:
                samples = self.command(rtu, "evn-power", "rtu_power")["samples"]
                pcs = self.command(tcp, "site-power", "tcp_power")["sample"]
                if pcs and pcs["quality"] == 1 and all(point and point["quality"] == 1 for point in samples):
                    break
                self.assertLess(time.monotonic(), deadline, "recovery fixture has no fresh device samples")
                time.sleep(0.025)
            view = self.command(site_power, json.dumps({"mode": "evn_capture", "samples": samples + [pcs]}),
                                "evn_published")["projection"]
            before = stats()
            self.assertEqual(before["ipc_epoch_changes"], 0)
            self.assertTrue(self.command(runtime, "telemetry " + json.dumps(view), "telemetry_offered")["published"])
            deadline = time.monotonic() + 3
            while stats()["ipc_updates"] == before["ipc_updates"]:
                self.assertLess(time.monotonic(), deadline, "Connector did not accept pre-crash telemetry")
                time.sleep(0.025)
            self.assertEqual(view["fields"][0][0], 1)
            self.assertEqual(active_power(), (view["fields"][0][1], 0))
            cursor = self.command(connector, '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")["cursor"]
            old_pid = runtime.pid
            runtime.kill()
            self.assertEqual(runtime.wait(timeout=5), -signal.SIGKILL)
            deadline = time.monotonic() + 4
            while active_power() != (0, 0x80):
                self.assertLess(time.monotonic(), deadline, "stopped Runtime kept GOOD telemetry")
                time.sleep(0.05)
            self.assertIsNone(connector.poll())
            runtime = self.start(*runtime.args)
            self.event(runtime, "listening")
            self.assertTrue(self.command(runtime, "start", "runtime_started")["started"])
            stamp = time.monotonic_ns()
            view.update(sequence=1, captured_ns=stamp, max_age_ms=5000)
            view["fields"] = [[0, None, None, None] for _ in view["fields"]]
            view["fields"][0] = [1, 3.5, stamp, stamp]
            view["limit"] = [0, None, None, None]
            self.assertTrue(self.command(runtime, "telemetry " + json.dumps(view), "telemetry_offered")["published"])
            deadline = time.monotonic() + 4
            while True:
                after = stats()
                if after["ipc_epoch_changes"] == 1:
                    break
                self.assertLess(time.monotonic(), deadline, ("Connector did not recover the new epoch", after))
                time.sleep(0.025)
            self.assertEqual(after["ipc_sequence"], 1)
            self.assertGreater(after["ipc_updates"], before["ipc_updates"])
            self.assertEqual(active_power(), (3.5, 0))
            archive = self.command(connector, '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
            self.assertEqual((archive["cursor"], archive["faults"]), (cursor, 0))
            print("CONNECTOR_RUNTIME_RECOVERED", flush=True)
            return runtime, {"old_runtime_pid": old_pid, "new_runtime_pid": runtime.pid, "connector_pid": connector.pid,
                             "invalid_while_runtime_down": True, "recovered_kw": 3.5, "sequence": after["ipc_sequence"],
                             "epoch_changes": after["ipc_epoch_changes"], "archive_cursor": archive["cursor"]}

        def run_iec104(self, rtu, tcp, site_power, config, connector=None, seeded_quota=False, runtime=None):
            listener = connector or site_power
            connector_captures = 0
            last_offered = 0

            def stats():
                return self.command(listener, '{"mode":"iec104_stats"}', "iec104_stats")

            def refresh():
                nonlocal connector_captures, last_offered
                rtu_samples = self.command(rtu, "evn-power", "rtu_power")["samples"]
                pcs = self.command(tcp, "site-power", "tcp_power")["sample"]
                if pcs and pcs["quality"] == 1 and all(point and point["quality"] == 1 for point in rtu_samples):
                    view = self.command(site_power, json.dumps({"mode": "evn_capture", "samples": rtu_samples + [pcs]}),
                                        "evn_published")
                    self.assertEqual((view["p_out_kw"], view["fault"]), (2.5, False))
                    if connector is not None:
                        frame = "telemetry " + json.dumps(view["projection"], separators=(",", ":"))
                        self.assertTrue(self.command(runtime, frame, "telemetry_offered")["published"])
                        if not connector_captures:
                            self.assertFalse(self.command(runtime, frame, "telemetry_offered")["published"])
                            direct = json.dumps({"mode": "publish", "projection": view["projection"]})
                            self.command(connector, direct, "connector_rejected")
                        connector_captures += 1
                        last_offered = view["sequence"]
                    return True
                return False

            def wait_for_capture():
                deadline = time.monotonic() + 2
                while not refresh():
                    self.assertLess(time.monotonic(), deadline, "IEC104 live capture missing")
                    time.sleep(0.025)
                while connector is not None and stats()["ipc_sequence"] < last_offered:
                    self.assertLess(time.monotonic(), deadline, "Connector did not receive the current snapshot over ZeroMQ")
                    time.sleep(0.025)

            def wait_for(predicate, publish=False):
                deadline = time.monotonic() + 5
                refresh_at = time.monotonic()
                while time.monotonic() < deadline:
                    report = stats()
                    if predicate(report):
                        return report
                    if publish and time.monotonic() >= refresh_at:
                        refresh()
                        refresh_at = time.monotonic() + 0.1
                    time.sleep(0.025)
                self.fail(("IEC104 phase timed out", report))

            wait_for_capture()
            print("NB03_LAN_PHASE iec104_live", flush=True)
            live = wait_for(lambda item: item["interrogations"] >= 2 and item["skipped_batches"] > 0 and
                            item["max_open"] == config["max_clients"], publish=True)
            self.assertGreaterEqual(live["activated"], 3)
            self.assertGreaterEqual(live["deactivated"], 1)
            self.assertEqual(live["rejected"], 1)
            self.assertGreater(live["periodic_batches"], 0)
            time.sleep(1.05)
            print("NB03_LAN_PHASE iec104_stale", flush=True)
            wait_for(lambda item: item["interrogations"] >= 3 and item["closed"] >= 2)
            wait_for_capture()
            print("NB03_LAN_PHASE iec104_restored", flush=True)
            final = wait_for(lambda item: item["interrogations"] >= 4 and item["closed"] >= 3, publish=True)
            self.assertEqual(final["max_open"], config["max_clients"])
            evidence = {"live": live, "final": final}
            if "archive" in config:
                def archive():
                    state = self.command(listener, '{"mode":"iec104_archive_stats"}', "iec104_archive_stats")
                    state["quota_observed"] = state["quota_observed"] or seeded_quota
                    return state

                def wait_for_cursor(expected, connections_closed):
                    result = wait_for(lambda item: item["closed"] >= connections_closed and archive()["cursor"] >= expected,
                                      publish=True)
                    state = archive()
                    self.assertEqual((state["cursor"], state["faults"]), (expected, 0))
                    return result, state

                reboot = "sbk_archive_boot=2" in Path("/proc/cmdline").read_text().split()
                before_replay = archive_device_written_bytes()
                initial = archive()
                self.assertEqual((initial["cursor"], initial["last_sequence"], initial["records"], initial["expired"],
                                  initial["faults"], initial["quota_observed"]),
                                 (3 if reboot else 0, 7, 6, 1, 0, not reboot))
                if reboot:
                    print("NB03_LAN_PHASE archive_after_reboot", flush=True)
                    wait_for_cursor(7, final["closed"])
                    print("NB03_LAN_PHASE archive_final_ack", flush=True)
                    _, checkpoint = wait_for_cursor(7, final["closed"] + 1)
                    print("NB03_LAN_PHASE archive_restored", flush=True)
                else:
                    print("NB03_LAN_PHASE archive_first", flush=True)
                    wait_for_cursor(2, final["closed"])
                    print("NB03_LAN_PHASE archive_first_ack", flush=True)
                    dropped, disconnected = wait_for_cursor(2, final["closed"] + 1)
                    print("NB03_LAN_PHASE archive_reconnect", flush=True)
                    wait_for_cursor(3, dropped["closed"])
                    print("NB03_LAN_PHASE archive_second_ack", flush=True)
                    _, checkpoint = wait_for_cursor(3, dropped["closed"] + 1)
                    print("NB03_LAN_PHASE archive_checkpointed", flush=True)
                    evidence["archive_disconnected"] = disconnected
                disk = os.statvfs("/archive")
                evidence["archive"] = {"initial": initial, "checkpoint": checkpoint, "reboot": reboot,
                                       "replay_device_write_bytes": archive_device_written_bytes() - before_replay,
                                       "boot_id": Path("/proc/sys/kernel/random/boot_id").read_text().strip(),
                                       "volume_kib": disk.f_blocks * disk.f_frsize // 1024,
                                       "volume_used_kib": (disk.f_blocks - disk.f_bfree) * disk.f_frsize // 1024,
                                       "db_files": {item.name: item.stat().st_size for item in Path("/archive").glob("evn.db*")}}
            if connector is not None:
                observed = stats()
                self.assertGreater(observed["ipc_updates"], 0)
                self.assertGreater(observed["ipc_unavailable"], 0)
                evidence["connector"] = {"offered": connector_captures, "ipc_updates": observed["ipc_updates"],
                                         "ipc_unavailable": observed["ipc_unavailable"], "duplicate_rejected": True,
                                         "direct_feed_rejected": True, "distinct_process": connector.pid != runtime.pid}
            if "control" not in config:
                return evidence

            def owner_stats():
                return self.command(site_power, '{"mode":"evn_control_stats"}', "evn_control_stats")

            def pause(value):
                self.command(site_power, json.dumps({"mode": "evn_control_pause", "paused": value}), "evn_control_paused")

            wait_for_capture()
            print("NB03_LAN_PHASE iec104_commands", flush=True)
            before_cancel = wait_for(lambda item: item["committed"] == 4 and item["denied"] >= 6, publish=True)
            self.assertEqual((before_cancel["accepted"], before_cancel["retired"]), (4, 0))
            policy = owner_stats()
            self.assertEqual((policy["revision"], policy["stored_import_w"], policy["setpoint_enabled"]), (5, 10000, True))
            pause(True)
            print("NB03_LAN_PHASE iec104_revoke", flush=True)
            wait_for(lambda item: item["retired"] == 1, publish=True)
            revoked = owner_stats()
            self.assertEqual((revoked["accepted"], revoked["committed"], revoked["revoked"], revoked["expired"]), (5, 4, 1, 0))
            self.assertEqual((revoked["revision"], revoked["stored_import_w"]), (5, 10000))
            pause(False)
            print("NB03_LAN_PHASE iec104_revoked", flush=True)
            checked = wait_for(lambda item: item["denied"] >= 7 and item["interrogations"] >= 6, publish=True)
            evidence["control"] = {"iec104": checked, "owner": owner_stats()}
            print("NB03_LAN_PHASE iec104_commands_done", flush=True)
            return evidence

        def stop_archive_process(self, site_power, archive_result):
            before_exit = archive_device_written_bytes()
            crash = not archive_result["reboot"] and "sbk_archive_crash=1" in Path("/proc/cmdline").read_text().split()
            if crash:
                self.assertIsNone(site_power.poll())
                site_power.kill()
                self.assertEqual(site_power.wait(timeout=5), -signal.SIGKILL)
            else:
                stopped = "connector_stopped" if CONNECTOR_IMAGE else "site_power_stopped"
                self.command(site_power, "quit", stopped)
                self.assertEqual(site_power.wait(timeout=5), 0)
            archive_result["exit_device_write_bytes"] = archive_device_written_bytes() - before_exit
            if not crash:
                archive_result["process_exit"] = {"mode": "clean"}
                return

            import sqlite3

            wal_bytes = Path("/archive/evn.db-wal").stat().st_size
            self.assertGreater(wal_bytes, 32, "expected committed WAL frames after SIGKILL")
            # Inspect a copy with no WAL sibling. No connection opens the live
            # database between the crash and the next boot.
            main_file = self.base / "archive-main-only.db"
            shutil.copyfile("/archive/evn.db", main_file)
            with closing(sqlite3.connect(f"{main_file.as_uri()}?mode=ro&immutable=1", uri=True)) as db:
                main_cursor, = db.execute("SELECT cursor FROM station WHERE id=1").fetchone()
            self.assertLess(main_cursor, archive_result["checkpoint"]["cursor"])
            archive_result["process_exit"] = {"mode": "sigkill", "main_db_cursor": main_cursor,
                                              "wal_bytes": wal_bytes}
            print("QEMU_ARCHIVE_PROCESS_EXIT " + json.dumps(archive_result["process_exit"]), flush=True)

        def managed_polling(self):
            from manager_polling_test import exercise
            from gateway_boot_test import boot
            from nb03_iec104_master import Peer

            self.assertTrue(DIRECT_IMAGE)
            baseline = n3.snapshot()
            root = Path("/store/managed-polling")
            root.mkdir(mode=0o700, exist_ok=True)
            dns = self.base / "dns"
            dns.mkdir(mode=0o700)
            self.resolver = dns / "resolv.conf"
            memory = []
            reboot = "sbk_manager_boot=2" in Path("/proc/cmdline").read_text().split()

            def network_ready(gateway, info):
                self.assertIsNone(gateway.snapshot()["connector"]["pid"])
                self.assertEqual(gateway.snapshot()["connector"]["restarts"], info.get("injected_connector_restarts", 0))
                busybox, _ = n3.tools(Path("/n3"))
                hook = self.base / "dhcp-event"
                shutil.copyfile(n3.FIXTURES / "dhcp_event.py", hook)
                hook.chmod(0o555 if "network_credentials" in info else 0o500)
                if "network_credentials" in info:
                    self.base.chmod(0o755)
                    os.chown(dns, info["network_credentials"]["uid"], info["network_credentials"]["gid"])
                    dns.chmod(0o700)
                args = (AGENT, info["paths"]["manager-rpc"], info["paths"]["manager-keys"], HARDWARE,
                        "dhcp-virtio", *dut, *supervisor, tag, -1, 0, busybox, hook, dns)
                def launch_agent():
                    if "network_credentials" in info:
                        init_namespace = os.open("/proc/1/ns/net", os.O_RDONLY | os.O_CLOEXEC)
                        try:
                            child = subprocess.Popen([str(argument) for argument in (*args, "--init-netns-fd", init_namespace)],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0, pass_fds=(init_namespace,),
                                preexec_fn=lambda: info["credential_module"].enter_credentials(info["network_credentials"]))
                        finally:
                            os.close(init_namespace)
                        self.addCleanup(self.cleanup_child, child)
                    else:
                        child = self.start(*args)
                    self.addCleanup(self.cleanup_agent, child)
                    try:
                        self.event(child, "registered")
                    except AssertionError:
                        os.set_blocking(child.stderr.fileno(), False)
                        try:
                            diagnostic = os.read(child.stderr.fileno(), 4096).decode(errors="replace")
                        except BlockingIOError:
                            diagnostic = "no_stderr"
                        print("NET_AGENT_START_DIAGNOSTIC " + json.dumps({"pid": child.pid, "exit": child.poll(), "stderr": diagnostic}), flush=True)
                        raise
                    if "network_credentials" in info:
                        status = Path(f"/proc/{child.pid}/status").read_text()
                        self.assertIn("Uid:\t21004\t21004\t21004\t21004", status)
                        self.assertIn("NoNewPrivs:\t1", status)
                        self.assertIn("CapEff:\t0000000000003400", status)
                        info["network_identity_verified"] = True
                    return child

                agent = launch_agent()

                def apply():
                    self.assertTrue(gateway.command("manager", "apply", "apply")["accepted"])
                    pid = self.event(agent, "discovering")["pid"]
                    self.assertEqual(self.event(agent, "applied")["revision"], 1)
                    self.assert_lease()
                    self.assert_lan()
                    return pid

                pid = apply()

                def check_wan(gateway, power):
                    nonlocal agent
                    descriptor = os.pidfd_open(pid)
                    try:
                        self.assertEqual(n3.namespace(f"/proc/{pid}/ns/net"), dut)
                        signal.pidfd_send_signal(descriptor, signal.SIGKILL)
                    finally:
                        os.close(descriptor)
                    self.event(agent, "lease_lost")
                    self.assertFalse(n3.ip_json("-4", "route", "show", "default"))
                    self.assert_lan()
                    power("wan_down")
                    apply()
                    power("wan_restored")
                    self.finish(agent)
                    runtime_pid = gateway.snapshot()["runtime"]["pid"]
                    gateway.wait(lambda state: state["connector"]["pid"] is None and state["runtime"]["pid"] == runtime_pid)
                    info["lan_gate_closed"] = True
                    agent = launch_agent()
                    apply()
                    gateway.wait(lambda state: state["connector"]["ready"] and state["runtime"]["pid"] == runtime_pid)
                    self.assertEqual(gateway.snapshot()["connector"]["restarts"], info.get("injected_connector_restarts", 0))
                    power("lan_restored")
                    self.finish(agent)

                check_wan.close = lambda: self.finish(agent)
                return check_wan

            def observe(gateway, phase):
                deadline = time.monotonic() + 6
                while True:
                    with socket.create_connection((LAN_ADDRESS, 2404), timeout=2) as connection:
                        peer = Peer(connection)
                        peer.set_started(True)
                        peer.gi(4660)
                        value = struct.unpack_from("<fB", peer.asdu(20, 13), 9)
                    if value == (2.5, 0):
                        break
                    self.assertLess(time.monotonic(), deadline, value)
                    gateway.drain()
                counters = kib_fields(Path("/proc/meminfo"), {"MemTotal", "MemAvailable", "SwapTotal"})
                self.assertEqual(counters["SwapTotal"], 0)
                self.assertGreaterEqual(counters["MemAvailable"] * 4, counters["MemTotal"])
                state = gateway.snapshot()
                pss = {name: kib_fields(Path(f"/proc/{item['pid']}/smaps_rollup"), {"Pss"})["Pss"] for name, item in state.items()}
                pss["supervisor"] = kib_fields(Path(f"/proc/{gateway.child.pid}/smaps_rollup"), {"Pss"})["Pss"]
                memory.append({"phase": phase, "available_kib": counters["MemAvailable"], "pss_kib": pss})
                before = gateway.command("connector", '{"mode":"iec104_stats"}', "iec104_stats")["interrogations"]
                print("MANAGER_POLL_PHASE " + phase, flush=True)
                deadline = time.monotonic() + 8
                while True:
                    report = gateway.command("connector", '{"mode":"iec104_stats"}', "iec104_stats")
                    if report["interrogations"] > before and report["opened"] == report["closed"]:
                        break
                    self.assertLess(time.monotonic(), deadline, (phase, report))
                    time.sleep(0.05)

            result = exercise(MANAGER, "/bin/sbk-edge-runtime-service", RUNTIME, "/bin/sbk-edge-connector",
                "/bin/dv01-rtu-lab", "/bin/dv02-tcp-lab", HARDWARE, root,
                bootstrap=lambda info, start: boot(info, start, "/checkpoint/sbk-edge-supervisor.py", network_ready, observe, reboot,
                    reset=Path("/checkpoint/startup-reset").is_file(),
                    provision_script="/checkpoint/sbk-edge-provision.py" if Path("/checkpoint/service-permissions").is_file() else None,
                    health_reporting=Path("/checkpoint/service-health").is_file(), time_service=Path("/checkpoint/time-service").is_file(),
                    update_lab="/bin/sbk-edge-update-lab" if Path("/checkpoint/ota-confirmation").is_file() else None),
                profiles_override=(METER_PROFILE, INVERTER_PROFILE, PCS_PROFILE), site_fixture=FIXTURES / "site.json",
                tcp_port=15021, interface=lan, address=LAN_ADDRESS)
            self.assertEqual(n3.snapshot(), baseline)
            result.update(boot_id=Path("/proc/sys/kernel/random/boot_id").read_text().strip(), memory=memory)
            print("WAN_LAN_RESULT " + json.dumps({"manager_polling": result, "wan_lease_removed_and_reapplied": True}), flush=True)

        def test_wan_lan(self):
            if Path("/checkpoint/manager-polling").is_file():
                self.managed_polling()
                return
            n3_root = Path("/n3")
            dns = self.base / "dns"
            dns.mkdir(mode=0o700)
            self.resolver = dns / "resolv.conf"
            network = read_json(n3.FIXTURES / "dhcp-2eth.json")
            # Retain the same hardware digest for Runtime, Manager and the agent.
            roles = {port["role"]: port["port_id"] for port in read_json(FIXTURES / "network-2eth.json")["ethernet"]}
            for port in network["ethernet"]:
                port["port_id"] = roles[port["role"]]
            network_file = self.base / "network.json"
            network_file.write_text(json.dumps(network), encoding="utf-8")
            store = Path("/store/config")
            store.mkdir(mode=0o700)
            runtime_endpoint, runtime_keys = (self.base / name for name in ("r", "rk"))
            for path in (runtime_endpoint, runtime_keys):
                path.mkdir(mode=0o700)
            subprocess.run([RUNTIME, "keys", runtime_keys], check=True, timeout=5, stdout=subprocess.DEVNULL)
            if CONNECTOR_IMAGE:
                subprocess.run([RUNTIME, "telemetry-key", runtime_keys], check=True, timeout=5, stdout=subprocess.DEVNULL)

            with (nullcontext() if DIRECT_IMAGE else n3.Lab(n3_root, self.base, supervisor, tag)) as lab:
                direct_baseline = n3.snapshot() if DIRECT_IMAGE else None
                mode = "serve-256mib" if ARM64_IMAGE else "serve"
                runtime_mode = "serve-256mib-telemetry" if CONNECTOR_IMAGE else mode
                runtime = self.start(RUNTIME, runtime_mode, runtime_endpoint, runtime_keys, HARDWARE)
                self.event(runtime, "listening")
                self.assertTrue(self.command(runtime, "start", "runtime_started")["started"])
                self.assertFalse((runtime_endpoint / "status.sock").exists())
                manager_fixtures = (FIXTURES,) if ARM64_IMAGE else ()
                manager = self.start(MANAGER, mode, self.endpoint, self.keys, store, network_file, *manager_fixtures)
                self.event(manager, "listening")
                busybox, _ = n3.tools(n3_root)
                if DIRECT_IMAGE:
                    hook = self.base / "dhcp-event"
                    shutil.copyfile(n3.FIXTURES / "dhcp_event.py", hook)
                    hook.chmod(0o500)
                    if Path("/checkpoint/dhcp-trace").is_file():
                        original = shlex.quote(str(hook))
                        event_log = shlex.quote(str(self.base / "dhcp-events.log"))
                        hook = self.base / "dhcp-trace"
                        hook.write_text(f'#!/bin/sh\ncase "$1" in bound|renew|deconfig) printf "%s\\n" "$1" >> {event_log};; esac\n'
                                        f'exec {original} "$@"\n')
                        hook.chmod(0o500)
                    dhcp_mode, peer_fd, peer_index, pass_fds = "dhcp-virtio", -1, 0, ()
                else:
                    hook = lab.hook
                    dhcp_mode, peer_fd, peer_index, pass_fds = "dhcp", lab.peer_fd, lab.peer_index, (lab.peer_fd,)
                args = (AGENT, self.endpoint, self.keys, HARDWARE, dhcp_mode, *dut, *supervisor,
                        tag, peer_fd, peer_index, busybox, hook, dns)
                agent = subprocess.Popen([str(arg) for arg in args], pass_fds=pass_fds, stdin=subprocess.PIPE,
                                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
                self.addCleanup(self.cleanup_agent, agent)
                self.event(agent, "registered")
                client_pid = self.apply_dhcp(manager, agent)
                self.assert_lan()
                if Path("/checkpoint/runtime-polling").is_file():
                    from runtime_polling_test import exercise

                    self.assertTrue(self.command(runtime, "quit", "stopped")["runtime_stopped"])
                    self.assertEqual(runtime.wait(timeout=5), 0)
                    polling_root = self.base / "device-polling"
                    polling_root.mkdir(mode=0o700)

                    def lose_wan():
                        descriptor = os.pidfd_open(client_pid)
                        try:
                            self.assertEqual(n3.namespace(f"/proc/{client_pid}/ns/net"), dut)
                            signal.pidfd_send_signal(descriptor, signal.SIGKILL)
                        finally:
                            os.close(descriptor)
                        self.event(agent, "lease_lost")
                        self.assertFalse(n3.ip_json("-4", "route", "show", "default"))
                        self.assert_lan()

                    def restore_wan():
                        self.apply_dhcp(manager, agent)
                        self.assert_lan()

                    result = exercise(RUNTIME, "/bin/sbk-edge-connector", "/bin/dv01-rtu-lab", "/bin/dv02-tcp-lab",
                                      HARDWARE, (METER_PROFILE, INVERTER_PROFILE, PCS_PROFILE), polling_root,
                                      lan, LAN_ADDRESS, True, lose_wan, restore_wan)
                    self.finish(agent)
                    self.finish(manager)
                    self.assertEqual(n3.snapshot(), direct_baseline)
                    print("WAN_LAN_RESULT " + json.dumps({"runtime_polling": result, "wan_lease_removed_and_reapplied": True}), flush=True)
                    return
                if Path("/checkpoint/carrier-probe").is_file():
                    self.probe_carrier()

                services = {"runtime": runtime, "manager": manager, "net_agent": agent}
                fixture_mode = "serve-snapshot" if SNAPSHOT_PROBE else "serve"
                rtu_reads = {}
                rtu = None
                meter = None
                inverter = None
                branch = None
                control_limits_result = None
                evn_result = None
                nb03_config = read_json(EVN_FIXTURE) if EVN_FIXTURE.is_file() else {}
                solarbk_control = "control" in nb03_config.get("solarbk", {})
                iec104_config = nb03_config.get("iec104")
                iec104_control = "control" in (iec104_config or {})
                iec104_archive = "archive" in (iec104_config or {})
                evn_control = "writer_address" in nb03_config and not iec104_control
                ct03_enabled = CONTROL_LIMITS_RTU.is_file()
                site_power_enabled = SITE_POWER_CONFIG.is_file()
                if Path("/bin/dv01-rtu-lab").is_file():
                    rtu_hardware = CONTROL_LIMITS_RTU if ct03_enabled else HARDWARE
                    if INVERTER_PROFILE.is_file():
                        mode = "serve-control-limits" if ct03_enabled else "serve-site-power" if site_power_enabled else "serve-profiles"
                        rtu_args = (mode, rtu_hardware, METER_PROFILE, INVERTER_PROFILE)
                    elif METER_PROFILE.is_file():
                        rtu_args = ("serve-meter", HARDWARE, METER_PROFILE)
                    else:
                        rtu_args = (fixture_mode, HARDWARE)
                    rtu = self.start("/bin/dv01-rtu-lab", *rtu_args)
                    bus_ids = {port["id"] for port in read_json(rtu_hardware)["rs485_ports"]}
                    self.assertEqual(self.event(rtu, "rtu_ready")["buses"], len(bus_ids))
                    services["rtu_lab"] = rtu

                tcp_reads = {}
                tcp = None
                pcs_reads = {}
                pcs_scenarios = {}
                pcs_feedback = {}
                arbitration_result = None
                bess_result = None
                pcs_enabled = PCS_PROFILE.is_file()
                if TCP_LAB.is_file():
                    mode = "serve-site-power" if site_power_enabled else "serve-pcs"
                    if ARBITRATION_PROBE:
                        self.assertTrue(pcs_enabled and site_power_enabled)
                        mode = "serve-arbitration"
                    if BESS_PROBE:
                        self.assertTrue(ARBITRATION_PROBE)
                        mode = "serve-bess"
                    tcp_args = (mode, PCS_PROFILE) if pcs_enabled else (fixture_mode,)
                    tcp = self.start(TCP_LAB, *tcp_args)
                    started = self.event(tcp, "tcp_ready")
                    self.assertGreater(started["healthy_reads"], 0)
                    self.assertGreater(started["silent_timeouts"], 0)
                    services["tcp_lab"] = tcp

                def read_rtu_counts(phase):
                    if rtu is None:
                        return
                    reads = self.command(rtu, "stats", "rtu_stats")["reads"]
                    self.assertEqual(set(reads), bus_ids)
                    previous = next(reversed(rtu_reads.values()), {})
                    for bus_id, count in reads.items():
                        self.assertGreater(count, previous.get(bus_id, 0), (phase, bus_id))
                    rtu_reads[phase] = reads

                def read_tcp_counts(phase):
                    if tcp is None:
                        return
                    event = self.command(tcp, "stats", "tcp_stats")
                    previous = next(reversed(tcp_reads.values()), {})
                    self.assertGreater(event["healthy_reads"], previous.get("healthy_reads", 0), phase)
                    self.assertGreaterEqual(event["silent_timeouts"], previous.get("silent_timeouts", 1), phase)
                    tcp_reads[phase] = {key: event[key] for key in ("healthy_reads", "silent_timeouts")}
                    if pcs_enabled:
                        self.assertGreater(event["pcs_reads"], next(reversed(pcs_reads.values()), 0), phase)
                        pcs_reads[phase] = event["pcs_reads"]

                fleet = None
                fleet_phases = {}
                fleet_config = None
                if FLEET_CONFIG.is_file():
                    fleet_config = read_json(FLEET_CONFIG)
                    fleet = self.start("/bin/dv06-fleet-lab", "serve", FLEET_CONFIG, PCS_PROFILE)
                    self.event(fleet, "fleet_ready")
                    services["fleet_lab"] = fleet

                def read_fleet_counts(phase):
                    if fleet is None:
                        return
                    event = self.command(fleet, "stats", "fleet_stats")
                    count = event["sweeps_completed"]
                    self.assertGreaterEqual(count, next(reversed(fleet_phases.values()), 0), phase)
                    fleet_phases[phase] = count
                    return len(event["levels"])

                site_power = None
                connector = None
                seeded_quota = False
                site_power_result = None
                archive_open_device_write_bytes = 0
                if site_power_enabled:
                    self.assertTrue(rtu and tcp and INVERTER_PROFILE.is_file() and pcs_enabled)
                    site_power_config = read_json(SITE_POWER_CONFIG)
                    extras = (EVN_FIXTURE, lan) if EVN_FIXTURE.is_file() else ()
                    archive_before_open = archive_device_written_bytes() if iec104_archive else 0
                    if CONNECTOR_IMAGE:
                        self.assertTrue(iec104_archive and not iec104_control)
                        reboot = "sbk_archive_boot=2" in Path("/proc/cmdline").read_text().split()
                        if not reboot:
                            seeded = subprocess.run(["/bin/ct01-site-power-lab", "--seed-iec104-archive", str(EVN_FIXTURE)],
                                                    check=True, capture_output=True, timeout=5)
                            seed = json.loads(seeded.stdout)
                            self.assertEqual(seed["event"], "archive_fixture_seeded")
                            self.assertTrue(seed["quota_observed"])
                            seeded_quota = True
                        source_config = self.base / "connector-source.json"
                        source_config.write_text(json.dumps({key: value for key, value in nb03_config.items() if key != "iec104"}
                                                           | {"connector_feed": True}), encoding="utf-8")
                        extras = (source_config, lan)
                        listener_config = {key: value for key, value in iec104_config.items()
                                           if key not in {"simulated_utc_at_start_ms", "archive"}}
                        listener_config.update(address=LAN_ADDRESS, lan_interface=lan)
                        listener_config["archive"] = {key: value for key, value in iec104_config["archive"].items()
                                                      if key != "seed_fixture"}
                        listener_config["archive"].update(path="/archive/evn.db", max_db_pages=2048)
                        connector_config = self.base / "connector.json"
                        ipc_config = {"endpoint_directory": str(runtime_endpoint), "secret_key_file": str(runtime_keys / "connector.secret"),
                                      "public_key_file": str(runtime_keys / "connector.public"), "server_key_file": str(runtime_keys / "server.public")}
                        connector_config.write_text(json.dumps({"schema_version": 1, "iec104": listener_config, "runtime_ipc": ipc_config,
                                                               "fixture_utc_ms": iec104_config["simulated_utc_at_start_ms"]}),
                                                    encoding="utf-8")
                        connector = self.start("/bin/sbk-edge-connector", connector_config, "--fixture-stdin")
                        self.assertEqual(self.event(connector, "connector_ready")["archive_faults"], 0)
                        services["connector"] = connector
                    site_power = self.start("/bin/ct01-site-power-lab", SITE_POWER_CONFIG, *extras)
                    self.event(site_power, "site_power_ready")
                    if connector is not None:
                        paths = lambda child: {item.resolve() for item in Path(f"/proc/{child.pid}/fd").iterdir()}
                        self.assertIn(Path("/archive/evn.db"), paths(connector))
                        self.assertNotIn(Path("/archive/evn.db"), paths(site_power))
                    if iec104_archive:
                        archive_open_device_write_bytes = archive_device_written_bytes() - archive_before_open
                    services["site_power_lab"] = site_power
                    site_power_result = {"phases": {}, "pcs_w_seen": [], "gates": {}}
                pcs_w_seen = set()

                def collect_site_power(phase, duration):
                    if site_power is None:
                        return
                    results = site_power_result["phases"]
                    stats = results.setdefault(phase, {"reasons": {}, "eval_ns_max": 0,
                                                       "sample_skew_ns_max": 0, "oldest_age_ns_max": 0})
                    def evaluate(samples, mode):
                        request = json.dumps({"samples": samples, "mode": mode}, separators=(",", ":"))
                        return self.command(site_power, request, "site_power")

                    deadline = time.monotonic() + duration
                    while time.monotonic() < deadline:
                        samples = self.command(rtu, "site-power", "rtu_power")["samples"]
                        samples.append(self.command(tcp, "site-power", "tcp_power")["sample"])
                        event = evaluate(samples, "normal")
                        reason = event["reason"]
                        stats["reasons"][reason] = stats["reasons"].get(reason, 0) + 1
                        stats["eval_ns_max"] = max(stats["eval_ns_max"], event["eval_ns"])
                        if reason == "curtail":
                            self.assertEqual((event["pcc_w"], event["pv_w"]), (-2500, 28000))
                            self.assertIn(event["pcs_w"], {1700, 0, -200})
                            self.assertEqual(event["load_w"], 25500 + event["pcs_w"])
                            self.assertEqual(event["proposal_w"], event["load_w"])
                            for field, limit_key in (("sample_skew_ns", "max_sample_skew_ms"),
                                                     ("oldest_age_ns", "max_age_ms")):
                                self.assertLessEqual(event[field], site_power_config[limit_key] * 1_000_000)
                                stats[field + "_max"] = max(stats[field + "_max"], event[field])
                            pcs_w_seen.add(event["pcs_w"])
                            if not site_power_result["gates"]:
                                for mode, expected in (("expired", "pcc_stale"), ("owner_unavailable", "owner_unavailable")):
                                    gated = evaluate(samples, mode)
                                    self.assertEqual(gated["reason"], expected, gated)
                                    self.assertIsNone(gated["proposal_w"])
                                    if mode == "expired":
                                        self.assertEqual(gated["pcc_stale"], 1)
                                    site_power_result["gates"][mode] = expected
                        else:
                            self.assertIn(reason, {"binding_or_capability_mismatch", "pcc_incomplete",
                                                  "pcc_stale", "production_incomplete", "sample_skew"}, event)
                            self.assertIsNone(event["proposal_w"])
                        time.sleep(0.05)
                    self.assertGreater(stats["reasons"].get("curtail", 0), 0, (phase, stats))

                sampler = MemorySampler(services)
                with ThreadPoolExecutor(max_workers=1) as executor:
                    sampled = executor.submit(sampler.run)
                    load = None
                    try:
                        load_args = ("--iec104-control",) if iec104_control else ("--iec104",) if iec104_config else ("--solarbk-control",) if solarbk_control else (
                            ("--evn-control",) if evn_control else ())
                        load = self.start("/bin/wan-lan-load", self.endpoint, self.keys, runtime_endpoint, runtime_keys, *load_args)
                        self.event(load, "load_ready")
                        read_rtu_counts("ipc_started")
                        read_tcp_counts("ipc_started")
                        read_fleet_counts("ipc_started")
                        time.sleep(0.5)
                        self.assert_load_active(load, "steady")
                        read_rtu_counts("steady")
                        read_tcp_counts("steady")
                        measured_levels = read_fleet_counts("steady")
                        collect_site_power("steady", 2.5)
                        if EVN_FIXTURE.is_file():
                            self.assert_load_active(load, "nb03 begin")
                            evn_result = self.run_evn_master(rtu, tcp, site_power)
                            if evn_control:
                                evn_result["control"] = self.run_evn_control(rtu, tcp, site_power,
                                                                           evn_result["socket_stats"]["replies"])
                            if iec104_config:
                                evn_result["iec104"] = self.run_iec104(rtu, tcp, site_power, iec104_config, connector, seeded_quota, runtime)
                            self.assert_load_active(load, "nb03 finished")
                        if fleet_config is not None:
                            deadline = time.monotonic() + 4
                            while measured_levels < len(fleet_config["levels"]):
                                self.assertLess(time.monotonic(), deadline, "fleet levels did not finish in steady phase")
                                time.sleep(0.05)
                                measured_levels = read_fleet_counts("steady")
                            self.assert_load_active(load, "fleet ramp")

                        sampler.phase = "wan_loss"
                        if lab:
                            lab.peer_command("stop", "stopped")
                        # Trigger lease invalidation without waiting for lease expiry.
                        fd = os.pidfd_open(client_pid)
                        try:
                            self.assertEqual(n3.namespace(f"/proc/{client_pid}/ns/net"), dut)
                            self.assertIn(f"PPid:\t{agent.pid}\n", Path(f"/proc/{client_pid}/status").read_text())
                            signal.pidfd_send_signal(fd, signal.SIGKILL)
                        finally:
                            os.close(fd)
                        self.assertEqual(self.event(agent, "lease_lost")["revision"], REVISION)
                        self.assertFalse(n3.ip_json("-4", "route", "show", "default"))
                        wan_links = n3.ip_json("-4", "addr", "show", "dev", wan)
                        self.assertFalse(any(link["addr_info"] for link in wan_links))
                        self.assertFalse(self.resolver.exists())
                        self.assert_lan()
                        self.assertFalse(self.command(runtime, "stats", "stats")["failed"])
                        self.assertTrue(self.command(manager, "status", "status")["applied"])
                        time.sleep(0.5)
                        self.assert_load_active(load, "wan_loss")
                        read_rtu_counts("wan_loss")
                        read_tcp_counts("wan_loss")
                        read_fleet_counts("wan_loss")
                        collect_site_power("wan_loss", 0.8)

                        sampler.phase = "recovery"
                        if lab:
                            lab.peer_command("start", "started")
                        self.apply_dhcp(manager, agent)
                        self.assert_lan()
                        self.assert_load_active(load, "recovery")
                        read_rtu_counts("recovery")
                        read_tcp_counts("recovery")
                        read_fleet_counts("recovery")
                        collect_site_power("recovery", 0.8)
                        if ct03_enabled:
                            self.assert_load_active(load, "ct03 begin")
                            control_limits_result = self.run_control_limits(rtu, tcp, site_power)
                            self.assert_load_active(load, "ct03 finished")
                        stdout, stderr = load.communicate(timeout=15)
                        self.assertEqual(load.returncode, 0, (stdout, stderr))
                        workload = json.loads(stdout)
                        rounds = 96 if iec104_control else 72 if solarbk_control or iec104_config else 56 if evn_control else 40
                        self.assertEqual((workload["snapshot_ok"], workload["owner_status_ok"]), (rounds, rounds))
                    except Exception:
                        if load is not None and load.poll() is not None:
                            stdout, stderr = load.communicate(timeout=5)
                            print(f"IPC_LOAD_EXIT {load.returncode} {stdout!r} {stderr!r}", flush=True)
                        if runtime.poll() is None:
                            try:
                                print("RUNTIME_STATS " + json.dumps(self.command(runtime, "stats", "stats")), flush=True)
                            except (AssertionError, OSError) as error:
                                print(f"RUNTIME_STATS_UNAVAILABLE {error}", flush=True)
                        raise
                    finally:
                        sampler.stop.set()
                        sampled.result()

                self.assertEqual(set(sampler.stats), {"steady", "wan_loss", "recovery"})
                if connector is not None:
                    runtime, recovery = self.recover_connector_runtime(runtime, connector, site_power, rtu, tcp, iec104_config)
                    evn_result["iec104"]["runtime_recovery"] = recovery
                if site_power is not None:
                    if iec104_archive:
                        archive_result = evn_result["iec104"]["archive"]
                        archive_result["open_device_write_bytes"] = archive_open_device_write_bytes
                        self.stop_archive_process(connector or site_power, archive_result)
                    if not iec104_archive or connector is not None:
                        self.command(site_power, "quit", "site_power_stopped")
                        self.assertEqual(site_power.wait(timeout=5), 0)
                    self.assertEqual(pcs_w_seen, {-200, 0, 1700})
                    self.assertTrue(any(phase["reasons"].get("production_incomplete")
                                        for phase in site_power_result["phases"].values()))
                    site_power_result["pcs_w_seen"] = sorted(pcs_w_seen)
                fleet_result = None
                if fleet is not None:
                    fleet_result = self.command(fleet, "quit", "fleet_stopped")
                    self.assertEqual(fleet.wait(timeout=5), 0)
                    levels = fleet_result["levels"]
                    self.assertEqual([level["configured"] for level in levels], fleet_config["levels"])
                    self.assertEqual([level["carried_devices"] for level in levels], [0, *fleet_config["levels"][:-1]])
                    self.assertLessEqual(fleet_result["waiting_high_watermark"], fleet_config["waiting_capacity"])
                    self.assertGreater(fleet_phases["wan_loss"], fleet_phases["steady"])
                    self.assertGreater(fleet_result["sweeps_completed"], fleet_phases["recovery"])
                    for endpoint in fleet_config["responsive_endpoints"]:
                        self.assertEqual(fleet_result["connections_accepted"][endpoint], 1, endpoint)
                    self.assertGreater(fleet_result["requests"][fleet_config["silent_endpoint"]], 0)
                    for level in levels:
                        self.assertEqual(len(level["sweeps"]), 2)
                        self.assertEqual(sum(level["unit_ids_per_endpoint"].values()), level["configured"])
                        for sweep in level["sweeps"]:
                            self.assertEqual(sweep["good"], level["configured"] - 1)
                            self.assertEqual(sweep["unavailable"], 1)
                    fleet_result["network_phases"] = fleet_phases
                if rtu is not None:
                    final_rtu = self.command(rtu, "quit", "rtu_stopped")
                    self.assertEqual(final_rtu["snapshot_probe"], SNAPSHOT_PROBE)
                    final_reads = final_rtu["reads"]
                    self.assertEqual(rtu.wait(timeout=5), 0)
                    self.assertEqual(set(final_reads), bus_ids)
                    for bus_id, count in final_reads.items():
                        self.assertGreaterEqual(count, rtu_reads["recovery"][bus_id])
                    rtu_reads["stopped"] = final_reads
                    if METER_PROFILE.is_file():
                        meter = final_rtu["meter"]
                        self.assertEqual(meter["profile_id"], "schneider.pm5300")
                        self.assertEqual(meter["profile_revision"], 1)
                        self.assertGreater(meter["good"], 0)
                        self.assertGreater(meter["partial"], 0)
                        self.assertEqual(meter["good"] + meter["partial"], final_reads[meter["bus"]])
                    if INVERTER_PROFILE.is_file():
                        inverter = final_rtu["inverter"]
                        self.assertEqual(inverter["profile_id"], "sungrow.string-inverter")
                        self.assertEqual(inverter["profile_revision"], 1)
                        self.assertTrue(inverter["identity_verified"])
                        self.assertGreater(inverter["good"], 0)
                        self.assertGreater(inverter["partial"], 0)
                        self.assertEqual(inverter["good"] + inverter["partial"], final_reads[inverter["bus"]])
                    if ct03_enabled:
                        branch = final_rtu["branch"]
                        self.assertGreater(branch["good"], 0)
                        self.assertGreater(branch["partial"], 0)
                        self.assertEqual(branch["good"] + branch["partial"], final_reads[branch["bus"]])
                if tcp is not None:
                    final_tcp = self.command(tcp, "quit", "tcp_stopped")
                    self.assertEqual(final_tcp["snapshot_probe"], SNAPSHOT_PROBE)
                    self.assertEqual(tcp.wait(timeout=5), 0)
                    self.assertGreaterEqual(final_tcp["healthy_reads"], tcp_reads["recovery"]["healthy_reads"])
                    self.assertGreater(final_tcp["silent_timeouts"], tcp_reads["ipc_started"]["silent_timeouts"])
                    tcp_reads["stopped"] = {key: final_tcp[key] for key in ("healthy_reads", "silent_timeouts")}
                    if pcs_enabled:
                        pcs_reads["stopped"] = final_tcp["pcs_reads"]
                        pcs_scenarios = final_tcp["pcs_scenarios"]
                        self.assertEqual(set(pcs_scenarios), {"charging", "discharging", "idle", "inactive", "invalid", "faulted_pcs", "alarm", "missing_health"})
                        self.assertTrue(all(count > 0 for count in pcs_scenarios.values()), pcs_scenarios)
                        self.assertEqual(sum(pcs_scenarios.values()), final_tcp["pcs_reads"])
                        pcs_feedback = final_tcp["pcs_feedback"]
                        if ARBITRATION_PROBE:
                            arbitration_result = final_tcp["arbitration"]
                            self.assertTrue(arbitration_result["recovered"])
                            self.assertGreaterEqual(arbitration_result["readback_us"], 0)
                            self.assertLess(arbitration_result["readback_us"], arbitration_result["effect_us"])
                            self.assertLess(arbitration_result["effect_us"], 1_000_000)
                        if BESS_PROBE:
                            bess_result = final_tcp["bess"]
                            self.assertTrue(bess_result["complete"])
                            self.assertEqual((bess_result["charge_w"], bess_result["discharge_budget_w"]), (-200, 500))
                            for field in ("zero_effect_us", "charge_effect_us"):
                                self.assertGreater(bess_result[field], 0)
                                self.assertLess(bess_result[field], 1_000_000)
                        self.assertEqual(pcs_feedback, {"accepted": True, "simulated_dispatch": True, "rejected_mismatch": True,
                                                       "readback_verified": True, "effect_observed": True})
                self.finish(agent)
                if direct_baseline is not None:
                    self.assertEqual(n3.snapshot(), direct_baseline)
                self.finish(manager)
                self.assertTrue(self.command(runtime, "quit", "stopped")["runtime_stopped"])
                self.assertEqual(runtime.wait(timeout=5), 0)
                lan_check = "lan_ping_checks" if DIRECT_IMAGE else "lan_arp_checks"
                result = {"mem_total_kib": sampler.total, "memory": sampler.stats, "ipc": workload,
                          lan_check: 3, "wan_lease_removed_and_reapplied": True}
                if rtu_reads:
                    result["rtu_reads"] = rtu_reads
                if tcp_reads:
                    result["tcp_reads"] = tcp_reads
                if SNAPSHOT_PROBE:
                    self.assertIsNotNone(rtu)
                    self.assertIsNotNone(tcp)
                    profiled_buses = {device["bus"] for device in (meter, inverter, branch) if device}
                    mock_bus_reads = {key: value for key, value in rtu_reads["stopped"].items() if key not in profiled_buses}
                    result["snapshot_probe"] = {"rtu_partial_publishes": mock_bus_reads,
                                                "tcp_good_publishes": tcp_reads["stopped"]["healthy_reads"],
                                                "tcp_unavailable_publishes": tcp_reads["stopped"]["silent_timeouts"],
                                                "epoch_reset_checked_per_device": True}
                if meter:
                    result["meter_profile"] = meter
                if inverter:
                    result["inverter_profile"] = inverter
                if pcs_enabled:
                    self.assertIsNotNone(tcp)
                    result["pcs_profile"] = {"id": "eh12.emu", "reads": pcs_reads, "scenarios": pcs_scenarios, "feedback": pcs_feedback}
                if fleet_result is not None:
                    result["fleet"] = fleet_result
                if site_power_result is not None:
                    result["site_power"] = site_power_result
                if arbitration_result is not None:
                    result["arbitration"] = arbitration_result
                if bess_result is not None:
                    result["bess"] = bess_result
                if control_limits_result is not None:
                    result["control_limits"] = control_limits_result
                    result["branch_profile"] = branch
                if evn_result is not None:
                    result["evn_northbound"] = evn_result
                print("\nWAN_LAN_RESULT " + json.dumps(result), flush=True)

    suite = unittest.TestSuite([WanLanCheckpoint("test_wan_lan")])
    return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1


def main():
    if len(sys.argv) == 4 and sys.argv[1] == "--dut":
        return run_dut(tuple(map(int, sys.argv[2:])))
    before = n3.snapshot()
    check_nics(before[0])
    supervisor = n3.namespace()
    command = [n3.UNSHARE, "--net", "--", sys.executable, "-B", __file__, "--dut", *map(str, supervisor)]
    if DIRECT_IMAGE:
        code = run_direct_guest(command, supervisor)
        if code == 0:
            direct_links()
            if n3.snapshot()[2:] != before[2:]:
                raise RuntimeError("guest initial routes changed during direct lab run")
        return code
    result = subprocess.run(command, timeout=55)
    if n3.snapshot() != before:
        raise RuntimeError("guest initial namespace changed during lab run")
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
