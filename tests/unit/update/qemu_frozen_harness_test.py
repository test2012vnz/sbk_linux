"""Source isolation and private-file contracts only; no guest execution claim."""
import copy
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock
import zipfile

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT/'tools/qemu'))
import ota_frozen_harness as frozen
spec = importlib.util.spec_from_file_location('prepared_fallback_test', ROOT/'tools/qemu/run-ota-prepared-fallback.py')
executor = importlib.util.module_from_spec(spec); spec.loader.exec_module(executor)


class FrozenSources(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='sbk-frozen-test-')
        self.base = Path(self.temporary.name)
        self.repo, self.output = self.base/'repo', self.base/'output'
        self.repo.mkdir(); self.output.mkdir()
        (self.output/'inputs.json').write_text('{"prepared":true}\n')
        self.module = self.repo/'tools/qemu/value.py'; self.module.parent.mkdir(parents=True)
        self.module.write_text('VALUE = 42\n')
        self.consumer = self.module.with_name('consumer.py')
        self.consumer.write_text('import sys\nfrom pathlib import Path\nsys.path.insert(0,str(Path(__file__).parent))\nfrom value import VALUE\nprint(VALUE)\n')

    def tearDown(self): self.temporary.cleanup()

    def capture(self): return frozen.snapshot(self.output, self.repo, [self.module, self.consumer])

    def test_isolated_subprocess_uses_snapshot_after_worktree_and_pythonpath_change(self):
        seal = self.capture(); self.module.write_text('VALUE = 99\n')
        external = self.base/'external'; external.mkdir(); (external/'value.py').write_text('VALUE = 200\n')
        script = self.output/'source-tree/tools/qemu/consumer.py'
        result = subprocess.run([sys.executable, '-I', '-B', str(script)],
            env={**os.environ, 'PYTHONPATH': str(external)}, capture_output=True, timeout=10)
        self.assertEqual((result.returncode, result.stdout), (0, b'42\n'), result.stderr)
        self.assertEqual(frozen.verify(self.output), seal)
        self.assertFalse(list((self.output/'source-tree').rglob('__pycache__')))

    def test_existing_tree_and_symlink_are_never_replaced(self):
        self.capture(); marker = (self.output/'source-tree/.ready.json').read_bytes()
        with self.assertRaises(FileExistsError): frozen.publish(self.output)
        self.assertEqual((self.output/'source-tree/.ready.json').read_bytes(), marker)
        (self.output/'source-tree').rename(self.output/'kept')
        (self.output/'source-tree').symlink_to(self.output/'kept', target_is_directory=True)
        with self.assertRaises(FileExistsError): frozen.publish(self.output)
        self.assertEqual((self.output/'kept/.ready.json').read_bytes(), marker)
        with self.assertRaises(ValueError): frozen.verify(self.output)

    def test_tampered_source_input_archive_extra_file_or_link_is_rejected(self):
        self.capture(); tree = self.output/'source-tree'
        for mode in ('source', 'input', 'archive', 'extra', 'hardlink', 'symlink'):
            with self.subTest(mode=mode):
                file = tree/'tools/qemu/value.py'; original = file.read_bytes()
                inputs = (self.output/'inputs.json').read_bytes()
                archive = (self.output/'source-overlay.zip').read_bytes()
                extra = tree/'shadow.py'; alias = self.output/'alias'
                try:
                    if mode == 'source': file.chmod(0o600); file.write_text('VALUE=3\n')
                    if mode == 'input': (self.output/'inputs.json').write_text('{}\n')
                    if mode == 'archive': (self.output/'source-overlay.zip').write_bytes(archive+b'trailing')
                    if mode == 'extra': extra.write_text('VALUE=200\n')
                    if mode == 'hardlink': os.link(file, alias)
                    if mode == 'symlink': file.rename(alias); file.symlink_to(alias)
                    with self.assertRaises((ValueError, OSError)): frozen.verify(self.output)
                finally:
                    if mode == 'symlink': file.unlink(); alias.rename(file)
                    if mode == 'hardlink': alias.unlink()
                    if extra.exists(): extra.unlink()
                    file.chmod(0o600); file.write_bytes(original); file.chmod(0o400)
                    (self.output/'inputs.json').write_bytes(inputs)
                    (self.output/'source-overlay.zip').write_bytes(archive)

    def test_manifest_rejects_escape_duplicate_reserved_collision_and_boolean_metadata(self):
        for name in ('../escape', '/absolute', 'a//b', 'a/./b', 'a\\b', 'C:/drive', frozen.READY, frozen.MANIFEST):
            with self.subTest(name=name), self.assertRaises(ValueError): frozen.parse_manifest(('a'*64+'  '+name+'\n').encode())
        for raw in (b'a'*64+b'  x\n'+b'b'*64+b'  x\n', b'a'*64+b'  x\n'+b'b'*64+b'  x/y\n'):
            with self.assertRaises(ValueError): frozen.parse_manifest(raw)
        self.capture(); ready = self.output/'source-tree/.ready.json'
        value = json.loads(ready.read_text()); value['version'] = True; ready.write_text(json.dumps(value))
        with self.assertRaises(ValueError): frozen.verify(self.output)

    def test_duplicate_ready_field_and_unlisted_directory_fail(self):
        self.capture(); ready = self.output/'source-tree/.ready.json'; original = ready.read_bytes()
        ready.write_bytes(b'{"version":1,'+original[1:])
        with self.assertRaises(ValueError): frozen.verify(self.output)
        ready.write_bytes(original); (self.output/'source-tree/unlisted').mkdir()
        with self.assertRaises(ValueError): frozen.verify(self.output)

    def test_invalid_zip_hash_or_link_cleans_fresh_partial_tree(self):
        paths = {str(self.module.relative_to(self.repo)): b'VALUE=42\n'}
        manifest = ''.join(frozen.digest(raw)+'  '+name+'\n' for name, raw in paths.items()).encode()
        (self.output/'sources.sha256').write_bytes(manifest)
        for mode in ('hash', 'symlink', 'duplicate'):
            with self.subTest(mode=mode):
                archive = self.output/'source-overlay.zip'
                with zipfile.ZipFile(archive, 'w') as stream:
                    stream.writestr(frozen.MANIFEST, manifest)
                    name = next(iter(paths))
                    if mode == 'symlink':
                        entry = zipfile.ZipInfo(name); entry.create_system = 3; entry.external_attr = 0o120777 << 16
                        stream.writestr(entry, b'target')
                    elif mode == 'duplicate':
                        stream.writestr(name, paths[name]); stream.writestr(name, paths[name])
                    else: stream.writestr(name, b'wrong')
                with self.assertRaises(ValueError): frozen.publish(self.output)
                self.assertFalse((self.output/'source-tree').exists())

    def test_caps_and_source_alias_fail_before_execution(self):
        with patch.object(frozen, 'MAX_FILES', 1):
            with self.assertRaises(ValueError): self.capture()
        self.assertFalse((self.output/'source-tree').exists())
        with patch.object(frozen, 'MAX_TOTAL_BYTES', 1):
            with self.assertRaises(ValueError): self.capture()
        alias = self.repo/'alias.py'; alias.symlink_to(self.module)
        with self.assertRaises(ValueError): frozen.snapshot(self.output, self.repo, [alias])


