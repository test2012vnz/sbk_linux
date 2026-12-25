"""Actual R/W build declarations; no boot/device/state effects on the host."""
from pathlib import Path
import copy
import json
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

BINARIES = [Path(value) for value in sys.argv[1:5]]
del sys.argv[1:5]
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/qemu'))
from ota_root_readers import INSTALL_NOTE_TYPE, NOTE_TYPE, _notes, parse_install_support


def notes(path):
    machine = {'x86_64': 62, 'aarch64': 183}[platform.machine()]
    with path.open('rb') as stream:
        fd = stream.fileno()
        return _notes(lambda at, count: os.pread(fd, count, at), os.fstat(fd).st_size, machine, True)


class ActivationVariants(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        assert len(BINARIES) == 4
        cls.temporary = tempfile.TemporaryDirectory(prefix='sbk-activation-variants-')
        cls.root = Path(cls.temporary.name); cls.root.chmod(0o755)
        cls.stripped = []
        for index, binary in enumerate(BINARIES):
            path = cls.root / str(index); shutil.copyfile(binary, path); path.chmod(0o755)
            subprocess.run(['strip', '--strip-all', str(path)], check=True, timeout=10)
            cls.stripped.append(path)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_default_protocol_matches_both_actual_notes_before_and_after_strip_without_root(self):
        credentials = {'user': 65534, 'group': 65534, 'extra_groups': ()} if os.geteuid() == 0 else {}
        for offset, protocol in [(0, 1), (2, 2)]:
            for paths in (BINARIES, self.stripped):
                with self.subTest(protocol=protocol, stripped=paths is self.stripped):
                    trial, owner = paths[offset:offset+2]
                    result = subprocess.run([str(trial), '--activation-support'], capture_output=True, timeout=3, **credentials)
                    self.assertEqual(result.returncode, 0, result.stderr); self.assertEqual(result.stderr, b'')
                    value = json.loads(result.stdout)
                    self.assertEqual(set(value), {'format', 'version', 'protocol', 'lab_only', 'install_journal'})
                    self.assertEqual((value['format'], value['version'], value['protocol'], value['lab_only']),
                                     ('sbk.edge.qemu.activation-writer', 1, protocol, True))
                    trial_notes, owner_notes = notes(trial), notes(owner)
                    self.assertEqual(trial_notes[INSTALL_NOTE_TYPE], owner_notes[INSTALL_NOTE_TYPE])
                    self.assertEqual(value['install_journal'], parse_install_support(trial_notes[INSTALL_NOTE_TYPE]))
                    intent = next(item for item in value['install_journal']['formats'] if item['id'].endswith('activation-intent'))
                    self.assertEqual(intent['read'], {'min': 1, 'max': 2})
                    self.assertEqual(intent['write'], {'min': 1, 'max': protocol})
                    self.assertEqual(trial_notes, notes(BINARIES[offset]))
                    self.assertEqual(owner_notes, notes(BINARIES[offset+1]))

    def test_install_reader_declaration_changes_activation_write_range_between_r_and_w(self):
        before, after = notes(BINARIES[1]), notes(BINARIES[3])
        self.assertEqual(before[NOTE_TYPE], after[NOTE_TYPE])
        expected = copy.deepcopy(parse_install_support(before[INSTALL_NOTE_TYPE]))
        for item in expected['formats']:
            if item['id'].endswith('activation-intent'):
                item['write']['max'] = 2
        self.assertEqual(parse_install_support(after[INSTALL_NOTE_TYPE]), expected)

    def test_only_w_health_owner_advertises_profile3_before_and_after_strip(self):
        for paths in (BINARIES, self.stripped):
            for index, binary in enumerate(paths):
                headers = subprocess.check_output(['readelf', '-lW', str(binary)], text=True, timeout=3)
                for section, capability in (
                    ('.note.sbk.edge.dispatch-capacity', 'sbk.edge.qemu.dispatch-capacity:1'),
                    ('.note.sbk.edge.fixed-health', 'sbk.edge.qemu.fixed-health:3'),
                    ('.note.sbk.edge.lineage-checkpoint', 'sbk.edge.qemu.lineage-checkpoint:2'),
                ):
                    with self.subTest(binary=binary, section=section):
                        if index == 3:
                            self.assertIn(section, headers)
                            value = subprocess.check_output(['readelf', '-p', section, str(binary)], text=True, timeout=3)
                            self.assertIn(capability, value)
                        else:
                            self.assertNotIn(section, headers)

    def test_readonly_query_cannot_be_mixed_with_an_effect_role_or_protocol_override(self):
        for binary in [BINARIES[0], BINARIES[2], self.stripped[0], self.stripped[2]]:
            for arguments in [[], ['--activate-generation'], ['--inspect-generation'],
                              ['--config-branch-write', '/etc/sbk-root-branch-writer.json'],
                              ['--release-config-fallback', '/etc/sbk-root-fallback-release.json'],
                              ['--inspect-config-retention', '/etc/sbk-root-config-retention.json'],
                              ['--prepare-config-checkpoint', '/etc/sbk-root-config-retention.json'],
                              ['--publish-config-checkpoint', '/etc/sbk-root-config-retention.json'],
                              ['--reclaim-config-checkpoint', '/etc/sbk-root-config-retention.json'],
                              ['--activation-support', '--publish-config-checkpoint'],
                              ['--activate-config-generation', '/etc/sbk-root-config-activation.json'],
                              ['--recover-config-generation', '/etc/sbk-root-config-recovery.json'],
                              ['--activation-support', '--activate-generation'], ['--activation-support', '--activation-support'],
                              ['--activation-support', '--protocol=2'], ['--activation-support=/tmp/foreign.json']]:
                with self.subTest(binary=binary, arguments=arguments):
                    result = subprocess.run([str(binary), *arguments], capture_output=True, timeout=3)
                    self.assertNotEqual(result.returncode, 0); self.assertEqual(result.stdout, b'')
                    self.assertIn(b'RAUC installed trial LAB:', result.stderr)


if __name__ == '__main__':
    unittest.main()
