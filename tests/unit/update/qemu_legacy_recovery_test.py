"""Bootstrap format tests only; no old Owner execution or recovery claim."""
import ctypes
import ctypes.util
import gzip
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT/'tools/qemu'))
sys.path.insert(0, str(ROOT/'tests/integration'))
import ota_legacy_recovery as legacy
import gateway_legacy_recovery as guest
from gateway_rauc_health import request_diagnostic
from ota_uboot_lab import boot_script

spec = importlib.util.spec_from_file_location('legacy_runner_test', ROOT/'tools/qemu/run-ota-legacy-recovery.py')
runner = importlib.util.module_from_spec(spec); spec.loader.exec_module(runner)


def archive_entries(data):
    library = ctypes.util.find_library('archive')
    if library is None: raise unittest.SkipTest('independent libarchive parser unavailable')
    api = ctypes.CDLL(library)
    pointer = ctypes.c_void_p
    signatures = {
        'archive_read_new': ([], pointer), 'archive_read_free': ([pointer], ctypes.c_int),
        'archive_read_support_filter_all': ([pointer], ctypes.c_int),
        'archive_read_support_format_cpio': ([pointer], ctypes.c_int),
        'archive_read_open_memory': ([pointer, pointer, ctypes.c_size_t], ctypes.c_int),
        'archive_read_next_header': ([pointer, ctypes.POINTER(pointer)], ctypes.c_int),
        'archive_read_data': ([pointer, pointer, ctypes.c_size_t], ctypes.c_ssize_t),
        'archive_entry_pathname': ([pointer], ctypes.c_char_p),
        'archive_entry_mode': ([pointer], ctypes.c_uint),
        'archive_entry_size': ([pointer], ctypes.c_int64),
        'archive_entry_uid': ([pointer], ctypes.c_int64),
        'archive_entry_gid': ([pointer], ctypes.c_int64),
        'archive_entry_mtime': ([pointer], ctypes.c_long),
        'archive_entry_nlink': ([pointer], ctypes.c_uint),
        'archive_entry_rdevmajor': ([pointer], ctypes.c_uint64),
        'archive_entry_rdevminor': ([pointer], ctypes.c_uint64),
    }
    for name, (arguments, result) in signatures.items():
        function = getattr(api, name)
        function.argtypes, function.restype = arguments, result
    reader = api.archive_read_new()
    if not reader: raise AssertionError('libarchive allocation')
    memory = ctypes.create_string_buffer(data)
    result = {}
    try:
        assert api.archive_read_support_filter_all(reader) == 0
        assert api.archive_read_support_format_cpio(reader) == 0
        assert api.archive_read_open_memory(reader, memory, len(data)) == 0
        while True:
            entry = pointer()
            code = api.archive_read_next_header(reader, ctypes.byref(entry))
            if code == 1: break
            assert code == 0
            name = api.archive_entry_pathname(entry).decode('ascii')
            assert name not in result and len(result) < legacy.MAX_ENTRIES
            size = api.archive_entry_size(entry)
            assert 0 <= size <= legacy.MAX_FILE_BYTES
            payload = bytearray()
            while len(payload) < size:
                block = ctypes.create_string_buffer(min(65536, size-len(payload)))
                count = api.archive_read_data(reader, block, len(block))
                assert 0 < count <= len(block)
                payload.extend(block.raw[:count])
            result[name] = dict(data=bytes(payload), mode=api.archive_entry_mode(entry),
                uid=api.archive_entry_uid(entry), gid=api.archive_entry_gid(entry),
                mtime=api.archive_entry_mtime(entry), links=api.archive_entry_nlink(entry),
                major=api.archive_entry_rdevmajor(entry), minor=api.archive_entry_rdevminor(entry))
    finally:
        api.archive_read_free(reader)
    return result


