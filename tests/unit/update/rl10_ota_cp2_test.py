"""Regression for the LAB handoff and in-flight QMP fault proof."""
import fcntl
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / 'tools/qemu'))
from rl10_ota_fault import IngressReset, WanFault
from rl10_ota_handoff import copy_ready


class Handoff(unittest.TestCase):
    def test_pins_ready_identity_and_bytes_and_refuses_owned_stage(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)/'https'
            root.mkdir(mode=0o700)
            lock = root/'owner.lock'
            lock.touch(mode=0o600)
            ready = root/'ready'
            ready.mkdir(mode=0o700)
            artifact = ready/'artifact.raucb'
            artifact.write_bytes(b'signed fixture')
            artifact.chmod(0o400)
            release = {'bundle_sha256':hashlib.sha256(b'signed fixture').hexdigest(), 'bundle_bytes':14}
            identity = ready/'identity.json'
            identity.write_text(json.dumps({'format':'sbk.edge.staged-artifact.v1', 'job':'b'*32,
                                'sha256':release['bundle_sha256'], 'bytes':14}, sort_keys=True,
                                separators=(',', ':'))+'\n')
            identity.chmod(0o600)
            target = Path(temp)/'candidate'
            with lock.open('rb') as held:
                fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
                with self.assertRaises(BlockingIOError):
                    copy_ready(root, target, release)
            self.assertFalse(target.exists())
            accepted = copy_ready(root, target, release)
            self.assertTrue(accepted['pinned_staged_bytes'])
            self.assertEqual(target.read_bytes(), b'signed fixture')
            target.unlink()
            artifact.chmod(0o600)
            artifact.write_bytes(b'forged fixture')
            artifact.chmod(0o400)
            with self.assertRaisesRegex(ValueError, 'staged bytes differ'):
                copy_ready(root, target, release)
            self.assertFalse(target.exists())


class WanFaultEvidence(unittest.TestCase):
    def test_cuts_strictly_between_first_and_last_write(self):
        started = {'event':'config_cow_phase_started', 'phase':'install', 'job':'b'*32}
        completed = started | {'event':'config_cow_phase_completed'}
        with tempfile.TemporaryDirectory(prefix='rf-') as temp:
            stage = WanFault(Path(temp), 'install', 'install', [{'name':'A'}, {'name':'B'}], None)
            with patch.object(stage, 'disk_writes', side_effect=[0, 65536, 131072]), patch.object(stage, 'execute', return_value={}) as rpc:
                stage.event(started)
                stage.poll()
                stage.event(completed)
                stage.require_result()
                rpc.assert_called_once_with('set_link', name='rl10-wan', up=False)
            stage.close()
            self.assertEqual(json.loads(stage.evidence.read_text())['cut']['writes_at_cut'], 65536)

    def test_completion_before_cut_is_rejected(self):
        with tempfile.TemporaryDirectory(prefix='rf-') as temp:
            stage = WanFault(Path(temp), 'install', 'install', [{'name':'B'}], None)
            with self.assertRaisesRegex(ValueError, 'completed before'):
                stage.event({'event':'config_cow_phase_completed', 'phase':'install'})


class IngressResetEvidence(unittest.TestCase):
    def test_reset_requires_partial_transfer_then_new_boot_of_same_slot(self):
        boot = {'event':'uboot_native_source', 'slot':'A', 'boot':'1'*32}
        partial = {'event':'rl10_ingress_partial', 'boot':boot['boot'], 'route':'web', 'job':'b'*32,
                   'bundle_bytes':131072, 'bundle_sha256':'f'*64, 'received_bytes':65536, 'ready':False}
        with tempfile.TemporaryDirectory(prefix='rf-') as temp:
            fault = IngressReset(Path(temp), 'boot', [{'name':'B'}], 'web')

            def execute(command):
                if command == 'system_reset':
                    fault.qmp_event({'event':'RESET', 'data':{'guest':False}})
                return {}

            with patch.object(fault, 'execute', side_effect=execute) as rpc:
                fault.event(boot)
                with self.assertRaisesRegex(ValueError, 'partial write'):
                    fault.event(partial | {'ready':True})
                rpc.assert_not_called()
                fault.event(partial)
                with self.assertRaisesRegex(ValueError, 'two distinct boots'):
                    fault.event(boot)
                fault.event(boot | {'boot':'2'*32})
                recovered = partial | {'event':'rl10_ingress_recovered', 'boot':'2'*32, 'partial_removed':True,
                                       'interrupted_state':'transfer_interrupted', 'retry_exact':True,'retry_offset':0}
                with self.assertRaisesRegex(ValueError, 'different identity'):
                    fault.event(recovered | {'job':'c'*32})
                fault.event(recovered)
                fault.require_result()
                self.assertEqual([call.args[0] for call in rpc.call_args_list], ['system_reset','query-status'])
            fault.close()
            proof = json.loads(fault.evidence.read_bytes())
            self.assertEqual(proof['boots'], ['1'*32,'2'*32])
            self.assertEqual(proof['resets'], [{'event':'RESET', 'data':{'guest':False}}])


if __name__ == '__main__':
    unittest.main()
