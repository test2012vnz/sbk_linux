"""Observer and raw-audit contracts; no simulated native recovery claim."""
import copy
import hashlib
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import patch
import uuid

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT/'tools/qemu'), str(ROOT/'tests/integration')]
import gateway_preconfirm_recovery as guest
import ota_preconfirm_recovery as host
from ota_generation_fallback import audit_install

BOOT = '11111111-1111-4111-8111-111111111111'


class PreconfirmPolicy(unittest.TestCase):
    def test_five_steps_keep_original_source_for_both_signed_installs(self):
        values = [guest.selected(index) for index in range(5)]
        self.assertEqual([value['slot'] for value in values], ['A', 'B', 'A', 'A', 'B'])
        self.assertEqual([value['generation'] for value in values], [0, 1, 1, 1, 2])
        self.assertEqual([value['install_generation'] for value in values], [1, None, None, 2, None])
        self.assertEqual(guest.COUNTERS, tuple((a, b) for _, a, b in host.ROWS))
        for step in (True, -1, 5, '1'):
            with self.subTest(step=step), self.assertRaises(ValueError): guest.selected(step)

    def test_readonly_scope_has_no_production_or_version_type_escape(self):
        value = {'format': guest.FORMAT, 'version': 1, 'owner_sha256': 'a'*64, 'production_admission': False}
        self.assertEqual(guest.validate_scope(value), value)
        for key, item in [('version', True), ('owner_sha256', []), ('owner_sha256', 'z'*64),
                          ('production_admission', 0), ('unknown', 'ignored')]:
            with self.subTest(key=key), self.assertRaises(ValueError): guest.validate_scope({**value, key: item})

    def test_progress_rejects_repeated_boot_or_inconsistent_startup_position(self):
        self.assertEqual(guest.validate_state({'step': 0, 'boots': [], 'pair': None})['step'], 0)
        for value in ({'step': True, 'boots': [], 'pair': None}, {'step': 2, 'boots': [BOOT, BOOT], 'pair': {}},
                      {'step': 3, 'boots': [], 'pair': {}}, {'step': 0, 'boots': ['0'*32], 'pair': None},
                      {'step': 0, 'boots': [], 'pair': None, 'ignored': True}):
            with self.subTest(value=value), self.assertRaises(ValueError): guest.validate_state(value)

    def test_job_is_selected_by_phase_not_running_slot(self):
        with patch.object(guest, 'native_scope'):
            for step, expected in enumerate((1, 1, 1, 2, 2)):
                with patch.object(guest, 'state', return_value={'step': step}): self.assertEqual(guest.job(), expected)

    def test_fault_cannot_start_gateway_and_reversed_generation_two_roles_fail(self):
        with patch.object(guest, 'selection', return_value=({}, guest.selected(1))):
            with self.assertRaises(ValueError): guest.scenario()
        progress = {'step': 4, 'boots': [str(uuid.UUID(int=n)) for n in range(1, 5)]+[BOOT], 'pair': {}}
        with patch.object(guest, 'selection', return_value=(progress, guest.selected(4))), \
             patch.object(Path, 'read_text', return_value=BOOT):
            with patch.object(guest, 'read', return_value=json.dumps({'generation': 2, 'source_slot': 'A', 'target_slot': 'B'}).encode()):
                self.assertEqual(guest.scenario()['actions'], [])
            with patch.object(guest, 'read', return_value=json.dumps({'generation': 2, 'source_slot': 'B', 'target_slot': 'A'}).encode()):
                with self.assertRaises(ValueError): guest.scenario()

    def test_generic_native_request_failure_is_never_reported_as_recovery_success(self):
        def failing(*args, observer=None): observer({'event': 'owner_request_error', 'reason': 'other'})
        with patch('gateway_rauc_health.confirm_gateway', side_effect=failing):
            with self.assertRaisesRegex(RuntimeError, 'native request failed'): guest.confirm_native(*([None]*6))

    def test_completion_requires_same_persistent_pair_and_current_native_good(self):
        pair = {'owners': {'primary': {'revision': 1}}}
        current = {'step': 2, 'boots': [str(uuid.UUID(int=1)), str(uuid.UUID(int=2)), BOOT], 'pair': pair}
        chosen = guest.selected(2)
        result = {'slot': 'A', 'telemetry_kw': 2.5, 'catalog_ready': True, 'lan_gate_closed': True,
                  'production_admission': False, 'persistent_pair': pair, 'native_updater_confirmed': True, 'file_backend_only': False}
        good = {'format': 'sbk.edge.qemu.last-good', 'version': 1, 'generation': 1, 'revision': 1,
                'boot': BOOT, 'running_slot': 'A'}
        for mode in ('valid', 'pair', 'boot', 'revision', 'file-backend'):
            value, proof = copy.deepcopy(result), dict(good)
            if mode == 'pair': value['persistent_pair'] = {}
            if mode == 'boot': proof['boot'] = str(uuid.UUID(int=3))
            if mode == 'revision': proof['revision'] = 2
            if mode == 'file-backend': value['file_backend_only'] = True
            with self.subTest(mode=mode), patch.object(guest, 'selection', return_value=(copy.deepcopy(current), chosen)), \
                 patch.object(guest, 'scenario', return_value=chosen), patch.object(guest, 'store') as save, \
                 patch.object(guest, 'read', return_value=json.dumps(proof).encode()):
                if mode == 'valid':
                    row = guest.complete(value); self.assertEqual(row['last_good']['record'], good)
                    self.assertEqual(save.call_args.args[0]['step'], 3)
                else:
                    with self.assertRaises(ValueError): guest.complete(value)
                    save.assert_not_called()


