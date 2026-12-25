"""Observer/step regression only; fixtures are not physical OTA evidence."""
import copy
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import struct
import uuid
import zlib
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / 'tools/qemu'), str(ROOT / 'tests/integration')]
import ota_generation_lab as lab
import gateway_generation as guest
import gateway_generation_fallback as fixture
import ota_generation_fallback as fallback
import gateway_health_capacity as capacity
from gateway_action_health import InstalledHealth, MAX_INCIDENTS


def confirmed_boot():
    boot = '11111111-1111-4111-8111-111111111111'
    prepared = {'generation_images': {name: {'sha256': digit * 64} for name, digit in (('A0', 'a'), ('B1', 'b'), ('A2', 'c'))}}
    good = {'format': 'sbk.edge.qemu.last-good', 'version': 1, 'generation': 1, 'revision': 1,
        'boot': boot, 'running_slot': 'B', 'source_sha256': 'b' * 64, 'other_sha256': 'a' * 64,
        'operation': 'd' * 32, 'nor': {'sector_sha256': 'e' * 64}}
    events = [
        {'event': 'uboot_generation_boot_complete', 'slot': 'B', 'boot': boot, 'memtotal_kib': 240000,
         'macs': list(lab.MACS), 'production_admission': False},
        {'event': 'uboot_generation_step', 'step': 1, 'slot': 'B', 'boot': boot,
         'last_good': {'record': good}, 'production_admission': False},
        {'event': 'uboot_gateway_health', 'slot': 'B', 'boot': boot, 'catalog_ready': True,
         'lan_gate_closed': True, 'telemetry_kw': 2.5, 'native_updater_confirmed': True,
         'file_backend_only': False, 'rauc_health_grant_verified': True, 'production_admission': False},
        {'event': 'uboot_scoped_confirmation', 'boot': boot.replace('-', ''), 'operation': 'd' * 32,
         'readback_sha256': 'e' * 64, 'journal_version': 5, 'effect_dispatches': 1, 'production_admission': False},
        {'event': 'uboot_generation_health_source', 'binding': {'generation': 1}}]
    return prepared, {'events': events, 'selections': [lab.SELECTIONS[1]], 'kernels': ['SBK_BOOT_KERNEL slot=B device=2:0']}


class GenerationObserver(unittest.TestCase):
    def test_next_boot_consumes_target_and_preserves_confirmed_source(self):
        for source in ('A', 'B'):
            target = 'B' if source == 'A' else 'A'
            for remaining in (1, 2, 3):
                previous = {'events': [{'event': 'uboot_generation_activated', 'receipt': {
                    'running_slot': source, 'outcome': 'activated',
                    'observed': {'source_attempts': remaining, 'target_attempts': 1}}}]}
                counters = {source: remaining, target: 0}
                self.assertEqual(lab.next_selection(previous),
                    f"SBK_BOOT_SELECTION slot={target} A={counters['A']} B={counters['B']}")
        previous = {'events': [{'event': 'uboot_generation_step', 'last_good': {'record': {
            'running_slot': 'A', 'nor': {'source_attempts': 3, 'target_attempts': 3}}}}]}
        self.assertEqual(lab.next_selection(previous), 'SBK_BOOT_SELECTION slot=A A=2 B=3')

    def test_boot_scratch_is_local_while_counters_remain_durable(self):
        from ota_uboot_lab import boot_script
        legacy = boot_script(paired_kernel=True)
        current = boot_script(paired_kernel=True, transient_scratch=True)
        self.assertIn('setenv sbk_root /dev/vdc', legacy)
        for key in ('sbk_selected', 'sbk_root', 'sbk_kernel_device'):
            self.assertNotIn('setenv ' + key, current)
        for text in ('sbk_local_root=/dev/vdb', 'sbk_local_root=/dev/vdc',
                     'sbk_local_kernel_device=1:0', 'sbk_local_kernel_device=2:0',
                     'setexpr BOOT_A_LEFT', 'setexpr BOOT_B_LEFT', 'if saveenv;', 'root=${sbk_local_root}'):
            self.assertIn(text, current)

    def test_paired_bootargs_cannot_leak_into_the_next_slot_save(self):
        from ota_uboot_lab import boot_script
        current = boot_script(paired_kernel=True, transient_scratch=True)
        load = 'if load virtio ${sbk_local_kernel_device} ${kernel_addr_r} /boot/Image; then'
        start, failure = current.split(load)[1].split('    else\n      echo SBK_BOOT_FAILED')
        self.assertEqual(failure.splitlines()[0], '')
        steps = [line.strip() for line in start.splitlines() if line.strip()]
        self.assertEqual(steps, [
            'sbk_local_saved_bootargs="${bootargs}"',
            'sbk_local_had_bootargs=',
            'if env exists bootargs; then sbk_local_had_bootargs=1; fi',
            'setenv bootargs console=ttyAMA0 root=${sbk_local_root} rootfstype=ext4 ro '
            'rootwait init=/init panic=1 quiet rauc.slot=${sbk_local_selected}',
            'booti ${kernel_addr_r} - ${fdtcontroladdr}',
            'if test "${sbk_local_had_bootargs}" = "1"; then',
            'setenv bootargs "${sbk_local_saved_bootargs}"',
            'else', 'setenv bootargs', 'fi', 'fi',
        ])
        self.assertNotIn('setenv bootargs', current.split(load)[0])
        for options in ({}, {'paired_kernel': True}, {'transient_scratch': True}):
            self.assertNotIn('sbk_local_saved_bootargs', boot_script(**options))

    def test_accepts_exact_physical_observations_once(self):
        prepared, observed = confirmed_boot(); previous = set()
        self.assertTrue(lab.verify_boot(prepared, observed, 1, previous)['native_updater_confirmed'])
        with self.assertRaises(ValueError): lab.verify_boot(prepared, observed, 1, previous)

    def test_rejects_incomplete_or_misbound_evidence(self):
        changes = [
            lambda item: item['events'].pop(3),
            lambda item: item['events'].append(copy.deepcopy(item['events'][0])),
            lambda item: item['selections'].__setitem__(0, lab.SELECTIONS[0]),
            lambda item: item['kernels'].__setitem__(0, 'SBK_BOOT_KERNEL slot=B device=1:0'),
            lambda item: item['events'][0].__setitem__('memtotal_kib', 524288),
            lambda item: item['events'][0]['macs'].append('52:54:00:ab:00:03'),
            lambda item: item['events'][2].__setitem__('file_backend_only', True),
            lambda item: item['events'][2].__setitem__('lan_gate_closed', False),
            lambda item: item['events'][3].__setitem__('journal_version', 4),
            lambda item: item['events'][1]['last_good']['record'].__setitem__('source_sha256', 'c' * 64),
            lambda item: item['events'][1]['last_good']['record'].__setitem__('boot', '22222222-2222-4222-8222-222222222222'),
            lambda item: item['events'][1]['last_good']['record'].__setitem__('revision', 2),
            lambda item: item['events'][4]['binding'].__setitem__('generation', 2)]
        for change in changes:
            with self.subTest(change=changes.index(change)):
                prepared, observed = confirmed_boot(); change(observed)
                with self.assertRaises(ValueError): lab.verify_boot(prepared, observed, 1, set())

    def test_step_bound_is_not_boolean_or_out_of_range(self):
        for step in (True, -1, 5, '1'):
            prepared, observed = confirmed_boot()
            with self.subTest(step=step), self.assertRaises(ValueError): lab.verify_boot(prepared, observed, step, set())