class LegacyBootstrap(unittest.TestCase):
    def members(self):
        # Not a runnable ARM64 busybox: this suite proves archive serialization.
        return {'init': b'#!/bin/busybox sh\nexit 0\n', 'bin/busybox': b'fixture-only',
                'probe/marker.json': b'{"production_admission":false}\n'}

    def test_independent_reader_verifies_metadata_bytes_console_and_reproducibility(self):
        with tempfile.TemporaryDirectory(prefix='sbk-legacy-bootstrap-') as temporary:
            root = Path(temporary)
            first, second = root/'one.cpio.gz', root/'two.cpio.gz'
            metadata = legacy.build_initramfs(first, self.members())
            legacy.build_initramfs(second, dict(reversed(list(self.members().items()))))
            self.assertEqual(first.read_bytes(), second.read_bytes())
            decoded = archive_entries(first.read_bytes())
            self.assertFalse(metadata['production_admission'])
            self.assertEqual(len(gzip.decompress(first.read_bytes())), metadata['expanded_bytes'])
            self.assertEqual(len(decoded), metadata['entries'])
            for name, data in self.members().items():
                self.assertEqual(decoded[name]['data'], data)
                self.assertTrue(stat.S_ISREG(decoded[name]['mode']))
                self.assertEqual(stat.S_IMODE(decoded[name]['mode']), 0o755 if name in ('init', 'bin/busybox') else 0o644)
                self.assertEqual(decoded[name]['links'], 1)
            for entry in decoded.values():
                self.assertEqual((entry['uid'], entry['gid'], entry['mtime']), (0, 0, 0))
            self.assertTrue(stat.S_ISCHR(decoded['dev/console']['mode']))
            self.assertEqual((decoded['dev/console']['major'], decoded['dev/console']['minor']), (5, 1))
            self.assertFalse((root/'dev').exists())  # Device entry was never created on the host.

    def test_refuses_path_escape_reserved_names_and_parent_file_collisions(self):
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary)/'out.cpio.gz'
            for name in ('/escape', '../escape', 'a/../b', './init', 'a//b', 'a\\b', 'nul\0x',
                         'dev/console', 'dev/console/child', 'TRAILER!!!', 'a/'*9+'b', 'x'*129, 'bin'):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    legacy.build_initramfs(target, {**self.members(), name: b'x'})
                self.assertFalse(target.exists())

    def test_refuses_mutable_payload_unknown_executable_and_missing_bootstrap(self):
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary)/'out.cpio.gz'
            for members, executable in (({**self.members(), 'x': bytearray(b'x')}, frozenset()),
                                         (self.members(), frozenset({'missing'})), ({'init': b'x'}, frozenset())):
                with self.subTest(members=list(members)), self.assertRaises(ValueError):
                    legacy.build_initramfs(target, members, executable=executable)
            self.assertFalse(target.exists())

    def test_count_expansion_compression_limits_fail_before_publication(self):
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary)/'out.cpio.gz'
            cases = [{**self.members(), **{f'x{i}': b'' for i in range(legacy.MAX_FILES)}},
                     {**self.members(), **{f'tree{i}/a/b/c/d/e/f': b'' for i in range(20)}},
                     {**self.members(), 'large': b'x'*(legacy.MAX_FILE_BYTES+1)},
                     {**self.members(), 'large1': b'x'*(5*1024*1024), 'large2': b'y'*(5*1024*1024)},
                     {**self.members(), 'entropy': os.urandom(legacy.MAX_COMPRESSED_BYTES+4096)}]
            for index, members in enumerate(cases):
                with self.subTest(case=index), self.assertRaises(ValueError):
                    legacy.build_initramfs(target, members)
                self.assertFalse(target.exists())
            self.assertEqual(list(Path(temporary).iterdir()), [])

    def test_no_replace_and_symlink_output_leave_existing_files_unchanged(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            target, existing = root/'out.cpio.gz', root/'existing'
            existing.write_bytes(b'keep')
            target.symlink_to(existing)
            with self.assertRaises(FileExistsError): legacy.build_initramfs(target, self.members())
            self.assertEqual(existing.read_bytes(), b'keep')
            self.assertTrue(target.is_symlink())
            self.assertFalse(list(root.glob('*.next')))

    def test_parent_alias_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root/'alias').symlink_to(root, target_is_directory=True)
            with self.assertRaises(ValueError): legacy.build_initramfs(root/'alias/out.gz', self.members())

    def test_initrd_handoff_preserves_counter_logic_and_uses_no_persistent_scratch(self):
        base = boot_script(paired_kernel=True, transient_scratch=True)
        actual = legacy.legacy_boot_script()
        self.assertIn('booti ${kernel_addr_r} ${ramdisk_addr_r}:${sbk_legacy_bytes} ${fdtcontroladdr}', actual)
        self.assertLess(actual.index('load virtio 0:0 ${ramdisk_addr_r}'), actual.index('saveenv'))
        self.assertLess(actual.index('setenv fileaddr ${sbk_legacy_fileaddr}'), actual.index('saveenv'))
        self.assertLess(actual.index('setenv filesize ${sbk_legacy_filesize}'), actual.index('saveenv'))
        self.assertNotIn('setenv sbk_legacy', actual)
        self.assertEqual(actual.count('setexpr BOOT_A_LEFT'), base.count('setexpr BOOT_A_LEFT'))
        self.assertEqual(actual.count('setexpr BOOT_B_LEFT'), base.count('setexpr BOOT_B_LEFT'))
        self.assertEqual(boot_script(paired_kernel=True, transient_scratch=True), base)
        with patch.object(legacy, 'boot_script', return_value='different handoff'):
            with self.assertRaises(ValueError): legacy.legacy_boot_script()


