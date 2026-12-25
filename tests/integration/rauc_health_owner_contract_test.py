"""No owner/device role may execute outside explicit QEMU LAB context."""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

BINARY = Path(sys.argv.pop(1))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/qemu'))
from ota_root_readers import INSTALL_FORMATS, INSTALL_NOTE_TYPE, MAX_ELF, _note, _notes, measure, parse_install_support, parse_support


def fixture_note(path):
    # Host sanitizer instrumentation can make the ELF larger than the packaging cap.
    # The PT_NOTE reader still checks every offset and bounds its reads.
    with path.open('rb') as file:
        fd = file.fileno()
        return _note(lambda offset, count: os.pread(fd, count, offset), os.fstat(fd).st_size, 62)


class NativeOwnerContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='sbk-root-reader-contract-')
        cls.root = Path(cls.temporary.name); cls.root.chmod(0o755)
        cls.stripped = cls.root / 'owner'; shutil.copyfile(BINARY, cls.stripped); cls.stripped.chmod(0o755)
        subprocess.run(['strip', '--strip-all', str(cls.stripped)], check=True, timeout=10)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_host_rejects_every_role_before_native_device_or_state_access(self):
        for arguments in ([], ['--serve', '/nonexistent.json'], ['--serve-config-generation', '/nonexistent.json'],
                          ['--serve-config-target', '/nonexistent.json'], ['--serve-config-fallback', '/nonexistent.json'],
                          ['--inspect-config-window', '/nonexistent.json'],
                          ['--bootstrap-config-window', '/nonexistent.json'],
                          ['--serve-config-window-target', '/nonexistent.json'],
                          ['--serve-config-window-fallback', '/nonexistent.json'],
                          ['--updater', 'a' * 32, '2', 'enroll'], ['--device=/dev/anything'],
                          ['--reader-support', '--serve', '/nonexistent.json'], ['--reader-support', '--reader-support'],
                          ['--reader-support=/nonexistent.json']):
            result = subprocess.run([str(BINARY), *arguments], capture_output=True, timeout=3)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b'RAUC health owner LAB:', result.stderr)
            self.assertEqual(result.stdout, b'')

    def test_exact_query_runs_without_root_and_matches_note_after_strip(self):
        credentials = {'user': 65534, 'group': 65534, 'extra_groups': ()} if os.geteuid() == 0 else {}
        result = subprocess.run([str(self.stripped), '--reader-support'], capture_output=True, timeout=3, **credentials)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b'')
        raw = fixture_note(self.stripped)
        self.assertEqual(result.stdout, raw + b'\n')
        self.assertEqual(parse_support(raw), json.loads(result.stdout))
        self.assertEqual(fixture_note(BINARY), raw)
        if self.stripped.stat().st_size <= MAX_ELF:
            measured = measure(self.stripped, 62)
            self.assertEqual(measured['note_sha256'], hashlib.sha256(raw).hexdigest())
            self.assertEqual(measured['support'], json.loads(result.stdout))
        else:
            with self.assertRaisesRegex(ValueError, 'Root journal reader declaration'):
                measure(self.stripped, 62)

    def test_readelf_finds_pt_note_and_section_in_actual_binary(self):
        headers = subprocess.check_output(['readelf', '-lW', str(self.stripped)], text=True, timeout=3)
        notes = subprocess.check_output(['readelf', '-nW', str(self.stripped)], text=True, timeout=3)
        self.assertIn('NOTE', headers)
        self.assertIn('.note.sbk.edge.root-readers', headers)
        self.assertIn('SBKEDGE', notes)
        window_section = '.note.sbk.edge.health-window'
        lineage_section = '.note.sbk.edge.lineage-checkpoint'
        if BINARY.name.endswith('-window-lab'):
            self.assertIn(window_section, headers)
            declaration = subprocess.check_output(['readelf', '-p', window_section, str(self.stripped)], text=True, timeout=3)
            self.assertIn('sbk.edge.native-health-window:1;sbk.edge.qemu.health-checkpoint:1', declaration)
        else:
            self.assertNotIn(window_section, headers)
        if BINARY.name.endswith(('-window-lab', '-dispatch-v2-lab')):
            self.assertIn(lineage_section, headers)
            declaration = subprocess.check_output(['readelf', '-p', lineage_section, str(self.stripped)], text=True, timeout=3)
            version = 3 if BINARY.name.endswith('-window-lab') else 2
            self.assertIn(f'sbk.edge.qemu.lineage-checkpoint:{version}', declaration)
        else:
            self.assertNotIn(lineage_section, headers)

    def test_generation_declaration_matches_the_owner_capability_after_strip(self):
        with self.stripped.open('rb') as file:
            fd = file.fileno()
            notes = _notes(lambda offset, count: os.pread(fd, count, offset), os.fstat(fd).st_size, 62, True)
        if 'limited' in BINARY.name:
            self.assertNotIn(INSTALL_NOTE_TYPE, notes)
        else:
            self.assertIn(INSTALL_NOTE_TYPE, notes)
            support = parse_install_support(notes[INSTALL_NOTE_TYPE])
            self.assertEqual(support['version'], 6)
            self.assertEqual([item['id'] for item in support['formats']], list(INSTALL_FORMATS))


if __name__ == '__main__': unittest.main()
