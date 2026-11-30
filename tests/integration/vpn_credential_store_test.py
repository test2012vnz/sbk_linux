"""Local CLI provisioning with generated test keys and real filesystem ownership."""
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest


CLI = Path(sys.argv.pop(1))
if not CLI.is_file():
    print("credential lab target was not built")
    sys.exit(77)
OPENSSL = shutil.which("openssl")
if OPENSSL is None:
    raise SystemExit("openssl CLI is required for the provisioning fixture")
os.umask(0o077)


def openssl(*args):
    result = subprocess.run([OPENSSL, *map(str, args)], capture_output=True, timeout=10)
    if result.returncode != 0:
        raise AssertionError("fixture certificate generation failed")


def generate_key(path):
    openssl("genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", path)


def sign(name, serial, key, issuer, issuer_key, extensions, output, working):
    csr = working / f"{serial}.csr"
    ext = working / f"{serial}.ext"
    openssl("req", "-new", "-key", key, "-subj", f"/CN={name}", "-out", csr)
    ext.write_text(extensions, encoding="ascii")
    openssl("x509", "-req", "-in", csr, "-CA", issuer, "-CAkey", issuer_key,
            "-set_serial", str(serial), "-days", "2", "-sha256", "-extfile", ext, "-out", output)


def private_file(path, content):
    path.write_bytes(content)
    path.chmod(0o600)


