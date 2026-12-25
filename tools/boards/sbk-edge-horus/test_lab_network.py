"""Contracts for lab input validation and generated security/network policy."""
import base64
import copy
import json
from pathlib import Path
import shutil
import struct
import tempfile
import unittest

import lab_network


class LabNetworkTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        board = Path(__file__).resolve().parents[3] / "packaging/buildroot/board/sbk-edge-horus"
        self.config = json.loads((board / "lab-network/example.json").read_text())
        self.external = self.root / "external"
        shutil.copytree(board / "overlay", self.external / "board/sbk-edge-horus/overlay")
        self.config_path = self.root / "config.json"
        self.key_path = self.root / "key.pub"
        wire = struct.pack(">I", 11) + b"ssh-ed25519" + struct.pack(">I", 32) + bytes(range(32))
        self.key_path.write_text("ssh-ed25519 " + base64.b64encode(wire).decode())

    def render(self):
        self.config_path.write_text(json.dumps(self.config))
        return lab_network.render(self.external, self.config_path, self.key_path)

    def test_render_shares_allowlist_and_restricts_access(self):
        result = self.render()
        overlay = self.external / "board/sbk-edge-horus/overlay"
        firewall = (overlay / "etc/nftables.conf").read_text()
        self.assertIn('iifname { "eth0", "eth1" } udp sport 67 udp dport 68 accept', firewall)
        self.assertIn("ip saddr 192.168.3.0/24 tcp dport 22 accept", firewall)
        self.assertIn("policy drop", firewall)
        policy = (overlay / "etc/sbk-edge/lab-network.policy").read_text()
        self.assertIn(result["policy_sha256"], policy)
        directory = overlay / "usr/share/sbk-edge/lab-network"
        self.assertIn('from="192.168.3.0/24",restrict,pty ssh-ed25519', (directory / "authorized_key").read_text())
        for port in self.config["ports"]:
            content = (directory / (port["id"] + ".nmconnection")).read_text()
            self.assertIn("interface-name=" + port["interface"], content)
            self.assertIn("route-metric=" + str(port["route_metric"]), content)
            self.assertIn("method=auto", content)

    def test_invalid_and_duplicate_selectors_are_rejected(self):
        for field, value in (("id", "../escape"), ("interface", "lo"),
                             ("interface", 'eth0"; accept'), ("route_metric", True),
                             ("route_metric", -1)):
            config = copy.deepcopy(self.config)
            config["ports"][0][field] = value
            with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                lab_network.validate(config)
        for field in ("id", "interface", "route_metric"):
            config = copy.deepcopy(self.config)
            config["ports"][1][field] = config["ports"][0][field]
            with self.subTest(duplicate=field), self.assertRaises(ValueError):
                lab_network.validate(config)

    def test_public_or_overbroad_management_network_rejected(self):
        for cidr in ("0.0.0.0/0", "8.8.8.0/24", "127.0.0.0/24", "192.168.3.2/24", "::/0"):
            config = copy.deepcopy(self.config)
            config["management_cidr"] = cidr
            with self.subTest(cidr=cidr), self.assertRaises(ValueError):
                lab_network.validate(config)

    def test_schema_type_and_unknown_fields_are_rejected(self):
        for value in (None, [], dict(self.config, schema_version=True), dict(self.config, extra="ignored")):
            with self.subTest(value=value), self.assertRaises(ValueError):
                lab_network.validate(value)

    def test_duplicate_json_fields_and_oversized_input_rejected(self):
        self.config_path.write_text('{"schema_version":1,"schema_version":1}')
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            lab_network.render(self.external, self.config_path, self.key_path)
        self.config_path.write_text(" " * 16385)
        with self.assertRaisesRegex(ValueError, "size bound"):
            lab_network.render(self.external, self.config_path, self.key_path)

    def test_private_key_and_authorized_key_options_are_not_inputs(self):
        for value in ("-----BEGIN OPENSSH PRIVATE KEY-----", 'command="sh" ssh-ed25519 AAAA', "ssh-rsa AAAA"):
            with self.subTest(value=value), self.assertRaises(ValueError):
                lab_network.public_key(value)

    def test_key_rotation_does_not_change_network_identity(self):
        first = self.render()
        first_policy = (self.external / "board/sbk-edge-horus/overlay/usr/share/sbk-edge/lab-network/ethernet-gbit.nmconnection").read_text()
        shutil.rmtree(self.external)
        board = Path(__file__).resolve().parents[3] / "packaging/buildroot/board/sbk-edge-horus"
        shutil.copytree(board / "overlay", self.external / "board/sbk-edge-horus/overlay")
        wire = struct.pack(">I", 11) + b"ssh-ed25519" + struct.pack(">I", 32) + bytes(reversed(range(32)))
        self.key_path.write_text("ssh-ed25519 " + base64.b64encode(wire).decode())
        second = self.render()
        self.assertEqual(first["policy_sha256"], second["policy_sha256"])
        self.assertNotEqual(first["client_key_sha256"], second["client_key_sha256"])
        self.assertEqual(first_policy, (self.external / "board/sbk-edge-horus/overlay/usr/share/sbk-edge/lab-network/ethernet-gbit.nmconnection").read_text())


if __name__ == "__main__":
    unittest.main(verbosity=2)
