"""Actual child executable evidence, no account database or network changes."""
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

SOURCE = Path(__file__).resolve().parents[2] / 'packaging/service/sbk-edge-supervisor.py'
spec = importlib.util.spec_from_file_location('process_supervisor', SOURCE)
supervisor = importlib.util.module_from_spec(spec)
spec.loader.exec_module(supervisor)
IDENTITY = {'uid': 21001, 'gid': 21001, 'groups': [], 'capabilities': []}


class ProcessEvidenceTest(unittest.TestCase):
    def quiet_publications(self, enabled):
        with tempfile.TemporaryDirectory(prefix='sbk-quiet-publisher-') as directory:
            root = Path(directory); status = root / 'status.json'
            command = [str(Path(sys.executable).resolve()), '-B', '-c',
                'import json,time;print(json.dumps({"event":"listening"}),flush=True);time.sleep(8)']
            config = {'schema_version': 1, 'status_file': str(status),
                'services': [{'id': 'manager', 'command': command, 'credentials': IDENTITY}]}
            if enabled: config['process_evidence'] = {'services': ['manager'], 'reader_gid': 21001}
            deployment = root / 'services.json'; deployment.write_text(json.dumps(config))
            child = subprocess.Popen([sys.executable, '-B', SOURCE, deployment], stdin=subprocess.PIPE,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 3
                while True:
                    current = json.loads(status.read_text()) if status.exists() else {}
                    service = current.get('services', {}).get('manager', {})
                    if service.get('ready') and (not enabled or service.get('process_evidence')): break
                    self.assertIsNone(child.poll()); self.assertLess(time.monotonic(), deadline); time.sleep(0.01)
                time.sleep(0.75)  # Longer than the consumer 500ms window, no child output.
                latest = json.loads(status.read_text())
                self.assertNotIn('health', latest['services']['manager'])
                if enabled:
                    self.assertGreater(int(latest['process_evidence']['sequence']), int(current['process_evidence']['sequence']) + 1)
                    now = int(time.monotonic() * 1000)
                    self.assertLess(now - latest['process_evidence']['sampled_ms'], 500)
                    self.assertLess(now - latest['services']['manager']['process_evidence']['sampled_ms'], 500)
                else:
                    self.assertNotIn('process_evidence', latest)
                    self.assertEqual(latest, current)
            finally:
                if child.poll() is None: child.terminate()
                child.wait(timeout=3)
                for stream in (child.stdin, child.stdout, child.stderr): stream.close()

    def test_quiet_child_has_fresh_process_publications_without_fabricated_health(self):
        self.quiet_publications(True)

    def test_legacy_quiet_child_does_not_gain_periodic_publications(self):
        self.quiet_publications(False)

    def launch(self, command):
        child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            preexec_fn=lambda: supervisor.enter_credentials(IDENTITY))
        def cleanup():
            if child.poll() is None:
                child.kill()
            child.wait(timeout=3)
            for stream in (child.stdin, child.stdout, child.stderr): stream.close()
        self.addCleanup(cleanup)
        return child

    def evidence(self, child, command):
        deadline = time.monotonic() + 1
        while True:
            proof = supervisor.process_evidence(child.pid, command, IDENTITY)
            if proof is not None: return proof
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)

    def test_actual_uid_birth_executable_and_privilege_drop(self):
        command = [str(Path('/usr/bin/sleep').resolve()), '5']
        child = self.launch(command); proof = self.evidence(child, command)
        self.assertEqual(proof['pid'], child.pid)
        self.assertEqual(proof['birth'], supervisor.process_identity(child.pid))
        self.assertEqual(proof['image'], supervisor.executable_identity(os.stat(f'/proc/{child.pid}/exe')))
        self.assertEqual((proof['uid'], proof['gid'], proof['cap_eff'], proof['no_new_privileges']), (21001, 21001, '0' * 16, True))

    def test_wrong_expected_image_is_not_relabelled(self):
        command = [str(Path('/usr/bin/sleep').resolve()), '5']
        child = self.launch(command); self.evidence(child, command)
        self.assertIsNone(supervisor.process_evidence(child.pid, [str(Path(sys.executable).resolve())], IDENTITY))

    def test_same_pid_exec_changes_cannot_keep_the_original_executable_proof(self):
        executable = str(Path(sys.executable).resolve())
        command = [executable, '-B', '-c', "import os,sys;sys.stdin.buffer.read(1);os.execv('/usr/bin/sleep',['sleep','5'])"]
        child = self.launch(command); before = self.evidence(child, command)
        child.stdin.write(b'x'); child.stdin.flush()
        deadline = time.monotonic() + 1
        while os.stat(f'/proc/{child.pid}/exe').st_ino == int(before['image']['inode']):
            self.assertLess(time.monotonic(), deadline); time.sleep(0.01)
        self.assertEqual(supervisor.process_identity(child.pid), before['birth'])
        self.assertIsNone(supervisor.process_evidence(child.pid, command, IDENTITY))

    def test_exit_and_unexpected_credentials_fail_closed(self):
        command = [str(Path('/usr/bin/sleep').resolve()), '5']
        child = self.launch(command); self.evidence(child, command)
        self.assertIsNone(supervisor.process_evidence(child.pid, command, dict(IDENTITY, uid=21002)))
        child.kill(); child.wait(timeout=3)
        self.assertIsNone(supervisor.process_evidence(child.pid, command, IDENTITY))


if __name__ == '__main__':
    if os.geteuid() != 0: sys.exit(77)
    unittest.main()
