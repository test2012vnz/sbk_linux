"""Binary boundary tests for offline Root reader measurement; never execute input."""
import copy
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/qemu'))
import ota_root_readers as readers


def support():
    ranges = ((1, 1), (2, 4), (2, 4), (1, 2), (1, 1), (1, 2))
    return {'format': 'sbk.edge.qemu.root-journal-support', 'version': 1,
            'family': 'sbk.edge.qemu.nor-journal', 'formats': [
                {'id': name, 'read': {'min': low, 'max': high}, 'write': {'min': low, 'max': high}}
                for name, (low, high) in zip(readers.FORMATS, ranges)]}


def note(raw=None, name=readers.NOTE_OWNER, kind=readers.NOTE_TYPE):
    if raw is None:
        raw = json.dumps(support()).encode()
    return struct.pack('<III', len(name), len(raw), kind) + name + b'\0' * (-len(name) % 4) + raw + b'\0' * (-len(raw) % 4)


def elf(segment=None, machine=183):
    if segment is None:
        segment = note()
    result = bytearray(120)
    result[:7] = b'\x7fELF\x02\x01\x01'
    struct.pack_into('<HHI', result, 16, 3, machine, 1)
    struct.pack_into('<Q', result, 32, 64)
    struct.pack_into('<HHH', result, 52, 64, 56, 1)
    struct.pack_into('<IIQQQQQQ', result, 64, 4, 0, 120, 0, 0, len(segment), len(segment), 4)
    return result + segment


class Declaration(unittest.TestCase):
    def test_format_ids_order_disabled_write_and_exact_set(self):
        value = support(); value['formats'].reverse(); value['formats'][0]['write'] = None
        self.assertEqual(readers.parse_support(json.dumps(value).encode()), value)
        for mutation in (lambda x: x['formats'].pop(), lambda x: x['formats'].append(copy.deepcopy(x['formats'][0])),
                         lambda x: x['formats'][0].update(id='unknown'), lambda x: x.update(extra=True),
                         lambda x: x['formats'][0].pop('write'), lambda x: x.update(version=True),
                         lambda x: x.update(version=1.0), lambda x: x['formats'][0]['read'].update(min=0),
                         lambda x: x['formats'][0]['read'].update(max=65536),
                         lambda x: x['formats'][0]['write'].update(max=2)):
            invalid = support(); mutation(invalid)
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                readers.parse_support(json.dumps(invalid).encode())

    def test_duplicates_escaped_keys_trailing_nul_bom_limits_and_malformed_json(self):
        raw = json.dumps(support()).encode()
        invalid = (b'{"version":1,' + raw[1:], b'{"vers\\u0069on":1,' + raw[1:], raw + b'\0ignored',
                   raw + b'{}', b'\xef\xbb\xbf' + raw, raw[:80], b'[]', b'null', b'NaN',
                   b' ' * 4097, b'[' * 1500 + b']' * 1500)
        for value in invalid:
            with self.subTest(value=value[:60]), self.assertRaises(ValueError):
                readers.parse_support(value)


class ElfBoundary(unittest.TestCase):
    def test_arm_native_padding_unknown_notes_and_input_immutability(self):
        for machine in (62, 183):
            raw = json.dumps(support()).encode()
            value = elf(note(b'123', b'GNU', 3) + note(raw), machine)
            original = bytes(value)
            self.assertEqual(readers.note_from_bytes(value, machine), raw)
            self.assertEqual(bytes(value), original)

    def test_all_truncation_boundaries_fail_closed(self):
        value = elf()
        for size in range(len(value)):
            with self.subTest(size=size), self.assertRaises(ValueError):
                readers.note_from_bytes(value[:size])

    def test_absent_duplicate_bad_owner_type_and_invalid_payload(self):
        for segment in (note(name=b'OTHER'), note(kind=readers.NOTE_TYPE + 1), note(name=b'SBKEDGE'),
                        note() + note(), note(b'{}'), note(b''), note(b' ' * 4097)):
            with self.subTest(segment=segment[:24]), self.assertRaises(ValueError):
                readers.note_from_bytes(elf(segment))

    def test_header_abi_machine_offsets_counts_and_overflow(self):
        for offset, fmt, value in ((0, '<B', 0), (4, '<B', 1), (5, '<B', 2), (6, '<B', 2),
                                   (16, '<H', 1), (18, '<H', 243), (20, '<I', 2), (52, '<H', 63),
                                   (54, '<H', 55), (56, '<H', 0), (56, '<H', 129),
                                   (32, '<Q', 0), (32, '<Q', 65), (32, '<Q', 2**64 - 1),
                                   (72, '<Q', 121), (72, '<Q', 2**64 - 1), (96, '<Q', 2**64 - 1),
                                   (120, '<I', 2**32 - 1), (124, '<I', 2**32 - 1)):
            data = elf(); struct.pack_into(fmt, data, offset, value)
            with self.subTest(offset=offset, value=value), self.assertRaises(ValueError):
                readers.note_from_bytes(data)
        with self.assertRaises(ValueError):
            readers.note_from_bytes(elf(machine=62), 183)

    def test_duplicate_segments_and_aggregate_note_budget(self):
        for first, second in ((note(), note()), (note(b'\0' * (65536 - 12), b'', 0), note())):
            data = elf(first + second)
            data[120:120] = b'\0' * 56
            struct.pack_into('<H', data, 56, 2)
            struct.pack_into('<Q', data, 72, 176)
            struct.pack_into('<Q', data, 96, len(first))
            data[120:176] = data[64:120]
            struct.pack_into('<Q', data, 128, 176 + len(first))
            struct.pack_into('<Q', data, 152, len(second))
            with self.assertRaises(ValueError):
                readers.note_from_bytes(data)


