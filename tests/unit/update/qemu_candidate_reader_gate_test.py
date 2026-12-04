import copy
import hashlib
import json
from pathlib import Path
import sys
import unittest
import importlib.util
import tempfile
from unittest.mock import patch
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/qemu'))
from ota_candidate_reader_gate import INSTALL_NOTES, PINNED_READERS, PINNED_REQUEST, SELECTORS, verify, verify_generation


def fixture():
    sha = lambda value: hashlib.sha256(value.encode()).hexdigest()
    boot, op = '11111111-1111-4111-8111-111111111111', '1' * 32
    normal = {'helper': {'sha256': sha('normal')}, 'note_sha256': sha('note')}
    limited = {'helper': {'sha256': sha('limited')}, 'note_sha256': sha('limited-note')}
    policy = {'version': 3, 'reader_gate': True, 'image_sha256': sha('candidate'),
              'reader_denials': {s: sha('image-' + s) for s in SELECTORS[2:-1]},
              'reader_bundles': {s: sha('bundle-' + s) for s in SELECTORS}}
    prepared = {'candidate_reader_gate': True, 'install_policy_sha256': sha('policy'),
        'candidate_reader_bundles': {s: {'bytes': 8192, 'sha256': policy['reader_bundles'][s]} for s in SELECTORS},
        'disks': [{'name': 'A', 'initial_sha256': sha('active')}, {'name': 'B', 'initial_sha256': sha('old-B')}],
        'root_readers': {'A': normal, 'B': normal}, 'candidate_reader_fixtures': {'unsupported': limited}}
    events = []
    for index, which in enumerate(SELECTORS):
        q = {'format': 'sbk.edge.qemu.candidate-reader-request', 'version': 1, 'operation': op, 'selector': which, 'boot': boot,
             'policy_sha256': sha('policy'), 'active_sha256': sha('active'), 'bundle_sha256': policy['reader_bundles'][which],
             'bundle_bytes': 8192, 'issued_monotonic_ms': 1000 + index * 100, 'issued_boottime_ms': 2000 + index * 100,
             'deadline_ms': 91000 + index * 100}
        stage = 'accepted' if which == 'valid' else 'bundle' if which in ('badca', 'tampered') else 'policy' if which == 'unsupported' else 'reader'
        signature, image, metadata = stage != 'bundle', stage not in ('bundle', 'image'), stage in ('policy', 'accepted')
        expected = policy['reader_denials'].get(which, policy['image_sha256'])
        measured = limited if which == 'unsupported' else normal
        proof = {'format': 'sbk.edge.qemu.candidate-reader-result', 'version': 1, 'operation': op, 'selector': which, 'boot': boot,
            'reader_pid': 100 + index, 'request_sha256': hashlib.sha256(json.dumps(q, sort_keys=True, separators=(',', ':')).encode()).hexdigest(),
            'active_sha256': sha('active'), 'bundle_sha256': q['bundle_sha256'], 'expected_image_sha256': expected,
            'image_sha256': expected if image else None, 'decision': 'compatible' if which == 'valid' else 'denied', 'stage': stage,
            'signature_verified': signature, 'image_verified': image, 'metadata_bound': metadata,
            'inventory_sha256': sha('inventory') if metadata else None,
            'current_helper_sha256': normal['helper']['sha256'] if metadata else None,
            'candidate_helper_sha256': measured['helper']['sha256'] if metadata else None,
            'current_note_sha256': normal['note_sha256'] if metadata else None,
            'candidate_note_sha256': measured['note_sha256'] if metadata else None,
            'namespace_private': True, 'mappings_restored': True, 'candidate_executed': False,
            'sampled_monotonic_ms': q['issued_monotonic_ms'] + 1,
            'assessment': ('compatible' if which == 'valid' else 'incompatible') if metadata else 'not_evaluated',
            'actual_writers_declared': which == 'valid' if metadata else None}
        event = {'event': 'uboot_candidate_reader_gate', 'request': q, 'proof': proof, 'reader_quiesced': True, 'production_admission': False}
        if which != 'valid': event.update(inactive_sha256=sha('old-B'), nor_sha256=sha('nor'), inventory_sha256=sha('inventory'), persistent_unchanged=True)
        events.append(event)
    events.extend([
        {'event': 'uboot_candidate_reader_dispatch', 'operation': op, 'boot': boot, 'bundle_sha256': policy['reader_bundles']['valid'],
         'sampled_monotonic_ms': 1602, 'deadline_ms': 91600, 'reader_quiesced': True, 'production_admission': False},
        {'event': 'uboot_signed_install', 'operation': op, 'boot': boot, 'version': 2, 'active_sha256': sha('active'), 'candidate_sha256': policy['image_sha256']},
        {'event': 'uboot_root_activation_reader_gate', 'version': 1, 'boot': boot, 'slot': 'A', 'install_operation': op,
         'inventory_sha256': sha('after-install'), 'assessment': 'compatible', 'actual_writers_declared': True,
         'rollback_slot': 'A', 'production_admission': False,
         'readers': [{'slot': s, 'image_sha256': sha('active') if s == 'A' else policy['image_sha256'], 'helper_sha256': normal['helper']['sha256'], 'note_sha256': normal['note_sha256']} for s in ('A', 'B')]},
        {'event': 'uboot_installed_trial'}])
    return prepared, policy, events


