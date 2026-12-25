"""ConfigOwner OP03 against a private durable store and Linux process restarts."""
import hashlib
import json
import os
from pathlib import Path
import selectors
import signal
import subprocess
import sys
import tempfile
import unittest

PROBE = sys.argv.pop(1)


class ConfigBackupProcess(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="sbk-op03-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.store = self.root / "store"
        self.store.mkdir(mode=0o700)
        self.package = self.root / "backup.json"
        setup = self.run_probe("setup")
        self.original = setup["state"]
        self.assertEqual(setup["unconfirmed_export"], "unavailable")

    def command(self, mode, *args):
        return [PROBE, mode, self.store, self.package, *args]

    def run_probe(self, mode, *args):
        result = subprocess.run(self.command(mode, *args), text=True, capture_output=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def mutate(self, edit):
        package = json.loads(self.package.read_bytes())
        edit(package)
        self.package.write_text(json.dumps(package), encoding="utf-8")

    def assert_restored(self, state):
        self.assertEqual(state["site"], "backup-site")
        self.assertTrue(state["history_sd"])
        self.assertEqual(state["network"], self.original["network"])
        self.assertEqual(state["revision"], self.original["revision"] + 1)
        self.assertEqual(state["confirmed"], self.original["confirmed"])
        self.assertFalse(state["applied"])

    def assert_blocked(self, status, *args):
        result = self.run_probe("restore", *args)
        self.assertEqual(result["status"], status)
        self.assertEqual(result["preview_writes"], 0)
        self.assertNotIn("outcome", result)
        self.assertEqual(result["state"], self.original)

    def test_preview_restore_and_idempotent_retry(self):
        preview = self.run_probe("preview")
        self.assertEqual(preview["status"], "ready")
        self.assertTrue(preview["site_changed"])
        self.assertTrue(preview["storage_changed"])
        self.assertFalse(preview["network_changed"])
        self.assertEqual(preview["preview_writes"], 0)
        self.assertEqual(preview["state"], self.original)
        committed = self.run_probe("restore", "retry")
        self.assertEqual(committed["outcome"], "saved")
        self.assertEqual(committed["retry"], "saved")
        self.assert_restored(committed["state"])
        readback = self.run_probe("query")
        self.assertEqual(readback["outcome"], "saved")
        self.assertTrue(readback["attributed"])
        self.assertEqual(readback["state"], committed["state"])
        self.assertEqual(self.run_probe("restore", "new-operation")["outcome"], "no_change")

    def test_reject_provisioned_board_and_store_mismatch(self):
        self.assert_blocked("wrong_board", "other-board")
        self.mutate(lambda package: package["source"].__setitem__("store_id", "1" * 32))
        self.assert_blocked("wrong_store")

    def test_reject_archive_and_document_schema(self):
        original = self.package.read_bytes()
        self.mutate(lambda package: package.__setitem__("schema_version", 2))
        self.assert_blocked("unsupported")
        self.package.write_bytes(original)
        self.mutate(lambda package: package["documents"]["site.json"].__setitem__("schema_version", "99"))
        self.assert_blocked("unsupported")

    def test_reject_invalid_duplicate_and_modified_payload(self):
        original = self.package.read_bytes()
        self.package.write_bytes(b'{"schema_version":1,' + original[1:])
        self.assert_blocked("invalid")
        self.package.write_bytes(original)
        self.mutate(lambda package: package["documents"]["site.json"].__setitem__("bytes", "{}"))
        self.assert_blocked("integrity_error")
        self.package.write_bytes(b'{"a":{"b":{"c":{}}}}')
        self.assert_blocked("invalid")
        self.package.write_bytes(b'{' * (512 * 1024))
        self.assert_blocked("capacity")

    def test_reject_missing_storage(self):
        self.mutate(lambda package: package["documents"].pop("storage.json"))
        self.assert_blocked("storage_missing")

    def test_reject_incompatible_network_even_with_matching_hash(self):
        def edit(package):
            entry = package["documents"]["network.json"]
            network = json.loads(entry["bytes"])
            lan = next(port for port in network["ethernet"] if port["role"] == "lan")
            lan["ipv4"]["address"] = "192.168.10.2"
            entry["bytes"] = json.dumps(network)
            entry["sha256"] = hashlib.sha256(entry["bytes"].encode()).hexdigest()

        self.mutate(edit)
        self.assert_blocked("network_changed")
        worker = self.run_probe("network-guard")
        self.assertEqual(worker["outcome"], "conflict")
        self.assertEqual(worker["state"], self.original)

    def test_wrong_session_and_stale_preview(self):
        self.assert_blocked("denied", "denied")
        wrong_session = self.run_probe("restore", "other-session")
        self.assertEqual(wrong_session["outcome"], "denied")
        self.assertEqual(wrong_session["state"], self.original)
        stale = self.run_probe("restore", "stale")
        self.assertEqual(stale["outcome"], "conflict")
        self.assertEqual(stale["state"]["site"], "newer-site")
        self.assertEqual(stale["state"]["network"], self.original["network"])
        self.assertEqual(stale["state"]["revision"], self.original["revision"] + 1)

    def test_enospc_leaves_generation_unchanged(self):
        self.assertEqual(self.run_probe("restore", "enospc")["outcome"], "capacity")
        self.assertEqual(self.run_probe("read")["state"], self.original)

    def test_network_v2_reader_gate_stays_required(self):
        self.store = self.root / "store-v2"
        self.store.mkdir(mode=0o700)
        self.package = self.root / "backup-v2.json"
        self.original = self.run_probe("setup", "v2")["state"]
        denied = self.run_probe("restore", "v2-denied")
        self.assertEqual(denied["status"], "ready")
        self.assertEqual(denied["outcome"], "unavailable")
        self.assertEqual(denied["state"], self.original)
        applied = self.run_probe("restore", "v2")
        self.assertEqual(applied["outcome"], "saved")
        self.assert_restored(applied["state"])

    def kill_at(self, phase):
        with subprocess.Popen(self.command("restore", phase), text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            try:
                with selectors.DefaultSelector() as selector:
                    selector.register(child.stdout, selectors.EVENT_READ)
                    self.assertTrue(selector.select(10), f"did not reach {phase}")
                    self.assertEqual(child.stdout.readline().strip(), f"PHASE {phase}")
            finally:
                if child.poll() is None:
                    os.kill(child.pid, signal.SIGKILL)
                child.communicate(timeout=10)
        self.assertEqual(child.returncode, -signal.SIGKILL)

    def check_interrupted_restore(self, phase, published):
        self.kill_at(phase)
        readback = self.run_probe("query")
        print(f"{phase}: {readback['outcome']}, revision {readback['state']['revision']}", flush=True)
        if published:
            self.assertEqual(readback["outcome"], "saved")
            self.assertTrue(readback["attributed"])
            self.assert_restored(readback["state"])
        else:
            self.assertIn(readback["outcome"], {"not_committed", "operation_unknown"})
            self.assertEqual(readback["state"], self.original)
            self.assert_restored(self.run_probe("restore", "new-operation")["state"])

    def test_kill_during_document_write(self):
        self.check_interrupted_restore("document", published=False)

    def test_kill_after_generation_publish(self):
        self.check_interrupted_restore("generation", published=False)

    def test_kill_after_binding_replace(self):
        self.check_interrupted_restore("binding", published=True)

    def test_kill_after_binding_sync(self):
        self.check_interrupted_restore("binding-sync", published=True)

    def test_kill_after_journal_terminal(self):
        self.check_interrupted_restore("terminal", published=True)


if __name__ == "__main__":
    unittest.main(verbosity=2)