class CredentialLabProcess(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        group = tempfile.TemporaryDirectory(prefix="sbk-vpn-fixture-")
        cls.addClassCleanup(group.cleanup)
        cls.fixture = Path(group.name)
        cls.anchors = cls.fixture / "anchors"
        cls.input = cls.fixture / "material"
        cls.anchors.mkdir(mode=0o700)
        cls.input.mkdir(mode=0o700)
        root_key = cls.fixture / "issuer-key"
        intermediate_key = cls.fixture / "intermediate-key"
        cls.anchor = cls.anchors / "anchor-1"
        cls.key = cls.input / "key"
        cls.leaf = cls.input / "leaf"
        intermediate = cls.input / "intermediate-1"
        for key in (root_key, intermediate_key, cls.key):
            generate_key(key)
        openssl("req", "-new", "-x509", "-key", root_key, "-subj", "/CN=Issuer",
                "-days", "2", "-sha256", "-out", cls.anchor,
                "-addext", "basicConstraints=critical,CA:TRUE",
                "-addext", "keyUsage=critical,keyCertSign,cRLSign",
                "-addext", "subjectKeyIdentifier=hash")
        issuer_extensions = (
            "basicConstraints=critical,CA:TRUE,pathlen:0\n"
            "keyUsage=critical,keyCertSign,cRLSign\n"
            "subjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n"
        )
        sign("Intermediate", 2, intermediate_key, cls.anchor, root_key,
             issuer_extensions, intermediate, cls.fixture)
        leaf_extensions = (
            "basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
            "subjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n"
            "subjectAltName=DNS:edge.example\n"
        )
        sign("edge.example", 3, cls.key, intermediate, intermediate_key,
             leaf_extensions, cls.leaf, cls.fixture)
        cls.other_key = root_key
        cls.utc = int(time.time()) + 5

    def setUp(self):
        group = tempfile.TemporaryDirectory(prefix="sbk-vpn-store-process-")
        self.addCleanup(group.cleanup)
        self.root = Path(group.name)

    def call(self, action, *args, status="ok", root=None):
        result = subprocess.run([str(CLI), action, str(root or self.root), *map(str, args)],
                                capture_output=True, text=True, timeout=5)
        self.assertEqual(result.stderr, "")
        for redacted in ("PRIVATE KEY", "CERTIFICATE", str(self.root), str(self.fixture)):
            self.assertNotIn(redacted, result.stdout)
        self.assertEqual(result.returncode, 0 if status == "ok" else 1)
        output = json.loads(result.stdout)
        self.assertEqual(output["status"], status)
        return output

    def stage(self, revision=1, identity="edge.example", utc=None, source=None, issuer=None, status="ok"):
        return self.call("stage", revision, "gateway", "site-ca", identity,
                         self.utc if utc is None else utc, source or self.input, issuer or self.anchors,
                         status=status)

    def test_import_reopen_owner_lock_and_discard(self):
        self.assertEqual(self.call("inspect"), {"status": "ok", "revision": 0, "state": "uninitialized"})
        self.assertEqual(self.call("init")["revision"], 1)
        with (self.root / "owner.lock").open("rb") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.call("inspect", status="owner_locked")

        before = (self.root / "manifest.json").read_bytes()
        self.stage(0, status="conflict")
        self.assertEqual((self.root / "manifest.json").read_bytes(), before)
        staged = self.stage()
        self.assertEqual(staged["revision"], 2)
        self.assertEqual(staged["generation"], 2)
        self.assertEqual(staged["state"], "staged")
        self.assertEqual(staged["credential_ref"], "gateway")
        self.assertEqual(staged["trust_ref"], "site-ca")
        self.assertGreater(staged["valid_until_utc"], self.utc)
        self.assertEqual(set(staged), {"status", "revision", "state", "generation",
                                      "credential_ref", "trust_ref", "valid_until_utc"})
        generation = self.root / "g-2"
        self.assertEqual(generation.stat().st_mode & 0o777, 0o700)
        self.assertEqual({item.name for item in generation.iterdir()}, {"leaf", "key", "intermediate-1"})
        for file in (*generation.iterdir(), self.root / "manifest.json", self.root / "store.marker"):
            self.assertEqual(file.stat().st_mode & 0o777, 0o600)
        self.assertEqual(self.call("inspect"), staged)
        self.stage(2, status="staged_exists")
        self.call("discard", 1, status="conflict")
        self.assertEqual(self.call("discard", 2), {"status": "ok", "revision": 3, "state": "empty"})
        self.assertFalse(generation.exists())

    def test_invalid_inputs_leave_original_revision(self):
        self.call("init")
        self.assertEqual(self.stage(identity="other.example", status="rejected_material")["validation"],
                         "identity_mismatch")
        self.assertEqual(self.stage(utc=self.utc + 3 * 86400, status="rejected_material")["validation"],
                         "certificate_expired")
        missing = self.root.parent / (self.root.name + "-missing")
        with tempfile.TemporaryDirectory(prefix="sbk-vpn-input-") as work:
            source = Path(work)
            private_file(source / "leaf", self.leaf.read_bytes())
            private_file(source / "intermediate-1", (self.input / "intermediate-1").read_bytes())
            private_file(source / "key", self.other_key.read_bytes())
            self.assertEqual(self.stage(source=source, status="rejected_material")["validation"],
                             "key_mismatch")
            self.stage(issuer=missing, status="input_unavailable")
            private_file(source / "key", b"x" * (32 * 1024 + 1))
            self.stage(source=source, status="invalid_input_inventory")
        self.assertEqual(self.call("inspect")["revision"], 1)
        self.assertFalse((self.root / "staging").exists())

    def test_unsafe_roots_and_import_files_are_rejected(self):
        with tempfile.TemporaryDirectory(prefix="sbk-vpn-unsafe-") as work:
            area = Path(work)
            alias = area / "alias"
            alias.symlink_to(self.root, target_is_directory=True)
            self.call("init", root=alias, status="root_unavailable")
            self.root.chmod(0o755)
            self.call("init", status="root_unavailable")
            self.root.chmod(0o700)
            self.call("init")
            private_file(area / "leaf", self.leaf.read_bytes())
            key = area / "key"
            os.mkfifo(key, 0o600)
            self.stage(source=area, status="invalid_input_inventory")
            key.unlink()
            local = area / "local"
            private_file(local, self.key.read_bytes())
            os.link(local, key)
            self.stage(source=area, status="invalid_input_inventory")
            key.unlink()
            local.rename(key)
            key.chmod(0o644)
            self.stage(source=area, status="invalid_input_inventory")
            self.assertEqual(self.call("inspect")["revision"], 1)

    def test_reopen_removes_only_known_orphans(self):
        self.call("init")
        orphan = self.root / "g-2"
        orphan.mkdir(mode=0o700)
        private_file(orphan / "key", self.key.read_bytes())
        private_file(self.root / "manifest.tmp", b"unfinished fixture")
        self.assertEqual(self.call("inspect")["revision"], 1)
        self.assertFalse(orphan.exists())
        self.assertFalse((self.root / "manifest.tmp").exists())

        staged = self.stage()
        private_file(self.root / "manifest.tmp", b"interrupted discard fixture")
        self.assertEqual(self.call("inspect"), staged)
        self.assertFalse((self.root / "manifest.tmp").exists())
        self.assertTrue((orphan / "key").is_file())
        (self.root / "manifest.json").unlink()
        self.call("inspect", status="recovery_required")
        self.assertTrue((orphan / "key").is_file())


if __name__ == "__main__":
    unittest.main()