class FileMeasurement(unittest.TestCase):
    def test_b8_preflight_requires_exact_single_note_and_preserves_metadata_shape(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'input'
            companion = note(readers.B8_NOTE, kind=readers.B8_NOTE_TYPE)
            path.write_bytes(elf(note() + companion))
            path.chmod(0o755)
            self.assertEqual(readers.measure(path, require_b8=True), readers.measure(path))
            for invalid in (b'', companion + companion,
                            note(b'sbk.config.branch-abandonment:2', kind=readers.B8_NOTE_TYPE)):
                path.write_bytes(elf(note() + invalid))
                with self.assertRaises(ValueError):
                    readers.measure(path, require_b8=True)

    def test_install_note_has_separate_schema_and_same_whole_elf_binding(self):
        extension = {'format': 'sbk.edge.qemu.install-journal-support', 'version': 6,
                     'family': 'sbk.edge.qemu.nor-journal', 'formats': [
                         {'id': name, 'read': {'min': 1, 'max': 1}, 'write': {'min': 1, 'max': 1}}
                         for name in readers.INSTALL_FORMATS]}
        raw = json.dumps(extension).encode()
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'input'
            path.write_bytes(elf())
            path.chmod(0o755)
            self.assertIsNone(readers.measure(path, include_install=True)['install'])
            companion = note(raw, kind=readers.INSTALL_NOTE_TYPE)
            path.write_bytes(elf(note() + companion))
            measured = readers.measure(path, include_install=True)
            self.assertEqual(measured['artifact'], readers.measure(path))
            self.assertEqual(measured['artifact']['helper']['sha256'], readers.hashlib.sha256(path.read_bytes()).hexdigest())
            self.assertEqual(measured['install']['note_sha256'], readers.hashlib.sha256(raw).hexdigest())
            self.assertEqual(measured['install']['support'], extension)
            self.assertEqual(readers.note_from_bytes(path.read_bytes()), json.dumps(support()).encode())
            for bad in (companion + companion, note(b'{}', kind=readers.INSTALL_NOTE_TYPE),
                        note(json.dumps(support()).encode(), kind=readers.INSTALL_NOTE_TYPE)):
                with self.subTest(bad=bad[:24]):
                    path.write_bytes(elf(note() + bad))
                    self.assertEqual(readers.measure(path)['support'], support())
                    with self.assertRaises(ValueError):
                        readers.measure(path, include_install=True)

    def test_model_note_is_readable_but_cannot_claim_guarded_formats(self):
        entries = [{'id': name, 'read': {'min': 1, 'max': 1}, 'write': None}
                   for name in readers.INSTALL_MODEL_FORMATS]
        extension = {'format': 'sbk.edge.qemu.install-journal-support', 'version': 1,
                     'family': 'sbk.edge.qemu.nor-journal', 'formats': entries}
        raw = json.dumps(extension).encode()
        self.assertEqual(readers.parse_install_support(raw), extension)
        extension['version'] = 2
        with self.assertRaises(ValueError):
            readers.parse_install_support(json.dumps(extension).encode())
        extension['formats'] += [{'id': name, 'read': {'min': 1, 'max': 1}, 'write': None}
                                 for name in readers.GUARDED_INSTALL_FORMATS[2:]]
        self.assertEqual(readers.parse_install_support(json.dumps(extension).encode()), extension)
        extension['version'] = 3
        with self.assertRaises(ValueError):
            readers.parse_install_support(json.dumps(extension).encode())
        extension['formats'] += [{'id': name, 'read': {'min': 1, 'max': 1}, 'write': None}
                                 for name in readers.ACTIVATION_INSTALL_FORMATS[4:]]
        self.assertEqual(readers.parse_install_support(json.dumps(extension).encode()), extension)
        extension['version'] = 4
        with self.assertRaises(ValueError):
            readers.parse_install_support(json.dumps(extension).encode())
        extension['formats'].append({'id': readers.INSTALL_FORMATS[6], 'read': {'min': 1, 'max': 1}, 'write': None})
        self.assertEqual(readers.parse_install_support(json.dumps(extension).encode()), extension)
        extension['version'] = 5
        with self.assertRaises(ValueError):
            readers.parse_install_support(json.dumps(extension).encode())
        extension['formats'].append({'id': readers.INSTALL_FORMATS[7], 'read': {'min': 1, 'max': 1}, 'write': None})
        self.assertEqual(readers.parse_install_support(json.dumps(extension).encode()), extension)
        extension['version'] = 6
        with self.assertRaises(ValueError):
            readers.parse_install_support(json.dumps(extension).encode())
        extension['formats'].append({'id': readers.INSTALL_FORMATS[8], 'read': {'min': 1, 'max': 1}, 'write': None})
        self.assertEqual(readers.parse_install_support(json.dumps(extension).encode()), extension)
        extension['version'] = 1
        with self.assertRaises(ValueError):
            readers.parse_install_support(json.dumps(extension).encode())

    def test_fallback_note_cannot_hide_a_missing_or_duplicate_reader(self):
        def support():
            return {'format': 'sbk.edge.qemu.install-journal-support', 'version': 6,
                    'family': 'sbk.edge.qemu.nor-journal', 'formats': [
                        {'id': name, 'read': {'min': 1, 'max': 1}, 'write': {'min': 1, 'max': 1}}
                        for name in readers.INSTALL_FORMATS]}
        for kind in ('missing', 'duplicate', 'unknown'):
            value = support()
            if kind == 'missing': value['formats'].pop()
            elif kind == 'duplicate': value['formats'][-1] = value['formats'][0]
            else: value['formats'][-1]['id'] = 'sbk.edge.qemu.unknown'
            with self.subTest(kind=kind), self.assertRaises(ValueError):
                readers.parse_install_support(json.dumps(value).encode())

    def test_same_file_note_and_hash_are_bound_without_executing_the_file(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / 'fake-elf'; path.write_bytes(elf()); path.chmod(0o755)
            before = path.read_bytes()
            measured = readers.measure(path)
            self.assertEqual(measured['helper']['sha256'], readers.hashlib.sha256(before).hexdigest())
            self.assertEqual(measured['support'], support())
            self.assertEqual(measured['helper']['path'], readers.HELPER)
            self.assertEqual(path.read_bytes(), before)
            self.assertEqual(measured['note_sha256'], readers.hashlib.sha256(readers.note_from_bytes(before)).hexdigest())

    def test_non_regular_linked_writable_and_oversized_files_are_denied(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary); path = root / 'input'; path.write_bytes(elf()); path.chmod(0o755)
            link = root / 'link'; link.symlink_to(path)
            with self.assertRaises((ValueError, OSError)): readers.measure(link)
            hard = root / 'hard'; os.link(path, hard)
            with self.assertRaises(ValueError): readers.measure(path)
            hard.unlink(); path.chmod(0o777)
            with self.assertRaises(ValueError): readers.measure(path)
            path.chmod(0o644)
            with self.assertRaises(ValueError): readers.measure(path)
            path.chmod(0o755)
            with path.open('r+b') as stream: stream.truncate(readers.MAX_ELF + 1)
            with self.assertRaises(ValueError): readers.measure(path)
            fifo = root / 'fifo'; os.mkfifo(fifo)
            with self.assertRaises(ValueError): readers.measure(fifo)
            with self.assertRaises(ValueError): readers.measure(root)

    def test_mutation_and_path_replacement_during_measurement_are_detected(self):
        for replace in (False, True):
            with self.subTest(replace=replace), tempfile.TemporaryDirectory() as temporary:
                path = Path(temporary) / 'input'; path.write_bytes(elf()); path.chmod(0o755)
                original = os.pread
                calls = 0

                def changing(fd, size, offset):
                    nonlocal calls
                    result = original(fd, size, offset); calls += 1
                    if calls == 3:
                        if replace:
                            replacement = path.with_suffix('.next'); replacement.write_bytes(path.read_bytes())
                            replacement.chmod(0o755); replacement.replace(path)
                        else:
                            with path.open('ab') as stream: stream.write(b'changed')
                    return result

                with patch.object(readers.os, 'pread', side_effect=changing), self.assertRaises(ValueError):
                    readers.measure(path)


if __name__ == '__main__': unittest.main()
