#!/usr/bin/env python3
"""NSS trust/blacklist and OpenSSL-backend regression tests for CA generation."""
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import sys
import tempfile
import unittest

PARSER = Path(__file__).resolve().parents[3] / "packaging/buildroot/vendor-patches/sbk-edge-horus-r2/certdata2pem.py"


class CaBundleTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.openssl = os.environ.get("SBK_TEST_OPENSSL", shutil.which("openssl"))
        if not cls.openssl:
            raise RuntimeError("OpenSSL is required for CA regression")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            # Synthetic test key is local to this temporary directory and never logged.
            subprocess.run([shutil.which("openssl"), "req", "-x509", "-newkey", "ed25519",
                            "-nodes", "-subj", "/CN=SBK CA unit fixture", "-days", "1",
                            "-config", "/dev/null", "-keyout", str(root / "key"),
                            "-outform", "DER", "-out", str(root / "certificate")],
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            cls.der = (root / "certificate").read_bytes()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def write_data(self, entries):
        objects = ["BEGINDATA\n"]
        for label, trust, der in entries:
            objects.append(
                'CKA_CLASS CK_OBJECT_CLASS CKO_NSS_TRUST\n'
                f'CKA_LABEL UTF8 "{label}"\n'
                f'CKA_TRUST_SERVER_AUTH CK_TRUST {trust}\n'
                'CKA_TRUST_EMAIL_PROTECTION CK_TRUST CKT_NSS_MUST_VERIFY_TRUST\n\n'
                'CKA_CLASS CK_OBJECT_CLASS CKO_CERTIFICATE\n'
                f'CKA_LABEL UTF8 "{label}"\n'
                'CKA_VALUE MULTILINE_OCTAL\n' +
                "".join("\\" + format(byte, "03o") for byte in der) + "\nEND\n\n")
        (self.root / "certdata.txt").write_text("".join(objects))

    def convert(self, backend=None):
        return subprocess.run([sys.executable, "-B", str(PARSER)], cwd=self.root,
                              env=dict(os.environ, SBK_HOST_OPENSSL=backend or self.openssl),
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)

    def test_nss_trust_blacklist_and_pem_bytes_are_preserved(self):
        self.write_data([
            ("allowed", "CKT_NSS_TRUSTED_DELEGATOR", self.der),
            ("blocked", "CKT_NSS_TRUSTED_DELEGATOR", b"invalid but never parsed"),
            ("untrusted", "CKT_NSS_NOT_TRUSTED", b"invalid but never parsed"),
        ])
        (self.root / "blacklist.txt").write_text('"blocked"\n')
        result = self.convert()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(ssl.PEM_cert_to_DER_cert((self.root / "allowed.crt").read_text()), self.der)
        self.assertFalse((self.root / "blocked.crt").exists())
        self.assertFalse((self.root / "untrusted.crt").exists())

    def test_invalid_trusted_der_fails_without_export(self):
        self.write_data([("bad", "CKT_NSS_TRUSTED_DELEGATOR", b"invalid DER")])
        result = self.convert()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Cannot parse CA certificate", result.stderr)
        self.assertFalse((self.root / "bad.crt").exists())

    def fake_backend(self, output, status):
        path = self.root / "fake-openssl"
        path.write_text("#!/bin/sh\ncat >/dev/null\nprintf '%s\\n' '" + output + "'\nexit " + str(status) + "\n")
        path.chmod(0o755)
        return str(path)

    def test_expiry_warning_keeps_vendor_trust_selection(self):
        self.write_data([("expired", "CKT_NSS_TRUSTED_DELEGATOR", self.der)])
        result = self.convert(self.fake_backend("Certificate will expire", 1))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Trusted but expired certificate", result.stdout)
        self.assertEqual(ssl.PEM_cert_to_DER_cert((self.root / "expired.crt").read_text()), self.der)

    def test_backend_error_cannot_export_a_certificate(self):
        self.write_data([("backend-error", "CKT_NSS_TRUSTED_DELEGATOR", self.der)])
        result = self.convert(self.fake_backend("backend failed", 2))
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "backend-error.crt").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