class PreparedFiles(unittest.TestCase):
    def test_private_files_and_topology_are_checked_before_any_hash_or_guest(self):
        with tempfile.TemporaryDirectory(prefix='sbk-prepared-test-') as temporary:
            output = Path(temporary)
            sizes = dict.fromkeys(('boot', 'A', 'B', 'journal', 'payload'), 3)
            rows = []
            for name in sizes:
                file = output/(name+'.ext4'); file.write_bytes(b'abc')
                rows.append(dict(name=name, file=str(file), readonly=name not in ('A', 'B', 'journal'), initial_sha256=frozen.digest(b'abc')))
            qemu = output/'host/usr/bin/qemu-system-aarch64'; qemu.parent.mkdir(parents=True); qemu.write_bytes(b'not executed')
            firmware = output/'firmware.bin'; firmware.write_bytes(b'firmware')
            nor = output/'envstore.img'
            with nor.open('xb') as stream: stream.truncate(64*1024**2)
            prepared = dict(disks=rows, qemu=str(qemu), firmware=str(firmware), firmware_sha256=frozen.digest(b'firmware'), envstore=str(nor))
            with patch.object(executor, 'DISK_BYTES', sizes):
                self.assertEqual(executor.validate_prepared(output, prepared, frozen.hash_regular)[0], output/'host')
                for mode in ('host-device', 'order', 'readonly', 'comma', 'NOR-link'):
                    value = copy.deepcopy(prepared); hasher = Mock(side_effect=frozen.hash_regular)
                    if mode == 'host-device': value['disks'][0]['file'] = '/dev/null'
                    if mode == 'order': value['disks'].reverse()
                    if mode == 'readonly': value['disks'][0]['readonly'] = False
                    if mode == 'comma':
                        file = output/'boot,cache=none'; file.write_bytes(b'abc'); value['disks'][0]['file'] = str(file)
                    if mode == 'NOR-link':
                        alias = output/'alias.img'; alias.symlink_to(nor); value['envstore'] = str(alias)
                    with self.subTest(mode=mode), self.assertRaises(ValueError): executor.validate_prepared(output, value, hasher)
                    hasher.assert_not_called()


if __name__ == '__main__': unittest.main()
