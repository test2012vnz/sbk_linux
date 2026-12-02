import subprocess
import sys
import unittest

CLIENT, LAUNCHER, BROKER, EFFECT = sys.argv[1:5]
sys.argv[1:] = []


class RaucEffectContract(unittest.TestCase):
    def run_binary(self, executable, *arguments):
        return subprocess.run([executable, *arguments], capture_output=True, text=True, timeout=5)

    def test_client_rejects_paths_unknown_actions_and_noncanonical_operation(self):
        for arguments in [('..', 'get-current'), ('1' * 32, 'install', '/tmp/image'), ('1' * 32, 'set-primary', '../A')]:
            result = self.run_binary(CLIENT, *arguments)
            self.assertEqual(result.returncode, 3)
            self.assertEqual(result.stdout, '')

    def test_launcher_cannot_be_used_as_an_arbitrary_exec_or_identity_switch(self):
        for arguments in [('/bin/sh', '1' * 32, '100'), ('service', '../operation', '100'), ('service', '1' * 32)]:
            result = self.run_binary(LAUNCHER, *arguments)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')

    def test_coordinators_reject_request_paths_before_qemu_or_device_access(self):
        for executable in [BROKER, EFFECT]:
            result = self.run_binary(executable, '/tmp/grant.json')
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')


if __name__ == '__main__': unittest.main()