class CandidateObservations(unittest.TestCase):
    def test_complete_seven_gate_sequence_and_fresh_activation(self):
        result = verify(*fixture())
        self.assertTrue(result['signed_candidate_reader_gate_verified'])
        self.assertTrue(result['activation_root_reader_gate_verified'])
        self.assertFalse(result['candidate_helper_executed'])

    def reject(self, mutate):
        prepared, policy, events = fixture(); mutate(prepared, policy, events)
        with self.assertRaises((ValueError, KeyError)): verify(prepared, policy, events)

    def test_missing_duplicate_reordered_and_late_gates_fail(self):
        for mutation in (lambda p, c, e: e.pop(0), lambda p, c, e: e.insert(0, copy.deepcopy(e[0])),
                         lambda p, c, e: e.reverse(), lambda p, c, e: e.append(e.pop(6))):
            self.reject(mutation)

    def test_scope_digest_pid_and_unverified_bundle_cannot_pass(self):
        for field, value in [('policy_sha256', 'f' * 64), ('bundle_sha256', 'f' * 64), ('bundle_bytes', True), ('operation', '2' * 32)]:
            self.reject(lambda p, c, e, k=field, v=value: e[0]['request'].update({k: v}))
        self.reject(lambda p, c, e: e[0]['proof'].update(reader_pid=True))
        self.reject(lambda p, c, e: e[0]['proof'].update(signature_verified=True))

    def test_cleanup_actual_writers_and_candidate_nonexecution_are_required(self):
        for field, value in [('mappings_restored', False), ('namespace_private', False), ('candidate_executed', True), ('actual_writers_declared', False)]:
            self.reject(lambda p, c, e, k=field, v=value: e[6]['proof'].update({k: v}))
        self.reject(lambda p, c, e: e[4]['proof'].update(assessment='compatible'))
        self.reject(lambda p, c, e: e[4]['proof'].update(candidate_note_sha256='f' * 64))

    def test_negative_state_changes_and_renewed_or_expired_dispatch_fail(self):
        for field in ('inactive_sha256', 'nor_sha256', 'inventory_sha256'):
            self.reject(lambda p, c, e, k=field: e[1].update({k: 'f' * 64}))
        self.reject(lambda p, c, e: e[7].update(deadline_ms=91601))
        self.reject(lambda p, c, e: e[7].update(sampled_monotonic_ms=91600))
        self.reject(lambda p, c, e: e[7].update(reader_quiesced=False))

    def test_activation_requires_actual_images_and_retained_rollback_source(self):
        self.reject(lambda p, c, e: e.pop(9))
        self.reject(lambda p, c, e: e[9].update(rollback_slot='B'))
        self.reject(lambda p, c, e: e[9]['readers'][0].update(image_sha256='f' * 64))
        self.reject(lambda p, c, e: e[9].update(actual_writers_declared=False))
        self.reject(lambda p, c, e: e[9].update(version=True))