class GenerationGuestStep(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='sbk-generation-fixture-')
        self.root = Path(self.temp.name)
        self.paths = patch.object(guest, 'Path', side_effect=lambda path: self.root / str(path).lstrip('/'))
        self.paths.start(); self.addCleanup(self.paths.stop); self.addCleanup(self.temp.cleanup)
        self.progress = self.root / 'state/generation-progress.json'
        self.marker = self.root / 'etc/sbk-generation-lab.json'
        self.mark = patch.object(guest, 'MARKER', self.marker); self.mark.start(); self.addCleanup(self.mark.stop)
        self.prog = patch.object(guest, 'PROGRESS', self.progress); self.prog.start(); self.addCleanup(self.prog.stop)
        self.put('etc/sbk-generation-lab.json', lab.MARKER)
        self.put('etc/sbk-slot', 'A\n')
        self.put('proc/sys/kernel/random/boot_id', '11111111-1111-4111-8111-111111111111\n')

    def put(self, name, value):
        target = self.root / name; target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(value if isinstance(value, str) else json.dumps(value))

    def test_progress_never_substitutes_for_native_receipts(self):
        result = {'slot': 'A', 'telemetry_kw': 2.5, 'catalog_ready': True, 'lan_gate_closed': True, 'production_admission': False}
        with self.assertRaises(AssertionError): guest.complete(result)
        self.assertFalse(self.progress.exists())
        self.put('state/nor-guard/install-1-receipt.json', {})
        self.put('state/nor-guard/activation-1-receipt.json', {})
        self.assertEqual(guest.complete(result)['step'], 0)
        self.assertEqual(json.loads(self.progress.read_text()), {'step': 1})
        with self.assertRaises(AssertionError): guest.complete(result)

    def test_rejects_ambiguous_or_foreign_scenario(self):
        for value in ({'step': True}, {'step': 5}, {'step': 0, 'confirmed': True}):
            self.put('state/generation-progress.json', value)
            with self.subTest(value=value), self.assertRaises(AssertionError): guest.scenario()
        self.progress.unlink()
        self.put('etc/sbk-generation-lab.json', {**lab.MARKER, 'production_admission': True})
        with self.assertRaises(AssertionError): guest.scenario()


class GenerationCommittedResume(unittest.TestCase):
    def fixture(self):
        self.boot = '11111111-1111-4111-8111-111111111111'
        context = {'requester': {'pid': 123}, 'native_admission_sha256': 'c' * 64}
        intent = {'format': 'sbk.edge.nor-guard-lab-intent', 'version': 5, 'boot': self.boot,
            'action': 'rauc-healthy-B', 'operation': 'd' * 32, 'context': context, 'after': 'e' * 64}
        receipt = {**intent, 'format': 'sbk.edge.nor-guard-lab-receipt', 'resolved_by_readback': True,
            'child_quiesced': True, 'completion_ack_used': False, 'effect_dispatches': 1, 'install_authority': False}
        encode = lambda value: (json.dumps(value, sort_keys=True) + '\n').encode()
        good = {'format': 'sbk.edge.qemu.last-good', 'version': 1, 'boot': self.boot,
            'operation': intent['operation'], 'running_slot': 'B', 'nor': {'sector_sha256': 'e' * 64},
            'health_intent_sha256': hashlib.sha256(encode(intent)).hexdigest(),
            'health_receipt_sha256': hashlib.sha256(encode(receipt)).hexdigest()}
        values = {'intent': intent, 'receipt': receipt, 'good': good,
            'plan': {'format': 'sbk.edge.qemu.health-plan', 'version': 1, 'expected_last_good': good},
            'main': {'payload': {'trial': {'operation': intent['operation'], 'phase': 2}}}}
        return values, {name: encode(value) for name, value in values.items()}

    def test_committed_scope_is_only_observed_without_regrant(self):
        _, raw = self.fixture()
        result = guest.validate_resume(raw, self.boot, 'B', 'e' * 64)
        self.assertEqual(result['origin_updater_pid'], 123)
        self.assertEqual(result['operation'], 'd' * 32)

    def test_foreign_boot_or_actual_nor_cannot_resume(self):
        _, raw = self.fixture()
        for boot, slot, nor in ((self.boot, 'A', 'e' * 64), ('22222222-2222-4222-8222-222222222222', 'B', 'e' * 64),
                                (self.boot, 'B', 'f' * 64)):
            with self.subTest(boot=boot, slot=slot, nor=nor), self.assertRaises(AssertionError): guest.validate_resume(raw, boot, slot, nor)

    def test_partial_or_mismatched_commits_are_rejected(self):
        for field, key, value in (('receipt', 'child_quiesced', False), ('receipt', 'effect_dispatches', 2),
                                  ('receipt', 'operation', 'a' * 32), ('intent', 'version', 4),
                                  ('good', 'health_receipt_sha256', 'f' * 64), ('plan', 'version', 2)):
            _, raw = self.fixture(); changed = json.loads(raw[field]); changed[key] = value
            raw[field] = json.dumps(changed).encode()
            with self.subTest(field=field, key=key), self.assertRaises(AssertionError): guest.validate_resume(raw, self.boot, 'B', 'e' * 64)
        _, raw = self.fixture(); raw.pop('receipt')
        with self.assertRaises(KeyError): guest.validate_resume(raw, self.boot, 'B', 'e' * 64)


def sector(values, *, tail_byte=255):
    payload = b''.join((key+'='+value).encode()+b'\0' for key, value in sorted(values.items()))+b'\0'
    payload = payload.ljust(lab.ENV_BYTES-4, b'\0')
    tail = bytes([tail_byte])*(fallback.SECTOR_BYTES-lab.ENV_BYTES)
    return struct.pack('<I', zlib.crc32(payload))+payload+tail


