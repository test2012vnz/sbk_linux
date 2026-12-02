import importlib.util
import os
from pathlib import Path
import unittest
from unittest import mock
import tempfile

SOURCE = Path(__file__).resolve().parents[3] / 'tools/qemu/ota_kernel_modules.py'
spec = importlib.util.spec_from_file_location('modules', SOURCE)
modules = importlib.util.module_from_spec(spec); spec.loader.exec_module(modules)
spec = importlib.util.spec_from_file_location('package', SOURCE.parent / 'ota_probe_package.py')
package = importlib.util.module_from_spec(spec); spec.loader.exec_module(package)


class MtdModulesTest(unittest.TestCase):
    def text(self, depends='mtd', release='6.8.0-151-generic'):
        return f'  [ 0] name=physmap\n  [ 10] depends={depends}\n  [ 20] vermagic={release} SMP preempt mod_unload\n'

    def test_exact_kernel_metadata_and_dependency_order(self):
        self.assertEqual(modules.parse_modinfo(self.text(), '6.8.0-151-generic'), ('physmap', ['mtd']))
        self.assertEqual(modules.parse_modinfo(self.text(depends='hyperbus-core,cfi_util'), '6.8.0-151-generic'), ('physmap', ['hyperbus_core', 'cfi_util']))
        graph = {'physmap': {'depends': ['mtd', 'cfi_probe']}, 'mtd': {'depends': []}, 'cfi_probe': {'depends': ['mtd']}}
        self.assertEqual(modules.dependency_order(graph, ['physmap', 'mtd']), ['mtd', 'cfi_probe', 'physmap'])

    def test_wrong_kernel_duplicate_and_unsafe_module_metadata(self):
        for text in ['', self.text().replace('name=physmap', 'other=physmap'), self.text(release='other'), self.text() + ' [ 30] name=other\n', self.text(depends='../../device'),
                self.text(depends='mtd,mtd'), self.text(depends='hyperbus-core,hyperbus_core'),
                self.text().replace('name=physmap', 'name=bad/name'), 'x' * (256 * 1024 + 1)]:
            with self.assertRaises(ValueError): modules.parse_modinfo(text, '6.8.0-151-generic')

    def test_cycle_missing_dependency_and_empty_required_do_not_drop_modules(self):
        for graph, required in [({'a': {'depends': ['b']}}, ['a']), ({'a': {'depends': ['a']}}, ['a']), ({}, [])]:
            with self.assertRaises(ValueError): modules.dependency_order(graph, required)


