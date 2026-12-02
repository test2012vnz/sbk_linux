"""File bounds and U-Boot script envelope before the actual QEMU boot gate."""
import importlib.util
import copy
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

SOURCE = Path(__file__).resolve().parents[3] / 'tools/qemu/ota_uboot_lab.py'
spec = importlib.util.spec_from_file_location('uboot_lab', SOURCE)
lab = importlib.util.module_from_spec(spec); spec.loader.exec_module(lab)


class BootImageTest(unittest.TestCase):
    def test_paired_kernel_script_loads_from_selected_rootfs_and_keeps_legacy_default(self):
        paired = lab.boot_script(paired_kernel=True)
        self.assertIn('setenv sbk_kernel_device 1:0', paired); self.assertIn('setenv sbk_kernel_device 2:0', paired)
        self.assertIn('load virtio ${sbk_kernel_device} ${kernel_addr_r} /boot/Image', paired)
        self.assertNotIn('load virtio 0:0 ${kernel_addr_r} /Image', paired)
        self.assertIn('load virtio 0:0 ${kernel_addr_r} /Image', lab.boot_script())
        self.assertIn('SBK_BOOT_KERNEL', paired)
        self.assertIn('for slot in ${BOOT_ORDER}; do\n  setenv sbk_selected', paired)
        self.assertIn('echo SBK_SLOT_BOOT_FAILED slot=${sbk_selected}\n  fi\ndone', paired)
    def test_script_envelope_has_data_table_and_valid_header_payload_crcs(self):
        text = lab.boot_script(); encoded = lab.uimage_script(text)
        fields = struct.unpack('!7I4B32s', encoded[:64])
        self.assertEqual(fields[0], 0x27051956); self.assertEqual(fields[3], len(encoded) - 64)
        header = bytearray(encoded[:64]); header[4:8] = b'\0' * 4
        self.assertEqual(fields[1], zlib.crc32(header)); self.assertEqual(fields[6], zlib.crc32(encoded[64:]))
        self.assertEqual(struct.unpack('!II', encoded[64:72]), (len(text.encode()), 0))
        self.assertEqual(encoded[72:].decode(), text)

    def test_image_writer_refuses_existing_paths_and_out_of_budget_sizes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); target = root / 'image'
            target.write_bytes(b'preserve')
            with self.assertRaises(FileExistsError): lab.image_file(target, 4096)
            self.assertEqual(target.read_bytes(), b'preserve')
            for size in (0, -1, 257 * lab.MIB):
                with self.assertRaises(ValueError): lab.image_file(root / 'invalid', size)
            self.assertFalse((root / 'invalid').exists())

    def test_script_payload_and_input_cardinality_are_bounded(self):
        for text in ('', 'x' * (16 * 1024 + 1), '\u00e9'):
            with self.assertRaises((ValueError, UnicodeEncodeError)): lab.uimage_script(text)
        for values in ([], [Path('a'), Path('b')]):
            with self.assertRaises(ValueError): lab.one(values)

    def test_source_firmware_rejects_old_variant_wrong_geometry_or_changed_config(self):
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / '.config'
            text = '# CONFIG_SYS_FLASH_USE_BUFFER_WRITE is not set\nCONFIG_ENV_SIZE=0x4000\nCONFIG_ENV_SECT_SIZE=0x40000\n'
            config.write_text(text)
            locked = {'build_variant': 'qemu-arm64-cfi-word-write-env16k-noop', 'lab_patches': [{'sha256': 'pinned LAB fixture'}]}
            metadata = {'build_variant': locked['build_variant'], 'config': str(config), 'config_sha256': lab.sha(config),
                'config_changes': {'CONFIG_SYS_FLASH_USE_BUFFER_WRITE': ['y', 'n'], 'CONFIG_ENV_SIZE': ['0x40000', '0x4000']}, 'local_patches': locked['lab_patches']}
            lab.validate_source_config(metadata, locked)
            for key, value in [('build_variant', 'qemu-arm64-cfi-word-write'), ('local_patches', []), ('config_sha256', '0' * 64),
                    ('config_changes', {'CONFIG_SYS_FLASH_USE_BUFFER_WRITE': ['y', 'n']})]:
                wrong = copy.deepcopy(metadata); wrong[key] = value
                with self.assertRaises(ValueError): lab.validate_source_config(wrong, locked)
            for replacement in [text.replace('CONFIG_ENV_SIZE=0x4000\n', 'CONFIG_ENV_SIZE=0x40000\n'),
                    text.replace('CONFIG_ENV_SECT_SIZE=0x40000', 'CONFIG_ENV_SECT_SIZE=0x4000')]:
                config.write_text(replacement); wrong = dict(metadata, config_sha256=lab.sha(config))
                with self.assertRaises(ValueError): lab.validate_source_config(wrong, locked)

    def environment(self, entries):
        data = entries + b'\0' * (lab.ENV_BYTES - 4 - len(entries))
        return struct.pack('<I', zlib.crc32(data)) + data

    def test_environment_crc_rejects_corruption_and_truncation(self):
        data = self.environment(b'BOOT_ORDER=B A\0BOOT_A_LEFT=2\0BOOT_B_LEFT=0\0\0')
        self.assertEqual(lab.decode_environment(data)['BOOT_ORDER'], 'B A')
        for wrong in (data[:-1], data + b'0', data[:20] + bytes([data[20] ^ 1]) + data[21:]):
            with self.assertRaises(ValueError): lab.decode_environment(wrong)

    def test_environment_rejects_duplicate_shape_padding_and_entry_bounds(self):
        for entries in (b'a=1\0a=2\0\0', b'bad-key=1\0\0', b'a\0\0', b'a=1\0\0garbage',
                b'a=' + b'x' * 4097 + b'\0\0', b'\0'.join(('k' + str(i) + '=1').encode() for i in range(513)) + b'\0\0'):
            with self.assertRaises(ValueError): lab.decode_environment(self.environment(entries))

    def test_erased_flash_is_exclusive_and_keeps_sector_tail(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'flash'
            lab.create_erased_flash(path)
            with path.open('r+b') as output:
                self.assertEqual(output.read(4), b'\xff' * 4)
                output.seek(0); output.write(self.environment(b'BOOT_ORDER=B A\0BOOT_A_LEFT=2\0BOOT_B_LEFT=0\0\0'))
            self.assertTrue(lab.verify_environment(path, 2)['sector_tail_preserved'])
            with self.assertRaises(FileExistsError): lab.create_erased_flash(path)
            with self.assertRaises(ValueError): lab.verify_environment(path, 1)
            with path.open('r+b') as output:
                output.seek(lab.TAIL_OFFSET); output.write(b'broken')
            with self.assertRaises(ValueError): lab.verify_environment(path, 2)


if __name__ == '__main__': unittest.main()