class LegacyScenario(unittest.TestCase):
    def pending(self):
        boot = 'a4b5f5a9-76f2-45a6-bfc5-9a11d47501e0'; compact = boot.replace('-', '')
        operation = '1'*32; sector = '2'*64
        binding = {'boot': compact, 'slot': 'A', 'release': '3'*64, 'job': '4'*32}
        encoded = json.dumps({'observation': {'admitted': True, 'current_boot': compact, 'binding': binding}})
        admission = {'format': 'sbk.edge.native-health-admission', 'version': 1, 'admission': encoded,
                     'native_sha256': '7'*64}
        request = {'operation': operation, 'boot': compact, 'binding': binding, 'method': 'confirm',
                   'kind': 'request', 'deadline_ms': 2000, 'issued': {'monotonic_ms': 1000}}
        intent = {'format': 'sbk.edge.nor-guard-lab-intent', 'version': 5, 'production_admission': False,
                  'boot': boot, 'operation': operation, 'action': 'rauc-healthy-A', 'before': sector,
                  'context': {'admission': encoded, 'native_admission_sha256': admission['native_sha256'],
                              'request': json.dumps(request)}, 'deadline_ms': 2000, 'issued_monotonic_ms': 1000}
        records = {'install-1-intent.json': {'source_slot': 'A', 'target_slot': 'B', 'generation': 1,
                   'source_sha256': binding['release'], 'job': binding['job']},
                   'health-admission-'+compact+'.json': admission, 'healthy-'+operation+'-intent.json': intent}
        return boot, operation, sector, records

    def delta(self, records, boot, sector, before=None):
        raw = {name: json.dumps(value).encode() for name, value in records.items()}
        hashes = {name: hashlib.sha256(value).hexdigest() for name, value in raw.items()}
        before = before if before is not None else {'install-1-intent.json': hashes['install-1-intent.json']}
        return guest.rejection_delta(before, hashes, raw.__getitem__, boot, 'A', sector, native_sha256='7'*64)

    def test_pending_admission_intent_is_reported_without_claiming_unchanged_journal(self):
        boot, operation, sector, records = self.pending()
        delta = self.delta(records, boot, sector)
        self.assertFalse(delta['root_journal_unchanged'])
        self.assertEqual(delta['pending_operation'], operation)
        raw = {name: json.dumps(value).encode() for name, value in records.items()}
        hashes = {name: hashlib.sha256(value).hexdigest() for name, value in raw.items()}
        class Audit:
            def record(self, name): return raw[name], records[name]
        # Both audits independently bind the raw records; NOR uses actual bytes.
        actual_sector = b'fixture-NOR'
        sector_hash = hashlib.sha256(actual_sector).hexdigest()
        records['healthy-'+operation+'-intent.json']['before'] = sector_hash
        raw.update({name: json.dumps(value).encode() for name, value in records.items()})
        hashes.update({name: hashlib.sha256(value).hexdigest() for name, value in raw.items()})
        before = {'install-1-intent.json': hashes['install-1-intent.json']}
        runner.audit_rejection(Audit(), before, hashes, {**delta, 'NOR_unchanged': True},
                               {'before_sector_sha256': sector_hash}, boot, 'A', actual_sector, native_sha256='7'*64)
        with self.assertRaises(ValueError):
            runner.audit_rejection(Audit(), before, hashes, {**delta, 'NOR_unchanged': True, 'root_journal_unchanged': True},
                                   {'before_sector_sha256': sector_hash}, boot, 'A', actual_sector, native_sha256='7'*64)

    def test_pending_delta_rejects_commit_unknown_mutation_wrong_binding_and_deadline(self):
        for mode in ('receipt', 'plan', 'missing', 'changed', 'boot', 'window', 'digest'):
            boot, operation, sector, records = self.pending()
            before = {'install-1-intent.json': hashlib.sha256(json.dumps(records['install-1-intent.json']).encode()).hexdigest()}
            intent = records['healthy-'+operation+'-intent.json']
            if mode == 'receipt': records['healthy-'+operation+'-receipt.json'] = {}
            if mode == 'plan': records['health-plan-'+operation+'.json'] = {}
            if mode == 'missing': del records['install-1-intent.json']
            if mode == 'changed': records['install-1-intent.json']['job'] = '5'*32
            if mode == 'boot': intent['boot'] = '00000000-0000-0000-0000-000000000001'
            if mode == 'window': intent['deadline_ms'] = 2001
            if mode == 'digest': intent['context']['native_admission_sha256'] = '0'*64
            with self.subTest(mode=mode), self.assertRaises(ValueError): self.delta(records, boot, sector, before)

    def test_empty_delta_and_admission_only_are_distinct_from_pending_intent(self):
        boot, operation, sector, records = self.pending()
        del records['healthy-'+operation+'-intent.json']
        self.assertIsNone(self.delta(records, boot, sector)['pending_operation'])
        records = {'install-1-intent.json': records['install-1-intent.json']}
        self.assertEqual(self.delta(records, boot, sector),
                         {'root_journal_unchanged': True, 'added_root_records': [], 'pending_operation': None})

    def test_request_diagnostic_has_a_closed_static_vocabulary(self):
        for prefix in (b'Root health owner request: ', b'Root health owner request: RAUC health owner LAB: '):
            self.assertEqual(request_diagnostic(prefix+b'install NOR primary scope')['reason'], 'install NOR primary scope')
        self.assertEqual(request_diagnostic(b'Root health owner request: private/path/token')['reason'], 'other')
        self.assertEqual(request_diagnostic(b'Root health owner request: install NOR primary scope suffix')['reason'], 'other')
        self.assertIsNone(request_diagnostic(b'unrelated stderr'))

    def test_real_entrypoint_and_imported_callback_share_exception_identity(self):
        # Python routing regression only. No fake native execution evidence.
        script = '''import runpy, sys, types
def callback():
    import gateway_legacy_recovery as value
    value.state = lambda: {}
    value.store = lambda state: None
    raise value.LegacyRejected({'event': 'identity_test', 'recovery_supported': False})
sys.modules['gateway_image_boot'] = types.SimpleNamespace(main=callback)
sys.argv = [sys.argv[1], '--gateway']
runpy.run_path(sys.argv[0], run_name='__main__')
'''
        result = subprocess.run([sys.executable, '-B', '-c', script, str(ROOT/'tests/integration/gateway_legacy_recovery.py')],
                                env={**os.environ, 'PYTHONPATH': str(ROOT/'tests/integration')}, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr.decode())
        self.assertEqual(json.loads(result.stdout), {'event': 'identity_test', 'recovery_supported': False})

    def test_static_closure_keeps_transitive_qemu_imports_and_directory_identity(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            integration, qemu = root/'tests/integration', root/'tests/qemu'
            integration.mkdir(parents=True); qemu.mkdir()
            entry, master, helper = integration/'entry.py', qemu/'master.py', integration/'helper.py'
            entry.write_text('from master import Peer\nimport json\n')
            master.write_text('from helper import value\n'); helper.write_text('value = 3\n')
            (integration/'unused.py').write_text('raise RuntimeError("not imported")\n')
            self.assertEqual(legacy.integration_closure({entry}, root), {entry, master, helper})

    def test_ambiguous_or_external_local_sources_fail_before_archive(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            integration, qemu = root/'tests/integration', root/'tests/qemu'
            integration.mkdir(parents=True); qemu.mkdir()
            entry = integration/'entry.py'; entry.write_text('import shared\n')
            (integration/'shared.py').write_text('value = 1\n'); (qemu/'shared.py').write_text('value = 2\n')
            with self.assertRaises(ValueError): legacy.integration_closure({entry}, root)
            outside = root/'outside.py'; outside.write_text('value = 3\n')
            with self.assertRaises(ValueError): legacy.integration_closure({outside}, root)

    def test_preconfirm_uses_one_real_trial_and_postconfirm_uses_three(self):
        self.assertEqual([guest.selected_phase('pre-confirm', index) for index in range(3)], ['bootstrap', 'fault', 'source'])
        self.assertEqual([guest.selected_phase('post-confirm', index) for index in range(6)],
                         ['bootstrap', 'candidate', 'fault', 'fault', 'fault', 'source'])
        for case, step in (('pre-confirm', True), ('pre-confirm', 3), ('post-confirm', -1), ('other', 0)):
            with self.subTest(case=case, step=step), self.assertRaises(ValueError): guest.selected_phase(case, step)

    def test_scope_cannot_turn_self_declaration_or_another_executable_into_old_owner(self):
        scope = {'format': guest.FORMAT, 'version': 1, 'case': 'pre-confirm',
                 'owner_sha256': guest.OWNER_SHA, 'production_admission': False}
        self.assertEqual(guest.validate_scope(scope), scope)
        for key, value in (('version', True), ('case', []), ('case', 'other'),
                           ('owner_sha256', '0'*64), ('production_admission', 0), ('extra', True)):
            with self.subTest(key=key), self.assertRaises(ValueError): guest.validate_scope({**scope, key: value})

    def test_generic_timeout_or_clock_failure_cannot_be_called_unsupported_recovery(self):
        self.assertIsNone(guest.rejection_reason(TimeoutError('Owner deadline')))
        self.assertIsNone(guest.rejection_reason(RuntimeError('clock')))
        original = RuntimeError('RAUC health owner LAB: install NOR primary scope')
        wrapper = AssertionError('transport cleanup'); wrapper.__context__ = original
        self.assertEqual(guest.rejection_reason(wrapper), 'install NOR primary scope')


if __name__ == '__main__': unittest.main()
