"""Runtime file boundaries, conflicts and private-umask readability."""
from pathlib import Path
import os
import sys
import tempfile
import unittest
import copy
import json

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/qemu'))
from ota_gateway_runtime import copy_file, package_file
from ota_gateway_image import APPLICATIONS, package
from ota_probe_package import sha


class RuntimeFiles(unittest.TestCase):
    def test_package_absolute_and_relative_links_never_resolve_in_host_root(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); raw = root / 'raw'; (raw / 'usr/lib').mkdir(parents=True); (raw / 'etc').mkdir()
            target = raw / 'etc/config.py'; target.write_bytes(b'package content')
            absolute = raw / 'usr/lib/absolute.py'; absolute.symlink_to('/etc/config.py')
            relative = raw / 'usr/lib/relative.py'; relative.symlink_to('../../etc/config.py')
            self.assertEqual(package_file(raw, absolute), target)
            self.assertEqual(package_file(raw, relative), target)
            escape = raw / 'escape'; escape.symlink_to('../outside')
            with self.assertRaises(ValueError): package_file(raw, escape)
            cycle = raw / 'cycle'; cycle.symlink_to('cycle')
            with self.assertRaises(ValueError): package_file(raw, cycle)

    def test_versioned_metadata_rejects_missing_runtime_duplicate_escape_and_tamper(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); stage = root / 'stage'; stage.mkdir(); (stage / 'bin').mkdir()
            sysroot = root / 'sysroot'; sysroot.mkdir()
            apps, closure = [], []
            for identity, relative in APPLICATIONS.items():
                source = stage / relative; source.write_bytes(identity.encode())
                entry = {'path': relative, 'bytes': source.stat().st_size, 'sha256': sha(source), 'id': identity}
                apps.append(entry); closure.append({'destination': relative, 'bytes': entry['bytes'], 'sha256': entry['sha256']})
            extra = stage / 'lab/helper.py'; extra.parent.mkdir(); extra.write_bytes(b'pass')
            record = {'destination': 'lab/helper.py', 'bytes': 4, 'sha256': sha(extra), 'mode': 0o644}
            metadata = {'format': 'sbk.edge.qemu-gateway-package', 'version': 2, 'lab_only': True,
                'runtime_sysroot': str(sysroot), 'stage': str(stage), 'applications': apps, 'closure': closure,
                'boot': {'format': 'sbk.edge.qemu.gateway-boot', 'version': 1, 'lab_only': True, 'files': [record]}}
            path = root / 'package.json'; path.write_text(json.dumps(metadata)); self.assertEqual(package(path, sysroot)['version'], 2)
            for mutate in (lambda value: value.pop('boot'), lambda value: value.update(version=True),
                           lambda value: value['boot']['files'].append(record),
                           lambda value: value['boot']['files'][0].update(destination='../outside')):
                invalid = copy.deepcopy(metadata); mutate(invalid); path.write_text(json.dumps(invalid))
                with self.assertRaises((ValueError, KeyError)): package(path, sysroot)
            path.write_text(json.dumps(metadata)); extra.write_bytes(b'evil')
            with self.assertRaises(ValueError): package(path, sysroot)

    def test_reject_escape_symlink_and_conflict_without_overwriting(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); source = root / 'input'; source.write_bytes(b'original')
            stage = root / 'stage'; stage.mkdir()
            for name in ('../escape', '/absolute'):
                with self.assertRaises(ValueError): copy_file(stage, source, name)
            linked = root / 'link'; linked.symlink_to(source)
            with self.assertRaises(ValueError): copy_file(stage, linked, 'lab/file')
            copy_file(stage, source, 'lab/file')
            source.write_bytes(b'changed')
            with self.assertRaises(ValueError): copy_file(stage, source, 'lab/file')
            self.assertEqual((stage / 'lab/file').read_bytes(), b'original')
            (stage / 'alias').symlink_to(root, target_is_directory=True)
            with self.assertRaises(ValueError): copy_file(stage, source, 'alias/new/file')
            self.assertFalse((root / 'new').exists())

    def test_deep_files_are_readable_under_private_umask(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); source = root / 'input'; source.write_bytes(b'lab fixture')
            stage = root / 'stage'; stage.mkdir()
            previous = os.umask(0o077)
            try: record = copy_file(stage, source, 'usr/lib/python3.12/package/module.py')
            finally: os.umask(previous)
            self.assertEqual(record['mode'], 0o644)
            for path in (stage / 'usr', stage / 'usr/lib', stage / 'usr/lib/python3.12', stage / 'usr/lib/python3.12/package'):
                self.assertEqual(path.stat().st_mode & 0o777, 0o755)


if __name__ == '__main__': unittest.main()
