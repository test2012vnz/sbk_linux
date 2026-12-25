"""Host checks never execute an installer/device role outside the guest."""
from pathlib import Path
import subprocess
import sys
import unittest

BINARY = Path(sys.argv.pop(1))
TRIAL = Path(sys.argv.pop(1))


class InstallContract(unittest.TestCase):
    def test_fixed_roles_and_context_reject_host_invocation(self):
        for binary, prefix in [(BINARY, b'RAUC signed install LAB:'), (TRIAL, b'RAUC installed trial LAB:')]:
            for arguments in [[], ['--candidate-only'], ['--install-generation'], ['--install-config-generation', '/etc/sbk-root-config-install.json'],
                              ['--reserve-config-generation', '/etc/sbk-root-config-reserve.json'],
                              ['--activate-generation'], ['--inspect-generation'], ['role', 'reader-fixed-valid', 'a' * 32, '2'], ['role', 'shell', 'a' * 32, '2'],
                              ['role', 'install', 'bad', '2'], ['--device=/dev/anything']]:
                child = subprocess.run([str(binary), *arguments], capture_output=True, timeout=3)
                self.assertNotEqual(child.returncode, 0)
                self.assertIn(prefix, child.stderr)


if __name__ == '__main__': unittest.main()
