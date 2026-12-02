import subprocess
import sys
import unittest

HANDLER, LAUNCHER = sys.argv[1:3]
sys.argv[1:] = []


class BootHandlerContractTest(unittest.TestCase):
    def run_handler(self, *arguments):
        return subprocess.run([HANDLER, '/nonexistent-sbk-profile', *arguments], capture_output=True, text=True, timeout=5)

    def test_set_operations_are_denied_before_profile_or_device_access(self):
        for arguments in [('set-primary', 'A'), ('set-state', 'B', 'good'), ('set-state', 'A', 'bad')]:
            result = self.run_handler(*arguments)
            self.assertEqual(result.returncode, 3)
            self.assertEqual(result.stdout, '')
            self.assertIn('read-only boot backend', result.stderr)

    def test_unavailable_source_and_unknown_commands_never_return_a_boot_status(self):
        for arguments in [('get-current',), ('get-primary',), ('get-state', 'A'), ('unknown',), ('get-primary', 'extra')]:
            result = self.run_handler(*arguments)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')

    def test_fixed_process_launcher_rejects_arbitrary_commands(self):
        result = subprocess.run([LAUNCHER, '/bin/true'], capture_output=True, text=True, timeout=5)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('unsupported role', result.stderr)
        self.assertEqual(result.stdout, '')


if __name__ == '__main__': unittest.main()