class GenerationObservations(unittest.TestCase):
    def generation_fixture(self, source='B'):
        _, _, items = fixture()
        event = copy.deepcopy(items[6])
        event.update(event='uboot_generation_candidate_gate', persistent_unchanged=True, nor_sha256='a' * 64)
        transaction = {'generation': 2, 'job': 'a' * 32, 'release_sha256': 'b' * 64,
                       'source_slot': source, 'target_slot': 'A' if source == 'B' else 'B',
                       'target_before_sha256': 'c' * 64, 'inventory_sha256': event['proof']['inventory_sha256']}
        event['request'].update(version=2, transaction=transaction)
        event['proof'].update(version=2, transaction=copy.deepcopy(transaction),
                              current_install_note_sha256='d' * 64, candidate_install_note_sha256='e' * 64)
        self.bind(event)
        measured = {key: copy.deepcopy(event['request'][key]) for key in PINNED_REQUEST}
        measured.update({key: event['proof'][key] for key in PINNED_READERS | INSTALL_NOTES | {'image_sha256'}})
        measured['nor_sha256'] = event['nor_sha256']
        return event, measured

    def bind(self, event):
        canonical = json.dumps(event['request'], sort_keys=True, separators=(',', ':')).encode()
        event['proof']['request_sha256'] = hashlib.sha256(canonical).hexdigest()

    def test_both_roles_and_independent_expected_values(self):
        for source in ('A', 'B'):
            event, measured = self.generation_fixture(source)
            self.assertEqual(verify_generation(event, measured), event)

    def test_both_install_notes_must_match_independent_pins(self):
        for key in sorted(INSTALL_NOTES):
            with self.subTest(key=key):
                event, measured = self.generation_fixture()
                event['proof'][key] = 'f' * 64
                with self.assertRaises(ValueError):
                    verify_generation(event, measured)
                del event['proof'][key]
                with self.assertRaises(ValueError):
                    verify_generation(event, measured)
                event, measured = self.generation_fixture()
                del measured[key]
                with self.assertRaises(ValueError):
                    verify_generation(event, measured)

    def test_resealed_wrong_generation_manifest_inventory_job_or_slots_fail(self):
        for field, new in (('generation', 3), ('release_sha256', 'f' * 64), ('job', 'f' * 32),
                           ('target_before_sha256', 'f' * 64), ('inventory_sha256', 'f' * 64), ('source_slot', 'A')):
            with self.subTest(field=field):
                event, measured = self.generation_fixture()
                event['request']['transaction'][field] = new
                if field == 'source_slot':
                    event['request']['transaction']['target_slot'] = 'B'
                event['proof']['transaction'] = copy.deepcopy(event['request']['transaction'])
                event['proof']['inventory_sha256'] = event['request']['transaction']['inventory_sha256']
                self.bind(event)
                with self.assertRaises(ValueError):
                    verify_generation(event, measured)

    def test_different_boot_false_unchanged_and_late_or_legacy_reply_fail(self):
        for field, new in (('version', 1), ('sampled_monotonic_ms', 91600), ('actual_writers_declared', False),
                           ('image_verified', False), ('candidate_note_sha256', 'f' * 64)):
            event, measured = self.generation_fixture()
            event['proof'][field] = new
            with self.assertRaises(ValueError):
                verify_generation(event, measured)
        event, measured = self.generation_fixture()
        event['request']['boot'] = event['proof']['boot'] = '11111111-1111-4111-8111-111111111112'
        self.bind(event)
        with self.assertRaises(ValueError):
            verify_generation(event, measured)
        event, measured = self.generation_fixture()
        event['persistent_unchanged'] = False
        with self.assertRaises(ValueError):
            verify_generation(event, measured)


class CandidatePayloadVolume(unittest.TestCase):
    def setUp(self):
        path = Path(__file__).resolve().parents[3] / 'tools/qemu/run-ota-signed-install-lab.py'
        spec = importlib.util.spec_from_file_location('signed_install_fixture', path)
        self.module = importlib.util.module_from_spec(spec); spec.loader.exec_module(self.module)

    def test_only_payload_gets_the_explicit_512mib_limit(self):
        mib = 1024 * 1024
        self.assertEqual(self.module.payload_size(369 * mib, True), 512 * mib)
        with self.assertRaises(ValueError): self.module.payload_size(449 * mib, True)
        with self.assertRaises(ValueError): self.module.payload_size(225 * mib, False)
        with tempfile.TemporaryDirectory() as name, patch.object(self.module, 'run_logged'):
            root = Path(name)
            image = self.module.rebuild(root, 'payload', root, 512 * 1024 * 1024)
            self.assertEqual(image.stat().st_size, 512 * 1024 * 1024)
            for leaf, size in [('slot', 257 * 1024 * 1024), ('payload', 513 * 1024 * 1024)]:
                with self.assertRaises(ValueError): self.module.rebuild(root, leaf, root, size)
            self.assertEqual(image.stat().st_size, 512 * 1024 * 1024)

    def test_replacement_refuses_symlinks_and_aliased_images(self):
        with tempfile.TemporaryDirectory() as name, patch.object(self.module, 'run_logged'):
            root = Path(name); original = root / 'original'; original.write_bytes(b'kept')
            (root / 'payload.ext4').symlink_to(original)
            with self.assertRaises(ValueError): self.module.rebuild(root, 'payload', root, 512 * 1024 * 1024)
            self.assertEqual(original.read_bytes(), b'kept')


if __name__ == '__main__': unittest.main()