class ElfPackagingTest(unittest.TestCase):
    def test_extension_needs_explicit_non_executable_mode_and_safe_destination(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); sysroot = root / 'sysroot'; libs = sysroot / 'usr/lib/aarch64-linux-gnu'; libs.mkdir(parents=True)
            elf = b'\x7fELF\x02\x01' + b'\0' * 12 + b'\xb7\0'
            (libs / 'ld-linux-aarch64.so.1').write_bytes(elf + b'loader')
            extension = root / 'extension.so'; extension.write_bytes(elf + b'extension')
            readelf = root / 'readelf'; readelf.write_bytes(b'metadata')
            stage = root / 'stage'; stage.mkdir(); package.system_directories(stage)
            with mock.patch.object(package.shutil, 'which', return_value=str(readelf)), mock.patch.object(package.subprocess, 'check_output', return_value=''):
                with self.assertRaises(ValueError): package.stage_executable(stage, extension, sysroot, 'extension')
                for target in ('../escape.so', '/absolute.so'):
                    with self.assertRaises(ValueError): package.stage_executable(stage, extension, sysroot, 'extension', destination=target, interpreter_required=False)
                package.stage_executable(stage, extension, sysroot, 'extension', destination='usr/lib/python3.12/lib-dynload/extension.so', interpreter_required=False)
                self.assertEqual((stage / 'usr/lib/python3.12/lib-dynload/extension.so').read_bytes(), extension.read_bytes())

    def test_named_runtime_library_fallback_is_arm64_and_never_overrides_sysroot(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); sysroot = root / 'sysroot'; libs = sysroot / 'usr/lib/aarch64-linux-gnu'; libs.mkdir(parents=True)
            elf = b'\x7fELF\x02\x01' + b'\0' * 12 + b'\xb7\0'
            (libs / 'ld-linux-aarch64.so.1').write_bytes(elf + b'loader')
            executable = root / 'app'; executable.write_bytes(elf + b'app'); extra = root / 'library'; extra.write_bytes(b'wrong ABI')
            readelf = root / 'readelf'; readelf.write_bytes(b'pinned metadata fixture')
            def metadata(argv, **unused):
                if '-l' in argv: return '[Requesting program interpreter: /lib/ld-linux-aarch64.so.1]'
                return '(NEEDED) Shared library: [libmodbus.so.5]' if Path(argv[-1]) == executable else ''
            with mock.patch.object(package.shutil, 'which', return_value=str(readelf)), mock.patch.object(package.subprocess, 'check_output', side_effect=metadata):
                for number, mode in enumerate(['missing', 'wrong', 'extra', 'base']):
                    stage = root / str(number); stage.mkdir(); package.system_directories(stage)
                    mapping = None if mode == 'missing' else {'libmodbus.so.5': extra}
                    if mode in ['extra', 'base']: extra.write_bytes(elf + b'extra')
                    if mode == 'base': (libs / 'libmodbus.so.5').write_bytes(elf + b'base')
                    if mode in ['missing', 'wrong']:
                        with self.assertRaises(ValueError): package.stage_executable(stage, executable, sysroot, 'app', mapping)
                    else:
                        package.stage_executable(stage, executable, sysroot, 'app', mapping)
                        self.assertEqual((stage / 'lib/libmodbus.so.5').read_bytes(), elf + mode.encode())
    # Synthetic ELF/readelf metadata isolates filenames and shared-file ownership;
    # the QEMU integration separately proves actual target ELF/loader execution.
    def test_two_executables_keep_their_names_and_share_identical_libraries(self):
        self.check_stage(False)

    def test_conflicting_library_is_rejected_without_overwriting_existing_bytes(self):
        self.check_stage(True)

    def test_private_host_umask_does_not_make_guest_runtime_inaccessible(self):
        previous = os.umask(0o077)
        try: self.check_stage(False)
        finally: os.umask(previous)

    def check_stage(self, conflict):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); sysroot = root / 'sysroot'; libs = sysroot / 'usr/lib/aarch64-linux-gnu'
            libs.mkdir(parents=True); stage = root / 'stage'; stage.mkdir(); package.system_directories(stage)
            for name in ['bin', 'etc', 'dev', 'proc', 'sys', 'run', 'tmp']: self.assertEqual((stage / name).stat().st_mode & 0o777, 0o755)
            elf = b'\x7fELF\x02\x01' + b'\0' * 12 + b'\xb7\0'
            loader, libc = libs / 'ld-linux-aarch64.so.1', libs / 'libc.so.6'
            loader.write_bytes(elf + b'loader'); libc.write_bytes(elf + b'library')
            first, second = root / 'first', root / 'second'; first.write_bytes(elf + b'first'); second.write_bytes(elf + b'second')
            readelf = root / 'readelf'; readelf.write_bytes(b'metadata fixture')
            def metadata(argv, **unused):
                if '-l' in argv: return '[Requesting program interpreter: /lib/ld-linux-aarch64.so.1]'
                return '(NEEDED) Shared library: [libc.so.6]' if Path(argv[-1]) in (first, second) else ''
            with mock.patch.object(package.shutil, 'which', return_value=str(readelf)), mock.patch.object(package.subprocess, 'check_output', side_effect=metadata):
                first_result = package.stage_executable(stage, first, sysroot, 'probe')
                self.assertEqual((stage / 'lib').stat().st_mode & 0o777, 0o755)
                preserved = (stage / 'lib/libc.so.6').read_bytes()
                if conflict:
                    libc.write_bytes(elf + b'changed library')
                    with self.assertRaises(ValueError): package.stage_executable(stage, second, sysroot, 'fw_printenv')
                    self.assertEqual((stage / 'lib/libc.so.6').read_bytes(), preserved)
                else:
                    second_result = package.stage_executable(stage, second, sysroot, 'fw_printenv')
                    self.assertEqual((stage / 'bin/probe').read_bytes(), first.read_bytes())
                    self.assertEqual((stage / 'bin/fw_printenv').read_bytes(), second.read_bytes())
                    self.assertEqual(first_result['files'][0]['destination'], 'bin/probe')
                    self.assertEqual(second_result['files'][0]['destination'], 'bin/fw_printenv')


if __name__ == '__main__': unittest.main()