class PreconfirmAudit(unittest.TestCase):
    def observed(self, index):
        slot, a, b = host.ROWS[index]
        startup = {'event': 'uboot_preconfirm_startup', **guest.selected(index), 'boot': BOOT,
                   'a_left': a, 'b_left': b, 'memtotal_kib': 209340, 'macs': list(guest.MACS), 'production_admission': False}
        native = {'event': 'uboot_native_source', 'boot': BOOT.replace('-', ''), 'slot': slot,
                  'root_serial': 'SBKLAB-'+slot, 'install_authority': False}
        return {'selections': [f'SBK_BOOT_SELECTION slot={slot} A={a} B={b}'],
                'kernels': [f"SBK_BOOT_KERNEL slot={slot} device={'1:0' if slot == 'A' else '2:0'}"], 'events': [startup, native]}

    def test_actual_boot_gate_covers_every_step_and_refuses_replay_or_a_third_nic(self):
        for index in range(5):
            observed = self.observed(index)
            self.assertEqual(host.verify_startup(observed, index, set()), (BOOT, host.ROWS[index][0]))
            with self.assertRaises(ValueError): host.verify_startup(observed, index, {BOOT})
        for mode in ('nic', 'counter', 'kernel', 'boot', 'bool-step'):
            observed = self.observed(1)
            if mode == 'nic': observed['events'][0]['macs'].append('52:54:00:ab:00:03')
            if mode == 'counter': observed['events'][0]['b_left'] = 1
            if mode == 'kernel': observed['kernels'] = ['wrong kernel']
            if mode == 'boot': observed['events'][1]['boot'] = '0'*32
            if mode == 'bool-step': observed['events'][0]['step'] = True
            with self.subTest(mode=mode), self.assertRaises(ValueError): host.verify_startup(observed, 1, set())

    def test_next_install_must_bind_recovered_source_and_raw_revision_two(self):
        records = {}
        def put(name, value):
            raw = json.dumps(value, sort_keys=True).encode(); records[name] = (raw, value)
            return hashlib.sha256(raw).hexdigest()
        previous = put('last-good-1-2.json', {'boot': BOOT, 'revision': 2})
        policy = {'image_sha256': 'b'*64, 'job': 'c'*32, 'release_sha256': 'd'*64, 'bundle_sha256': 'e'*64}
        prepared = {'generation_images': {'A0': {'sha256': 'a'*64}}, 'generation_policies': [{}, policy],
                    'generation_policy_sha256': ['', 'f'*64]}
        installed = {'format': 'sbk.edge.qemu.install-intent', 'version': 1, 'generation': 2, 'source_slot': 'A', 'target_slot': 'B',
                     'source_sha256': 'a'*64, 'candidate_sha256': policy['image_sha256'], 'policy_sha256': 'f'*64,
                     **{key: policy[key] for key in ('job', 'release_sha256', 'bundle_sha256')}}
        intent_sha = put('install-2-intent.json', installed)
        receipt_sha = put('install-2-receipt.json', {'format': 'sbk.edge.qemu.install-receipt', 'version': 1,
                     'intent_sha256': intent_sha, 'outcome': 'installed', 'recovered': False})
        activation_sha = put('activation-2-intent.json', {'format': 'sbk.edge.qemu.activation-intent', 'version': 1,
                     'install_intent_sha256': intent_sha, 'install_receipt_sha256': receipt_sha})
        put('activation-2-receipt.json', {'format': 'sbk.edge.qemu.activation-receipt', 'version': 1,
                     'intent_sha256': activation_sha, 'outcome': 'activated', 'recovered': False})
        put('disarm-2-intent.json', {'source_confirmation_sha256': previous, 'install_intent_sha256': intent_sha})
        class Audit:
            def record(self, name): return records[name]
        self.assertEqual(audit_install(Audit(), prepared, 2, source='A', source_release='A0')[0], installed)
        for scope in ({'source': 'A'}, {'source': 'B', 'source_release': 'A0'}):
            with self.subTest(scope=scope), self.assertRaises(ValueError): audit_install(Audit(), prepared, 2, **scope)
        records['last-good-1-2.json'] = (b'changed', {})
        with self.assertRaises(ValueError): audit_install(Audit(), prepared, 2, source='A', source_release='A0')


if __name__ == '__main__': unittest.main()
