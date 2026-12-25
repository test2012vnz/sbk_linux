import os
from pathlib import Path
import tempfile
import unittest

from footprint_model import MIB, account, budget, inventory, package_claims, pseudo_path, resolve_in_root


class FootprintTests(unittest.TestCase):
    def test_real_ca_unicode_names_are_preserved_but_pseudo_injection_rejected(self):
        name = "usr/share/ca-certificates/NetLock_Főtanúsítvány.crt"
        self.assertEqual(pseudo_path(name), '"' + name + '"')
        for name in ('one\ntwo', 'one" m 777 0 0', '../escape', '/host'):
            with self.assertRaises(ValueError): pseudo_path(name)

    def test_account_final_files_only_and_do_not_double_count_shared_claims(self):
        claims = package_claims("a,./lib/one\nb,./lib/one\na,./deleted\n")
        rows = [{"path": "lib/one", "type": "file", "bytes": 7, "sha256": "a"},
                {"path": "new", "type": "file", "bytes": 3, "sha256": "b"}]
        result = account(rows, claims)
        self.assertEqual(result["regular_payload_bytes"], 10)
        self.assertEqual(sum(x["payload_bytes"] for x in result["packages"]), 10)
        self.assertEqual(result["packages"][0]["package"], "shared:a+b")

    def test_symlinks_are_not_followed_or_charged_as_target_contents(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "one").write_bytes(b"abc")
            (root / "alias").symlink_to("one")
            (root / "outside").symlink_to("/usr")
            result = account(inventory(root), {})
            self.assertEqual(result["regular_payload_bytes"], 3)
            self.assertEqual(result["counts"]["symlink"], 2)

    def test_hardlinked_names_are_payload_not_unique_content_allocation(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "one").write_bytes(b"abc")
            os.link(root / "one", root / "two")
            result = account(inventory(root), {})
            self.assertEqual(result["regular_payload_bytes"], 6)
            self.assertEqual(result["unique_content_bytes"], 3)

    def test_target_absolute_symlink_cannot_resolve_into_host(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "usr/lib").mkdir(parents=True)
            (root / "usr/lib/lib.so.1").write_bytes(b"target")
            (root / "lib").symlink_to("usr/lib")
            (root / "usr/lib/lib.so").symlink_to("/usr/lib/lib.so.1")
            self.assertEqual(resolve_in_root(root, "/lib/lib.so"), root / "usr/lib/lib.so.1")
            self.assertIsNone(resolve_in_root(root, "/lib/libhost.so"))

    def test_symlink_loop_and_claim_traversal_are_rejected(self):
        with tempfile.TemporaryDirectory() as temp:
            (Path(temp) / "loop").symlink_to("loop")
            with self.assertRaises(ValueError): resolve_in_root(Path(temp), "/loop")
        for text in ("pkg,../../secret", "pkg,/etc/passwd", "not-a-claim"):
            with self.assertRaises(ValueError): package_claims(text)

    def test_budget_includes_two_slots_full_staging_and_reserves(self):
        value = budget(8*MIB, 24*MIB)
        self.assertEqual(value["slot_bytes"], 48*MIB)
        self.assertEqual(value["staging_bytes"], 52*MIB)
        self.assertEqual(value["total_bytes"], 228*MIB)
        self.assertFalse(value["production_fit_proven"])

    def test_decimal_flash_and_usable_overhead_cannot_silently_become_mib(self):
        decimal = budget(8*MIB, 45*MIB)
        binary = budget(8*MIB, 45*MIB, capacity_bytes=256*MIB)
        self.assertLess(decimal["headroom_bytes"], binary["headroom_bytes"])
        reserve = budget(8*MIB, 45*MIB, usable_fraction_percent=90)
        self.assertLess(reserve["headroom_bytes"], decimal["headroom_bytes"])
        self.assertFalse(reserve["arithmetic_fits"])
        with self.assertRaises(ValueError): budget(True, 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