def physical_boot(index):
    boot = str(uuid.UUID(int=index+1)); slot = fallback.SLOTS[index]; a, b = fallback.COUNTERS[index]
    step = index if index < 5 else 5 if index <= 7 else index-3
    common = {'boot': boot, 'slot': slot, 'memtotal_kib': 240000, 'macs': list(lab.MACS), 'production_admission': False}
    native = {'event': 'uboot_native_source', 'version': 2, 'boot': boot.replace('-', ''), 'slot': slot,
              'root_serial': 'SBKLAB-'+slot, 'install_authority': False, 'mapping_reordered': True,
              'attempts': [{'bootname': 'A', 'remaining': a}, {'bootname': 'B', 'remaining': b}]}
    startup = {'event': 'uboot_generation_startup_nor', 'boot': boot, 'slot': slot, 'step': step}
    if 5 <= index <= 7:
        complete = {**common, 'event': 'uboot_generation_fault_boot', 'attempt': index-4,
                    'a_left': a, 'b_left': b, 'native_health_started': False,
                    'effect_dispatches': 0, 'cutpoint': 'before_gateway_startup'}
    else: complete = {**common, 'event': 'uboot_generation_boot_complete'}
    device = '1:0' if slot == 'A' else '2:0'
    return {'events': [native, startup, complete], 'selections': [f'SBK_BOOT_SELECTION slot={slot} A={a} B={b}'],
            'kernels': [f'SBK_BOOT_KERNEL slot={slot} device={device}']}


class FallbackFixtureContract(unittest.TestCase):
    def archive_settings(self):
        # Read the real shared polling fixture so a cadence/page change cannot
        # leave the quantitative scenario budget passing against a copied value.
        import ast
        tree = ast.parse((ROOT / 'tests/integration/manager_polling_test.py').read_text())
        candidates = [node for node in ast.walk(tree) if isinstance(node, ast.Dict)
                      and any(isinstance(key, ast.Constant) and key.value == 'fixture_capture_ms' for key in node.keys)]
        self.assertEqual(len(candidates), 1)
        names = {'fixture_capture_ms', 'fixture_flush_ms', 'max_db_pages', 'retention_ms'}
        return {key.value: ast.literal_eval(value) for key, value in zip(candidates[0].keys, candidates[0].values)
                if isinstance(key, ast.Constant) and key.value in names}

    def test_long_archive_budget_matches_real_capture_rate_and_native_scope(self):
        settings = self.archive_settings()
        active_ms = len(fixture.STEPS)*45_000 + sum(row[2] is not None for row in fixture.STEPS)*60_000 + 60_000
        self.assertEqual(active_ms, fixture.ARCHIVE_ACTIVE_BUDGET_MS)
        required = (active_ms + settings['fixture_capture_ms'] - 1)//settings['fixture_capture_ms'] + fixture.ARCHIVE_SEED_RESERVE
        with patch.object(fixture, 'native_fixture_scope') as scope:
            capacity = fixture.archive_record_limit(copy.deepcopy(fixture.MARKER), settings)
            scope.assert_called_once_with()
        self.assertGreaterEqual(capacity, required)
        self.assertEqual(settings['max_db_pages'], 128)

    def test_archive_budget_rejects_foreign_marker_and_changed_storage_policy(self):
        settings = self.archive_settings()
        markers = [{**fixture.MARKER, 'version': True}, {**fixture.MARKER, 'version': 1},
                   {**fixture.MARKER, 'production_admission': 0}, {**fixture.MARKER, 'scenario': 'other'},
                   {**fixture.MARKER, 'extra': True}, None]
        with patch.object(fixture, 'native_fixture_scope') as scope:
            for marker in markers:
                with self.subTest(marker=marker), self.assertRaises(ValueError):
                    fixture.archive_record_limit(marker, settings)
            for key in ('fixture_capture_ms', 'fixture_flush_ms', 'max_db_pages', 'retention_ms'):
                with self.subTest(key=key), self.assertRaises(ValueError):
                    fixture.archive_record_limit(fixture.MARKER, {**settings, key: settings[key]+1})
            scope.assert_not_called()
        with patch.object(fixture, 'native_fixture_scope', side_effect=ValueError('not readonly QEMU')):
            with self.assertRaisesRegex(ValueError, 'not readonly QEMU'):
                fixture.archive_record_limit(fixture.MARKER, settings)

    def test_marker_and_schedule_match_both_independent_participants(self):
        self.assertEqual(fixture.MARKER, fallback.MARKER)
        self.assertEqual(fixture.SCHEDULE, fallback.SCHEDULE)
        self.assertFalse(fixture.exact({**fixture.MARKER, 'production_admission': 0}, fixture.MARKER))
        self.assertFalse(fixture.exact({**fixture.SCHEDULE, 'version': True}, fixture.SCHEDULE))

    def test_payload_job_three_is_only_available_on_cold_recovered_source(self):
        self.assertEqual(fixture.payload_job(6, 'B'), 3)
        self.assertEqual(fixture.payload_job(5, 'A'), 1)
        self.assertEqual(fixture.payload_job(5, 'B'), 2)
        self.assertEqual(fixture.payload_job(7, 'A'), 1)
        for step, slot in ((True, 'A'), (8, 'A'), (6, 'A'), (7, 'B'), (5, 'C')):
            with self.subTest(step=step, slot=slot), self.assertRaises(ValueError): fixture.payload_job(step, slot)

    def test_only_three_distinct_consumed_fault_boots_can_open_the_source_phase(self):
        value = {'format': 'sbk.edge.qemu.startup-fault-progress', 'version': 1, 'boots': [
            {'boot': str(uuid.UUID(int=index+1)), 'a_left': 2-index, 'b_left': 3, 'sector_sha256': str(index)*64}
            for index in range(3)]}
        self.assertEqual(fixture.validate_history(value), value)
        changes = [lambda item: item['boots'].append(copy.deepcopy(item['boots'][0])),
                   lambda item: item['boots'][1].__setitem__('boot', item['boots'][0]['boot']),
                   lambda item: item['boots'][1].__setitem__('a_left', True),
                   lambda item: item['boots'][0].__setitem__('b_left', 2),
                   lambda item: item.__setitem__('version', True),
                   lambda item: item.__setitem__('confirmed', True)]
        for change in changes:
            invalid = copy.deepcopy(value); change(invalid)
            with self.subTest(change=changes.index(change)), self.assertRaises(ValueError): fixture.validate_history(invalid)

    def test_sector_crc_padding_and_stable_counter_roles_are_independent(self):
        values = {'BOOT_ORDER': 'A B', 'BOOT_A_LEFT': '0', 'BOOT_B_LEFT': '2', 'SBK_HEALTH_OP': '1'*32}
        raw = sector(values)
        self.assertEqual(fixture.environment(raw), values)
        consumed = sector({**values, 'BOOT_B_LEFT': '1'})
        self.assertEqual(fallback.stable(raw, 'B'), fallback.stable(consumed, 'B'))
        self.assertNotEqual(fallback.stable(raw, 'A'), fallback.stable(consumed, 'A'))
        self.assertEqual(fallback.stable(raw, 'A', both=True), fallback.stable(consumed, 'A', both=True))
        self.assertNotEqual(fallback.stable(raw, 'B'), fallback.stable(sector({**values, 'UNRELATED': 'changed'}), 'B'))
        bad = bytes([raw[0] ^ 1])+raw[1:]
        with self.assertRaises(ValueError): fixture.environment(bad)
        self.assertNotEqual(fallback.stable(raw, 'B'), fallback.stable(sector(values, tail_byte=254), 'B'))


