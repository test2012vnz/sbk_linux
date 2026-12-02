import copy
from pathlib import Path
import sys
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/qemu'))
from ota_root_reader_gate import verify


def fixture():
    measured = {'helper': {'sha256': 'a' * 64}, 'note_sha256': 'b' * 64}
    prepared = {'health_owner': True, 'root_readers': {'A': measured, 'B': measured}}
    install = {'event': 'uboot_signed_install', 'active_sha256': 'c' * 64, 'candidate_sha256': 'd' * 64}
    boot = '11111111-1111-4111-8111-111111111111'
    pair = {'event': 'uboot_paired_image', 'boot': boot, 'slot': 'A'}
    gate = {'event': 'uboot_root_reader_gate', 'version': 1, 'boot': boot.replace('-', ''), 'slot': 'A', 'decision': 'compatible',
            'readers': [{'slot': slot, 'image_sha256': digest * 64, 'helper_sha256': 'a' * 64, 'note_sha256': 'b' * 64}
                        for slot, digest in (('A', 'c'), ('B', 'd'))], 'inventory_sha256': 'e' * 64,
            'entries': 3, 'before_journal_mutation': True, 'production_admission': False}
    return prepared, [install, pair, gate, {'event': 'uboot_health_retention', 'boot': boot.replace('-', '')}]


class GateObservations(unittest.TestCase):
    def test_actual_pair_binding_and_no_install_admission_claim(self):
        prepared, events = fixture(); result = verify(prepared, events)
        self.assertTrue(result['native_root_reader_gate_verified'])
        self.assertIn('install gate still open', result['scope'])

    def test_missing_duplicate_early_and_unbound_gate_are_rejected(self):
        for mutation in (lambda e: e.pop(2), lambda e: e.insert(2, copy.deepcopy(e[2])),
                         lambda e: e.reverse(), lambda e: e[2].update(boot='other'),
                         lambda e: e[2].update(before_journal_mutation=False), lambda e: e[2].update(version=True),
                         lambda e: e[2]['readers'][0].update(image_sha256='f' * 64),
                         lambda e: e[2]['readers'][1].update(helper_sha256='f' * 64),
                         lambda e: e[2]['readers'][1].update(note_sha256='f' * 64),
                         lambda e: e[2].update(readers=[e[2]['readers'][0]]),
                         lambda e: e[2].update(entries=True), lambda e: e[2].update(extra=True)):
            prepared, events = fixture(); mutation(events)
            with self.subTest(events=events), self.assertRaises(ValueError): verify(prepared, events)

    def test_no_required_reader_can_be_omitted(self):
        prepared, events = fixture(); prepared['root_readers'].pop('B')
        with self.assertRaises(ValueError): verify(prepared, events)

    def test_retention_cannot_happen_before_first_gate(self):
        prepared, events = fixture(); events.insert(0, events.pop())
        with self.assertRaises(ValueError): verify(prepared, events)


if __name__ == '__main__': unittest.main()
