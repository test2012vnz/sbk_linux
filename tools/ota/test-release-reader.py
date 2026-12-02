#!/usr/bin/env python3
"""Focused host tests for the real signed bundle reader; lab files only."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('release_reader', HERE / 'verify-release-bundle.py')
reader = importlib.util.module_from_spec(spec); spec.loader.exec_module(reader)


class ReaderTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lab = ARGS.lab.resolve(strict=True)
        cls.output = ARGS.output.resolve()
        if Path('/var/tmp') not in cls.output.parents:
            raise ValueError('test output must be a new private /var/tmp directory')
        cls.output.mkdir(mode=0o700)
        cls.reader_json = ARGS.reader_json.resolve(strict=True)
        cls.probe = ARGS.probe.resolve(strict=True)
        cls.tool = json.loads(ARGS.tool_json.read_text())
        cls.environment = dict(os.environ); cls.environment.update(cls.tool['environment'])
        cls.compatible = 'sbk.edge.qemu.ab-model'
        cls.results = []
        # Build three signed negative fixtures without bypassing CA/time/format.
        for name in ('oversized', 'bad-json', 'wrong-version'):
            target = cls.output / (name + '-content')
            target.mkdir(mode=0o700)
            shutil.copyfile(cls.lab / 'valid-extracted' / 'rootfs.img', target / 'rootfs.img')
            product = (cls.lab / 'valid-extracted' / 'sbk-release.json').read_bytes()
            if name == 'oversized':
                product += b' ' * reader.MANIFEST_LIMIT
            elif name == 'bad-json':
                product = b'{"format":"wrong"}'
            (target / 'sbk-release.json').write_bytes(product)
            text = '[update]\ncompatible=' + cls.compatible + '\nversion=' + ('0.3.0' if name == 'wrong-version' else '0.2.0') + '\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.img\n[meta.sbk-edge]\nrelease-manifest-sha256=' + hashlib.sha256(product).hexdigest() + '\n'
            (target / 'manifest.raucm').write_text(text)
            with (cls.output / (name + '-create.log')).open('wb') as log:
                subprocess.run([cls.tool['tool'], '--conf=' + str(cls.lab / 'system.conf'), 'bundle',
                                '--cert=' + str(cls.lab / 'signer.pem'), '--key=' + str(cls.lab / 'signer.key'),
                                str(target), str(cls.output / (name + '.raucb'))], env=cls.environment,
                               stdout=log, stderr=subprocess.STDOUT, timeout=15, check=True)
            os.chmod(cls.output / (name + '.raucb'), 0o600)

    def verify(self, bundle='valid.raucb', key='trusted.pem', **kwargs):
        return reader.verify(self.reader_json, self.probe, '/usr/bin/unsquashfs',
                             self.lab / bundle, self.lab / key, self.compatible, **kwargs)

    def reject(self, bundle, reason, key='trusted.pem'):
        with self.assertRaisesRegex(reader.Rejected, '^' + reason + '$'):
            self.verify(bundle, key)

    def test_valid_full_payload(self):
        result = self.verify()
        self.assertFalse(result['install_authority'])
        self.assertEqual(result['bundle_sha256'], reader.sha_path(self.lab / 'valid.raucb'))
        self.assertEqual(result['product']['release_id'], 'sbk-edge-linux.fixture-r2')

    def test_wrong_ca(self): self.reject('valid.raucb', 'child_exit_12', 'untrusted.pem')
    def test_bad_signature(self): self.reject('bad-signature.raucb', 'child_exit_12')
    def test_bad_payload(self): self.reject('bad-payload.raucb', 'child_exit_13')
    def test_unsigned(self): self.reject('no-signature.raucb', 'child_exit_12')
    def test_wrong_eku(self): self.reject('wrong-purpose.raucb', 'child_exit_12')
    def test_expired(self): self.reject('short-lived.raucb', 'child_exit_12')
    def test_plain(self): self.reject('plain-format.raucb', 'child_exit_12')
    def test_wrong_product_hash(self): self.reject('wrong-product-hash.raucb', 'product_hash_mismatch')
    def test_wrong_platform(self): self.reject('wrong-compatible.raucb', 'platform_mismatch')
    def test_oversized_manifest(self): self.reject(str(self.output / 'oversized.raucb'), 'child_output_limit')
    def test_invalid_product(self): self.reject(str(self.output / 'bad-json.raucb'), 'child_exit_3')
    def test_version_mismatch(self): self.reject(str(self.output / 'wrong-version.raucb'), 'product_metadata_mismatch')

    def test_writer_still_open(self):
        descriptor = os.open(self.lab / 'valid.raucb', os.O_WRONLY)
        try: self.reject('valid.raucb', 'child_exit_13')
        finally: os.close(descriptor)

    def private_input(self, name, make):
        path = self.output / name; make(path)
        with self.assertRaises((reader.Rejected, OSError)):
            self.verify(str(path))

    def test_fifo(self): self.private_input('pipe', lambda p: os.mkfifo(p, 0o600))
    def test_symlink(self): self.private_input('link', lambda p: p.symlink_to(self.lab / 'valid.raucb'))
    def test_directory(self): self.private_input('directory', lambda p: p.mkdir())
    def test_empty(self): self.private_input('empty', lambda p: p.touch(mode=0o600))

    def test_oversized_bundle(self):
        def make(path):
            with path.open('wb') as stream: stream.truncate(reader.BUNDLE_LIMIT + 1)
            path.chmod(0o600)
        self.private_input('too-large', make)

    def test_group_permissions(self):
        def make(path): shutil.copyfile(self.lab / 'valid.raucb', path); path.chmod(0o640)
        self.private_input('group-readable', make)

    def test_hardlink(self):
        first = self.output / 'hardlink-original'
        shutil.copyfile(self.lab / 'valid.raucb', first); first.chmod(0o600)
        self.private_input('hardlink-alias', lambda p: os.link(first, p))

    def test_keyring_symlink(self):
        path = self.output / 'key-symlink'; path.symlink_to(self.lab / 'trusted.pem')
        with self.assertRaises(OSError): self.verify(key=str(path))

    def test_path_replaced_after_open(self):
        path = self.output / 'replaced.raucb'
        shutil.copyfile(self.lab / 'valid.raucb', path); path.chmod(0o600)
        original = reader.bounded_run; called = False
        def replacement(*args, **kwargs):
            nonlocal called
            if not called:
                called = True
                path.rename(self.output / 'original-pinned.raucb')
                shutil.copyfile(self.lab / 'bad-payload.raucb', path); path.chmod(0o600)
            return original(*args, **kwargs)
        with patch.object(reader, 'bounded_run', replacement): self.reject(str(path), 'input_changed')

    def test_input_mutated_during_metadata_read(self):
        path = self.output / 'mutated.raucb'
        shutil.copyfile(self.lab / 'valid.raucb', path); path.chmod(0o600)
        original = reader.bounded_run
        def mutate(args, *rest, **kwargs):
            result = original(args, *rest, **kwargs)
            if str(args[0]) == '/usr/bin/unsquashfs':
                with path.open('r+b') as stream: stream.seek(12345); stream.write(b'changed!')
            return result
        with patch.object(reader, 'bounded_run', mutate): self.reject(str(path), 'input_changed')

    def run_child(self, code, timeout=2, maximum=1024):
        return reader.bounded_run([sys.executable, '-c', code], {'PATH': '/usr/bin:/bin'}, time.monotonic() + timeout, maximum)

    def test_stdout_limit(self):
        with self.assertRaisesRegex(reader.Rejected, '^child_output_limit$'): self.run_child('import os; os.write(1,b"x"*65536)')

    def test_stderr_limit(self):
        with self.assertRaisesRegex(reader.Rejected, '^child_output_limit$'): self.run_child('import os; os.write(2,b"x"*65536)')

    def test_deadline(self):
        with self.assertRaisesRegex(reader.Rejected, '^deadline$'): self.run_child('import time; time.sleep(10)', timeout=0.1)

    def test_deadline_after_pipes_closed(self):
        with self.assertRaisesRegex(reader.Rejected, '^deadline$'):
            self.run_child('import os,time; os.close(1); os.close(2); time.sleep(10)', timeout=0.1)

    def test_kills_descendant_group(self):
        original = subprocess.Popen; children = []
        def remember(*args, **kwargs):
            child = original(*args, **kwargs); children.append(child.pid); return child
        with patch.object(reader.subprocess, 'Popen', remember):
            with self.assertRaisesRegex(reader.Rejected, '^deadline$'):
                self.run_child('import subprocess,time; subprocess.Popen(["/bin/sleep","30"]); time.sleep(30)', timeout=0.15)
        self.assertEqual(len(children), 1)
        for entry in Path('/proc').iterdir():
            if not entry.name.isdigit(): continue
            try: values = (entry / 'stat').read_text().rsplit(')', 1)[1].split()
            except (FileNotFoundError, ProcessLookupError): continue
            self.assertFalse(int(values[2]) == children[0] and values[0] != 'Z', 'live descendant left after timeout')

    def test_rejections_close_descriptors(self):
        before = len(list(Path('/proc/self/fd').iterdir()))
        for _ in range(4): self.reject('bad-payload.raucb', 'child_exit_13')
        self.assertEqual(len(list(Path('/proc/self/fd').iterdir())), before)

    def test_zero_deadline(self):
        with self.assertRaisesRegex(reader.Rejected, '^reader_policy$'): self.verify(timeout=0)

    def test_nonzero_exit(self):
        with self.assertRaisesRegex(reader.Rejected, '^child_exit_49$'): self.run_child('raise SystemExit(49)')

    def test_child_nnp(self):
        output = self.run_child('print(next(x.strip() for x in open("/proc/self/status") if x.startswith("NoNewPrivs:")))')
        self.assertEqual(output.strip(), b'NoNewPrivs:\t1')

    def test_duplicate_child_json(self):
        with self.assertRaisesRegex(reader.Rejected, '^duplicate_child_json$'): reader.unique_json(b'{"a":1,"a":2}')

    def test_reader_provenance(self):
        data = json.loads(self.reader_json.read_text()); data['reader_sha256'] = '0' * 64
        path = self.output / 'bad-reader.json'; path.write_text(json.dumps(data))
        with self.assertRaisesRegex(reader.Rejected, '^reader_provenance$'):
            reader.verify(path, self.probe, '/usr/bin/unsquashfs', self.lab / 'valid.raucb', self.lab / 'trusted.pem', self.compatible)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('lab', 'reader-json', 'probe', 'tool-json', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    ARGS = parser.parse_args()
    unittest.main(argv=[sys.argv[0]], verbosity=2)