class FallbackPhysicalObserver(unittest.TestCase):
    def test_all_eleven_real_boot_identities_and_actual_trial_counter_are_required(self):
        seen = set()
        for index in range(11):
            observation = physical_boot(index)
            row = fallback.verify_common(observation, index, seen); seen.add(row['boot'])
        self.assertEqual(len(seen), 11)
        # Each signed activation grants one trial attempt. Post-confirm cold
        # startup has three attempts only because health previously reset it.
        self.assertEqual(fallback.COUNTERS[10], (0, 3))

    def test_fault_boot_cannot_claim_gateway_or_native_health(self):
        for name in ('uboot_gateway_health', 'uboot_generation_step', 'uboot_scoped_confirmation',
                     'uboot_health_owner_started', 'uboot_generation_installed', 'update_ready'):
            observation = physical_boot(5); observation['events'].append({'event': name})
            with self.subTest(name=name), self.assertRaises(ValueError): fallback.verify_common(observation, 5, set())

    def test_rejects_counter_boot_root_kernel_ram_and_topology_mismatches(self):
        changes = [lambda item: item['events'].__delitem__(0),
                   lambda item: item['events'].append(copy.deepcopy(item['events'][2])),
                   lambda item: item['events'][0].__setitem__('root_serial', 'SBKLAB-B'),
                   lambda item: item['events'][0]['attempts'][0].__setitem__('remaining', 1),
                   lambda item: item['events'][2].__setitem__('attempt', True),
                   lambda item: item['events'][2].__setitem__('memtotal_kib', 524288),
                   lambda item: item['events'][2]['macs'].append('52:54:00:ab:00:03'),
                   lambda item: item['events'][1].__setitem__('step', 4),
                   lambda item: item['kernels'].__setitem__(0, 'SBK_BOOT_KERNEL slot=A device=2:0'),
                   lambda item: item['selections'].__setitem__(0, 'SBK_BOOT_SELECTION slot=A A=1 B=3')]
        for change in changes:
            observation = physical_boot(5); change(observation)
            with self.subTest(change=changes.index(change)), self.assertRaises(ValueError): fallback.verify_common(observation, 5, set())
        observation = physical_boot(5)
        with self.assertRaises(ValueError): fallback.verify_common(observation, 5, {observation['events'][2]['boot']})
        for index in (True, -1, 11):
            with self.subTest(index=index), self.assertRaises(ValueError): fallback.verify_common(observation, index, set())

    def test_new_cold_indices_do_not_expand_legacy_scenarios(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location('fallback_runner_test', ROOT/'tools/qemu/run-ota-signed-install-lab.py')
        runner = importlib.util.module_from_spec(spec); spec.loader.exec_module(runner)
        self.assertEqual(runner.boot_prefix(True, 10, True), 'cold-10')
        self.assertEqual(runner.boot_prefix(True, 4, False), 'cold-4')
        for cold, index, generation in ((True, 5, False), (False, 10, True), (True, 11, True), (True, True, True)):
            with self.subTest(cold=cold, index=index, generation=generation), self.assertRaises(ValueError):
                runner.boot_prefix(cold, index, generation)


class FallbackGuestSelection(unittest.TestCase):
    setUp = GenerationGuestStep.setUp
    put = GenerationGuestStep.put
    def test_source_health_is_bound_to_the_old_generation_source_then_third_candidate(self):
        self.put('etc/sbk-generation-lab.json', fixture.MARKER)
        self.put('state/generation-progress.json', {'step': 5}); self.put('etc/sbk-slot', 'B\n')
        self.put('state/nor-guard/install-2-intent.json', {'generation': 2, 'source_slot': 'B', 'target_slot': 'A'})
        with patch.object(fixture, 'history', return_value={'boots': [1, 2, 3]}):
            selected = guest.scenario(); self.assertEqual(selected['generation'], 2); self.assertEqual(selected['actions'], [])
            self.put('state/generation-progress.json', {'step': 6})
            self.assertEqual(guest.scenario()['install_generation'], 3)
            self.put('state/generation-progress.json', {'step': 7}); self.put('etc/sbk-slot', 'A\n')
            self.put('state/nor-guard/install-3-intent.json', {'generation': 3, 'source_slot': 'B', 'target_slot': 'A'})
            self.assertEqual(guest.scenario()['generation'], 3)
        self.put('state/generation-progress.json', {'step': 5}); self.put('etc/sbk-slot', 'B\n')
        with patch.object(fixture, 'history', return_value={'boots': [1, 2]}), self.assertRaises(AssertionError): guest.scenario()


class FallbackRawProofAudit(unittest.TestCase):
    def model(self):
        observation = physical_boot(8); boot = observation['events'][2]['boot']; operation = '9'*32
        values = {'BOOT_ORDER': 'A B', 'BOOT_A_LEFT': '0', 'BOOT_B_LEFT': '2',
                  'SBK_HEALTH_OP': 'a'*32, 'SBK_HEALTH_BOOT': str(uuid.UUID(int=5)), 'SBK_TRIAL_GENERATION': '2'}
        startup = sector(values)
        after = sector({**values, 'BOOT_ORDER': 'B A', 'BOOT_B_LEFT': '3', 'SBK_HEALTH_OP': operation, 'SBK_HEALTH_BOOT': boot})
        installed = {'source_slot': 'B', 'target_slot': 'A', 'source_sha256': 'b'*64, 'candidate_sha256': 'c'*64, 'job': 'd'*32}
        encode = lambda value: (json.dumps(value, sort_keys=True)+'\n').encode()
        previous = {'generation': 2, 'revision': 2}
        context = {'request': json.dumps({'deadline_ms': 2000, 'issued': {'monotonic_ms': 1000},
            'binding': {'slot': 'B', 'job': installed['job'], 'release': installed['source_sha256']}})}
        intent = {'format': 'sbk.edge.nor-guard-lab-intent', 'version': 5, 'boot': boot, 'operation': operation,
                  'action': 'rauc-healthy-B', 'before': fallback.digest(startup), 'after': fallback.digest(after), 'context': context}
        receipt = {'format': 'sbk.edge.nor-guard-lab-receipt', 'version': 5, 'boot': boot, 'operation': operation,
                   'action': intent['action'], 'after': intent['after'], 'context': context, 'effect_dispatches': 1,
                   'resolved_by_readback': True, 'child_quiesced': True, 'completion_ack_used': False, 'install_authority': False}
        good = {'format': 'sbk.edge.qemu.last-good', 'version': 1, 'generation': 2, 'revision': 3, 'boot': boot,
                'running_slot': 'B', 'source_sha256': 'b'*64, 'other_sha256': 'c'*64, 'operation': operation,
                'install_sha256': '1'*64, 'activation_sha256': '2'*64, 'nor': fallback.stamp(after, 'B'),
                'previous_sha256': fallback.digest(encode(previous)), 'health_intent_sha256': fallback.digest(encode(intent)),
                'health_receipt_sha256': fallback.digest(encode(receipt))}
        plan = {'format': 'sbk.edge.qemu.health-plan', 'version': 1, 'before': fallback.stamp(startup, 'B', both=True),
                'expected_last_good': copy.deepcopy(good)}
        records = {'last-good-2-2.json': previous, 'last-good-2-3.json': good,
                   'healthy-'+operation+'-intent.json': intent, 'healthy-'+operation+'-receipt.json': receipt,
                   'health-plan-'+operation+'.json': plan}
        observation['events'] += [
            {'event': 'uboot_generation_step', 'last_good': {'sha256': fallback.digest(encode(good)), 'record': good}},
            {'event': 'uboot_scoped_confirmation', 'boot': boot.replace('-', ''), 'operation': operation,
             'readback_sha256': fallback.digest(after), 'effect_dispatches': 1, 'journal_version': 5}]

        class Records:
            def record(self, leaf):
                value = records[leaf]; return encode(value), value
        return Records(), installed, observation, startup, after, records

    def test_exact_record_chain_and_measured_sectors_bind_source_health(self):
        audit, installed, observation, startup, after, _ = self.model()
        with patch.object(fallback, 'audit_install', return_value=(installed, '1'*64, '2'*64)):
            proof, _ = fallback.audit_good(audit, {}, observation, 2, 3, startup, after)
        self.assertEqual(proof['running_slot'], 'B')
        self.assertEqual(proof['nor']['target_attempts'], 0)

    def test_self_reported_pass_cannot_replace_before_after_chain_or_original_window(self):
        for kind in ('before', 'after', 'plan_version', 'receipt', 'predecessor', 'window', 'release'):
            audit, installed, observation, startup, after, records = self.model()
            operation = '9'*32
            if kind == 'before': startup = sector({'BOOT_ORDER': 'B A', 'BOOT_A_LEFT': '0', 'BOOT_B_LEFT': '2'})
            elif kind == 'after': after = sector({'BOOT_ORDER': 'B A', 'BOOT_A_LEFT': '3', 'BOOT_B_LEFT': '3'})
            elif kind == 'plan_version': records['health-plan-'+operation+'.json']['version'] = 2
            elif kind == 'receipt': records['healthy-'+operation+'-receipt.json']['child_quiesced'] = False
            elif kind == 'predecessor': records['last-good-2-2.json']['revision'] = 1
            else:
                intent = records['healthy-'+operation+'-intent.json']; request = json.loads(intent['context']['request'])
                if kind == 'window': request['deadline_ms'] = 2001
                else: request['binding']['release'] = 'f'*64
                intent['context']['request'] = json.dumps(request)
            if kind in ('receipt', 'window', 'release'):
                encode = lambda value: (json.dumps(value, sort_keys=True)+'\n').encode()
                good = records['last-good-2-3.json']
                good['health_intent_sha256'] = fallback.digest(encode(records['healthy-'+operation+'-intent.json']))
                good['health_receipt_sha256'] = fallback.digest(encode(records['healthy-'+operation+'-receipt.json']))
                records['health-plan-'+operation+'.json']['expected_last_good'] = copy.deepcopy(good)
                fallback.event(observation, 'uboot_generation_step')['last_good']['sha256'] = fallback.digest(encode(good))
            with self.subTest(kind=kind), patch.object(fallback, 'audit_install', return_value=(installed, '1'*64, '2'*64)), self.assertRaises(ValueError):
                fallback.audit_good(audit, {}, observation, 2, 3, startup, after)


class FallbackObservationAudit(unittest.TestCase):
    def model(self):
        observation = physical_boot(8); boot = observation['events'][2]['boot']
        values = {'BOOT_ORDER': 'A B', 'BOOT_A_LEFT': '3', 'BOOT_B_LEFT': '3',
                  'SBK_HEALTH_OP': 'a'*32, 'SBK_HEALTH_BOOT': str(uuid.UUID(int=5))}
        candidate = sector(values); startup = sector({**values, 'BOOT_A_LEFT': '0', 'BOOT_B_LEFT': '2'})
        encode = lambda value: (json.dumps(value, sort_keys=True)+'\n').encode()
        previous = {'nor': fallback.stamp(candidate, 'A')}
        installed = {'source_sha256': 'b'*64, 'candidate_sha256': 'c'*64}; active = {'operation': 'd'*32}
        value = {'format': 'sbk.edge.qemu.fallback-observation', 'version': 1, 'generation': 2,
            'previous_revision': 2, 'previous_sha256': fallback.digest(encode(previous)),
            'install_sha256': fallback.digest(encode(installed)), 'activation_sha256': fallback.digest(encode(active)),
            'boot': boot, 'from_slot': 'A', 'running_slot': 'B', 'source_sha256': 'b'*64, 'other_sha256': 'c'*64,
            'before': fallback.stamp(startup, 'B', both=True), 'restored_stable_sha256': previous['nor']['stable_sha256']}
        records = {'last-good-2-2.json': previous, 'install-2-intent.json': installed, 'activation-2-intent.json': active,
                   'fallback-2-'+boot.replace('-', '')+'.json': value}
        observation['events'].append({'event': 'uboot_generation_fallback_observed', 'observation_sha256': fallback.digest(encode(value))})
        class Records:
            def record(self, name): return encode(records[name]), records[name]
        return Records(), observation, startup, candidate, value

    def test_full_raw_reference_and_counter_restore_prove_the_actual_role_change(self):
        audit, observation, startup, candidate, _ = self.model()
        self.assertEqual(fallback.audit_observation(audit, observation, startup, candidate),
                         fallback.event(observation, 'uboot_generation_fallback_observed')['observation_sha256'])

    def test_an_updated_self_hash_cannot_hide_a_foreign_reference_or_marker(self):
        for field in ('previous_sha256', 'restored_stable_sha256', 'source_sha256', 'from_slot', 'before', 'marker'):
            audit, observation, startup, candidate, value = self.model()
            if field == 'from_slot': value[field] = 'B'
            elif field == 'before': value[field]['source_attempts'] = 1
            elif field == 'marker':
                changed = fixture.environment(startup); changed['SBK_HEALTH_OP'] = 'e'*32
                startup = sector(changed); value['before'] = fallback.stamp(startup, 'B', both=True)
            else: value[field] = 'f'*64
            raw = (json.dumps(value, sort_keys=True)+'\n').encode()
            fallback.event(observation, 'uboot_generation_fallback_observed')['observation_sha256'] = fallback.digest(raw)
            with self.subTest(field=field), self.assertRaises(ValueError): fallback.audit_observation(audit, observation, startup, candidate)


class FallbackDiskRead(unittest.TestCase):
    def test_only_the_initial_preboot_nor_can_be_unprovisioned(self):
        with tempfile.TemporaryDirectory(prefix='sbk-initial-nor-') as temporary:
            image = Path(temporary)/'nor.bin'
            with image.open('xb') as stream:
                stream.truncate(fallback.FLASH_BYTES); stream.write(b'\xff'*fallback.ENV_BYTES)
                stream.seek(fallback.TAIL_OFFSET); stream.write(fallback.TAIL_SENTINEL)
            prepared = {'envstore': str(image)}
            with self.assertRaises(ValueError): fallback.actual_sector(prepared)
            self.assertEqual(len(fallback.actual_sector(prepared, erased_initial=True)[0]), fallback.SECTOR_BYTES)
            with image.open('r+b') as stream: stream.write(b'\0')
            with self.assertRaises(ValueError): fallback.actual_sector(prepared, erased_initial=True)

    def test_real_ext4_reader_checks_closed_names_and_protected_files(self):
        import os
        import shutil
        import subprocess
        if os.geteuid() != 0 or not all(shutil.which(name) for name in ('mke2fs', 'debugfs')):
            self.skipTest('root-owned regular ext4 fixture requires Linux tools')
        with tempfile.TemporaryDirectory(prefix='sbk-fallback-audit-', dir='/var/tmp') as temporary:
            output = Path(temporary); stage = output/'stage'; root = stage/'nor-guard'; root.mkdir(parents=True)
            (root/'owner.lock').write_bytes(b''); (root/'owner.lock').chmod(0o600)
            (root/'install-1-intent.json').write_bytes(b'{}\n'); (root/'install-1-intent.json').chmod(0o600)
            image = output/'journal.ext4'
            with image.open('xb') as stream: stream.truncate(8*1024*1024)
            def build():
                subprocess.run(['mke2fs', '-q', '-F', '-t', 'ext4', '-m', '0', '-d', str(stage), str(image)],
                               check=True, capture_output=True, timeout=10)
            build(); prepared = {'disks': [{'name': 'journal', 'file': str(image)}]}
            audit = fallback.DiskAudit(output, prepared, 0)
            self.assertEqual(audit.record('install-1-intent.json'), (b'{}\n', {}))
            self.assertEqual(len(audit.namespace()), 2)
            (root/'install-1-intent.json').chmod(0o644); build()
            with self.assertRaises(ValueError): fallback.DiskAudit(output, prepared, 1).record('install-1-intent.json')
            (root/'last-good-1-1.next').write_bytes(b''); build()
            with self.assertRaises(ValueError): fallback.DiskAudit(output, prepared, 2).namespace()


class PostConfirmationHealth(unittest.TestCase):
    def setUp(self):
        from types import SimpleNamespace
        self.now, self.records = 0, []
        self.state = {name: {'pid': index+100, 'restarts': 0, 'ready': True,
            'health': {'state': 'healthy', 'checks': {'time_ready': True}}}
            for index, name in enumerate(('manager', 'runtime', 'connector'))}
        self.health = True; self.exit = None; self.steps = []
        def drain(timeout):
            if self.steps: self.now, self.health = self.steps.pop(0)
        self.gateway = SimpleNamespace(snapshot=lambda: self.state, health=lambda: {'trial_candidate': self.health},
            child=SimpleNamespace(poll=lambda: self.exit), drain=drain)
        self.memory = SimpleNamespace(sample=lambda: None)
        self.pids = {name: row['pid'] for name, row in self.state.items()}
        self.monitor = InstalledHealth(self.gateway, self.memory, self.records.append, self.pids, clock=lambda: self.now)

    def test_transient_recovers_only_on_real_trial_candidate(self):
        self.health = False; self.state['connector']['health'] = {'state': 'degraded', 'checks': {'time_ready': False}}
        self.assertFalse(self.monitor.tick()); self.now = 5.9
        self.assertFalse(self.monitor.tick()); self.health = True
        self.assertTrue(self.monitor.tick())
        self.assertEqual([row['event'] for row in self.records],
            ['uboot_generation_service_health_wait', 'uboot_generation_service_health_recovered'])
        self.assertEqual(self.records[0]['services']['connector']['failed_checks'], ['time_ready'])
        self.assertEqual(self.records[-1]['elapsed_ms'], 5900)
        self.assertIsNone(self.monitor.until)
        self.assertTrue(all(row['native_authority'] is False for row in self.records))

    def test_repeated_degraded_samples_cannot_extend_deadline(self):
        self.health = False; self.monitor.tick()
        for current in (1, 3, 5):
            self.now = current; self.assertFalse(self.monitor.tick()); self.assertEqual(self.monitor.until, 6)
        self.now = 6
        with self.assertRaisesRegex(AssertionError, 'recovery deadline'): self.monitor.tick()

    def test_healthy_at_cutoff_cannot_rescue_expired_outage(self):
        self.health = False; self.monitor.tick(); self.now, self.health = 6, True
        with self.assertRaisesRegex(AssertionError, 'recovery deadline'): self.monitor.tick()

    def test_failure_probe_cannot_rescue_expired_outage(self):
        observed = []
        def probe(gateway):
            observed.append(gateway); self.health = True
        self.monitor.failure_observer = probe
        self.health = False; self.monitor.tick(); self.now = 6
        with self.assertRaisesRegex(AssertionError, 'recovery deadline'): self.monitor.tick()
        self.assertEqual(observed, [self.gateway])

    def test_probe_error_preserves_original_failure(self):
        def probe(gateway): raise ValueError('do not expose arbitrary exception text')
        self.monitor.failure_observer = probe; self.exit = 1
        with self.assertRaisesRegex(AssertionError, 'supervisor exited'): self.monitor.tick()
        self.assertEqual(self.records[-1], {'event': 'uboot_generation_failure_probe_error', 'error': 'ValueError'})

    def test_process_or_restart_change_always_fails(self):
        for field in ('pid', 'restarts'):
            original = self.state['runtime'][field]; self.state['runtime'][field] += 1
            with self.subTest(field=field), self.assertRaisesRegex(AssertionError, 'process changed'): self.monitor.tick()
            self.state['runtime'][field] = original

    def test_native_confirmation_pid_cannot_be_rebased_before_monitor(self):
        changed = dict(self.pids); changed['manager'] += 1
        with self.assertRaisesRegex(AssertionError, 'after native confirmation'):
            InstalledHealth(self.gateway, self.memory, self.records.append, changed, clock=lambda: self.now)

    def test_supervisor_exit_fails_immediately(self):
        self.exit = 0
        with self.assertRaisesRegex(AssertionError, 'supervisor exited'): self.monitor.tick()

    def test_action_completion_waits_for_recovery(self):
        self.steps = [(0, False), (1, True)]
        self.monitor.settled()
        self.assertFalse(self.steps); self.assertTrue(self.health); self.assertIsNone(self.monitor.until)
        self.assertEqual(self.records[-1]['event'], 'uboot_generation_service_health_recovered')

    def test_each_recovered_incident_is_bounded_by_quota(self):
        for incident in range(MAX_INCIDENTS):
            self.health = False; self.assertFalse(self.monitor.tick()); self.health = True; self.assertTrue(self.monitor.tick())
        self.health = False
        with self.assertRaisesRegex(AssertionError, 'incident quota'): self.monitor.tick()
        self.assertEqual(self.monitor.incidents, MAX_INCIDENTS+1)


class PreparedHealthCapacity(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import importlib.util
        path=ROOT/'tools/qemu/run-ota-prepared-health-capacity.py'
        spec=importlib.util.spec_from_file_location('prepared_health_test',path);cls.runner=importlib.util.module_from_spec(spec);spec.loader.exec_module(cls.runner)

    def test_requires_isolated_interpreter_and_the_exact_frozen_root(self):
        output=Path('/var/tmp/sbk-edge-health-capacity-test')
        source=output/'source-tree/tools/qemu/run-ota-prepared-health-capacity.py'
        self.runner.check_execution_root(source,output,True,True)
        for filename,target,isolated,bytecode in ((source,output,False,True),(source,output,True,False),
                (ROOT/'tools/qemu/run-ota-prepared-health-capacity.py',output,True,True),
                (source,Path('/tmp/sbk-edge-health-capacity-test'),True,True)):
            with self.assertRaises(ValueError): self.runner.check_execution_root(filename,target,isolated,bytecode)

    def test_rejects_wrong_mode_or_any_existing_run_evidence(self):
        with tempfile.TemporaryDirectory(prefix='sbk-prepared-health-') as directory:
            output=Path(directory);valid={'generation_health_capacity':True}
            self.runner.check_prepared_mode(output,valid)
            for bad in ({},{'generation_health_capacity':1},{**valid,'generation_fallback':True},{**valid,'generation_preconfirm':True}):
                with self.assertRaises(ValueError): self.runner.check_prepared_mode(output,bad)
            for leaf in ('generation-boot-0.json','report.json','frozen-execution.json'):
                path=output/leaf;path.write_text('{}')
                with self.assertRaises(ValueError): self.runner.check_prepared_mode(output,valid)
                path.unlink()


class HealthCapacityMarker(unittest.TestCase):
    def test_cli_and_package_reject_incompatible_modes_before_preparation(self):
        import contextlib
        import importlib.util
        import io
        from types import SimpleNamespace
        spec=importlib.util.spec_from_file_location('capacity_cli_test',ROOT/'tools/qemu/run-ota-signed-install-lab.py')
        driver=importlib.util.module_from_spec(spec);spec.loader.exec_module(driver)
        required=['output','uboot-json','mtd-modules-extra','boot-source-probe','probe-sysroot','env-tools-json','rauc-target-json',
            'boot-handler','rauc-launcher','guarded-env-json','boot-effect-lab','rauc-boot-client','install-lab','host-tool-json']
        argv=['capacity-cli']+[part for name in required for part in ('--'+name,'/var/tmp/sbk-no-such-capacity-input')]
        for mode in ([],['--generation-lab','--generation-fallback'],['--generation-lab','--generation-preconfirm']):
            with patch.object(sys,'argv',argv+['--generation-health-capacity']+mode),contextlib.redirect_stderr(io.StringIO()),\
                 patch.object(driver,'trust',side_effect=AssertionError('preparation must not run')):
                with self.assertRaises(SystemExit) as caught: driver.main()
                self.assertEqual(caught.exception.code,2)
        with self.assertRaisesRegex(ValueError,'standard generation sequence'):
            lab.prepare_generation(SimpleNamespace(output=Path('/var/tmp/sbk-no-such-capacity-input'),generation_health_capacity=True,
                generation_fallback=True,generation_preconfirm=False),trust=None,rebuild=None)

    def test_required_marker_binds_actual_owner_and_never_falls_back_on_json_null(self):
        digest = 'a'*64; marker = capacity.marker(digest)
        self.assertEqual(capacity.owner_version(True,marker,digest),5)
        self.assertEqual(capacity.owner_version(True,capacity.NO_MARKER,''),4)
        self.assertEqual(capacity.owner_version(False,capacity.NO_MARKER,''),1)
        for bad in (None,False,{},capacity.marker('b'*64),{**marker,'version':True},{**marker,'production_admission':0}):
            with self.subTest(marker=bad),self.assertRaises(AssertionError): capacity.owner_version(True,bad,digest)
        with self.assertRaises(AssertionError): capacity.owner_version(False,marker,digest)
        self.assertEqual(lab.capacity_observer().marker(digest),marker)

    def test_preallocation_must_be_reported_before_any_effect(self):
        boot='11111111-1111-4111-8111-111111111111';job='b'*32
        names=['uboot_generation_candidate_gate','uboot_generation_health_capacity_ready','uboot_generation_target_disabled',
            'uboot_generation_installed','uboot_generation_activated']
        rows=[{'event':name} for name in names]
        rows[1].update(generation=1,job=job,boot=boot,sessions=4,preallocation_sha256='a'*64,production_admission=False)
        self.assertEqual(capacity.verify_event_order(rows,1,job,boot),'a'*64)
        for bad in (rows[:1]+rows[2:]+rows[1:2],rows+rows[1:2],rows[:1]+rows[2:]):
            with self.assertRaises(AssertionError): capacity.verify_event_order(bad,1,job,boot)
        with self.assertRaises(AssertionError): capacity.verify_event_order(rows,1,'c'*32,boot)

    def test_opt_in_host_verifier_requires_actual_inode_observation_and_source_digest(self):
        prepared,observed=confirmed_boot();prepared['generation_health_capacity']=True;prepared['generation_policies']=[{'job':'b'*32}]
        boot=observed['events'][0]['boot'];proof=observed['events'][3]
        value={'generation':1,'revision':1,'session':0,'operation':proof['operation'],'boot':boot,'manifest_inode':[8,100],
            'manifest_sha256':'f'*64,'preallocation_sha256':'a'*64,'actual_inode_observation':True,
            'files':{role:[8,101+i] for i,role in enumerate(capacity.ROLES)}}
        observed['events'][1]['health_capacity']=value;observed['events'][4]['preallocation_sha256']='a'*64
        origin='22222222-2222-4222-8222-222222222222'
        names=['uboot_generation_candidate_gate','uboot_generation_health_capacity_ready','uboot_generation_target_disabled',
            'uboot_generation_installed','uboot_generation_activated']
        predecessor={'events':[{'event':'uboot_generation_boot_complete','boot':origin}]+[{'event':name} for name in names]}
        predecessor['events'][2].update(generation=1,job='b'*32,boot=origin,sessions=4,preallocation_sha256='a'*64,production_admission=False)
        predecessor['events'][-1]['receipt']={'running_slot':'A','outcome':'activated','observed':{'source_attempts':2,'target_attempts':1}}
        self.assertTrue(lab.verify_boot(prepared,observed,1,set(),predecessor=predecessor))
        for change in (lambda v:v.__setitem__('actual_inode_observation',False),lambda v:v.__setitem__('session',1),
                       lambda v:v.__setitem__('preallocation_sha256','c'*64),lambda v:v['files'].__setitem__('receipt',[8,101])):
            bad=copy.deepcopy(observed);change(bad['events'][1]['health_capacity']);previous=set()
            with self.assertRaises(AssertionError): lab.verify_boot(prepared,bad,1,previous,predecessor=predecessor)
            self.assertEqual(previous,set())


@unittest.skipUnless(sys.platform.startswith('linux'),'actual Linux inode/extent observer fixture')
class HealthCapacityFiles(unittest.TestCase):
    """Real files exercise the observer, not native install/signature authority."""
    def setUp(self):
        self.temporary=tempfile.TemporaryDirectory(prefix='sbk-capacity-observer-');self.addCleanup(self.temporary.cleanup)
        self.root=Path(self.temporary.name);self.state=self.root/'state';self.state.mkdir(mode=0o755)
        self.bank=self.state/'health-capacity-1';self.bank.mkdir(mode=0o700);self.journal=self.root/'journal';self.journal.mkdir(mode=0o700)
        self.uid=os.geteuid();self.operation='d'*32;self.boot='11111111-1111-4111-8111-111111111111'
        self.write(self.bank/'owner.lock',b'');self.write(self.journal/'owner.lock',b'')
        self.intent=self.journal/f'healthy-{self.operation}-intent.json';self.plan=self.journal/f'health-plan-{self.operation}.json'
        self.receipt=self.journal/f'healthy-{self.operation}-receipt.json';self.good=self.journal/'last-good-1-1.json';self.binding=self.bank/'s0-binding.json'
        self.outcome=self.bank/'s0-outcome.reserve'
        body={'operation':self.operation,'boot':self.boot}
        self.write(self.intent,self.raw(body));self.write(self.receipt,self.raw(body));self.write(self.plan,b'{}\n')
        self.write(self.good,self.raw({**body,'generation':1,'revision':1}));self.write(self.binding,b'{}\n');self.write(self.outcome,b'')
        import ctypes
        native=ctypes.CDLL(None,use_errno=True);native.fallocate.argtypes=[ctypes.c_int,ctypes.c_int,ctypes.c_longlong,ctypes.c_longlong]
        descriptor=os.open(self.outcome,os.O_RDWR)
        try: self.assertEqual(native.fallocate(descriptor,1,0,4096),0)
        finally: os.close(descriptor)
        files=[capacity.identity(os.lstat(path)) for path in (self.binding,self.intent,self.plan,self.receipt,self.outcome,self.good)]
        installed={}
        for role in ('intent','receipt'):
            raw=self.raw({'role':role});self.write(self.journal/f'install-1-{role}.json',raw);installed['install_'+role+'_sha256']=capacity.digest(raw)
        final_path=self.bank/'manifest.json';self.write(final_path,b'{}\n')
        shared={'directory':capacity.identity(os.lstat(self.bank)),'lease':capacity.identity(os.lstat(self.bank/'owner.lock')),
            'journal':capacity.identity(os.lstat(self.journal)),'journal_lease':capacity.identity(os.lstat(self.journal/'owner.lock')),'files':[files]}
        early={**shared,'format':'sbk.edge.qemu.health-preallocation','version':1,'request':'observer-fixture-only',
            'manifest_file':capacity.identity(os.lstat(final_path))}
        early_raw=self.raw(early);self.write(self.bank/'preallocation.json',early_raw)
        final={**shared,'format':'sbk.edge.qemu.health-capacity','version':2,'scope':{'generation':1,**installed},'preallocation_sha256':capacity.digest(early_raw)}
        final_raw=self.raw(final);self.write(final_path,final_raw)
        self.write(self.binding,self.raw({'format':'sbk.edge.qemu.health-capacity-binding','version':1,'index':0,'operation':self.operation,
            'manifest_sha256':capacity.digest(final_raw),'intent':self.intent.read_text()}))

    @staticmethod
    def raw(value): return (json.dumps(value,separators=(',',':'),sort_keys=True)+'\n').encode()
    @staticmethod
    def write(path,raw): path.write_bytes(raw);path.chmod(0o600)
    def observe(self): return capacity.observe(self.state,self.journal,1,self.operation,1,self.boot,uid=self.uid)

    def test_accepts_real_original_nodes_and_does_not_modify_any_file(self):
        paths=list(self.bank.iterdir())+list(self.journal.iterdir());before={p:capacity.stamp(os.lstat(p)) for p in paths}
        result=self.observe();self.assertTrue(result['actual_inode_observation']);self.assertEqual(result['session'],0)
        self.assertEqual(before,{p:capacity.stamp(os.lstat(p)) for p in paths})

    def test_same_bytes_foreign_receipt_inode_is_rejected(self):
        raw=self.receipt.read_bytes();self.receipt.rename(self.root/'old');self.write(self.receipt,raw)
        with self.assertRaisesRegex(AssertionError,'original receipt inode'): self.observe()

    def test_same_bytes_foreign_manifest_inode_is_rejected(self):
        path=self.bank/'manifest.json';raw=path.read_bytes();path.rename(self.root/'old');self.write(path,raw)
        with self.assertRaises(AssertionError): self.observe()

    def test_symlink_and_hardlink_are_rejected(self):
        self.intent.rename(self.root/'old');self.intent.symlink_to(self.root/'old')
        with self.assertRaises(OSError): self.observe()
        self.intent.unlink();os.link(self.root/'old',self.intent)
        with self.assertRaises(AssertionError): self.observe()

    def test_missing_or_lost_completion_extent_never_gets_repaired(self):
        with self.outcome.open('r+b') as stream: stream.truncate(1);stream.truncate(0)
        self.assertEqual(self.outcome.stat().st_blocks,0)
        with self.assertRaises(AssertionError): self.observe()
        self.assertEqual(self.outcome.stat().st_blocks,0);self.outcome.unlink()
        with self.assertRaises(FileNotFoundError): self.observe()
        self.assertFalse(self.outcome.exists())

    def test_wrong_binding_and_duplicate_json_keys_are_rejected(self):
        value=json.loads(self.binding.read_bytes());value['manifest_sha256']='a'*64;self.write(self.binding,self.raw(value))
        with self.assertRaises(AssertionError): self.observe()
        with self.assertRaisesRegex(AssertionError,'duplicate JSON key'): capacity.decode(b'{"version":1,"version":1}')


if __name__ == '__main__': unittest.main()
