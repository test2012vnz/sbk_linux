import tempfile
import unittest
from pathlib import Path

from build_linux61_compact import CAPACITY, GPT_TRAILER, SECTOR, checked_size, layout


PARAMETER = (Path(__file__).resolve().parents[3]
             / "packaging/buildroot/board/horus-r1-compact/parameter.txt")


class CompactBudgetTest(unittest.TestCase):
    def test_repo_layout_leaves_space_for_backup_gpt(self):
        parts, root_id = layout(PARAMETER)
        end = max(part["start_lba"] + part["sectors"] for part in parts.values())
        self.assertEqual((end + GPT_TRAILER) * SECTOR, 253_772_288)
        self.assertLessEqual((end + GPT_TRAILER) * SECTOR, CAPACITY)
        self.assertEqual(root_id, "614e0000-0000-4b53-8000-1d28000054a9")

    def test_rejects_nonfixed_overlapping_and_out_of_budget_regions(self):
        original = PARAMETER.read_text()
        allocated = "0x00016000@0x00063000(ota_stage)"
        changes = (
            ("-@0x00063000(ota_stage:grow)", "fixed-size partition"),
            ("0x00016000@0x00062800(ota_stage)", "alignment, order"),
            ("0x00018000@0x00063000(ota_stage)", "backup GPT exceed"),
        )
        with tempfile.TemporaryDirectory() as scratch:
            parameter = Path(scratch) / "parameter.txt"
            for replacement, error in changes:
                with self.subTest(replacement=replacement):
                    parameter.write_text(original.replace(allocated, replacement))
                    with self.assertRaisesRegex(ValueError, error):
                        layout(parameter)

    def test_payload_may_exactly_fill_its_partition(self):
        with tempfile.TemporaryDirectory() as scratch:
            payload = Path(scratch) / "payload.img"
            payload.write_bytes(bytes(SECTOR))
            self.assertEqual(checked_size("payload", payload, SECTOR), SECTOR)
            with self.assertRaisesRegex(ValueError, "budget"):
                checked_size("payload", payload, SECTOR - 1)


if __name__ == "__main__":
    unittest.main()
