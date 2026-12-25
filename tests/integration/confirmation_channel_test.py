"""Main updater + authenticated synthetic Root source. No RAUC/NOR evidence."""
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

# Reuse the existing synthetic health fixture and CLI test client. Import consumes
# this runner's binary argument, as its standalone runner does; it runs no tests.
import ota_update_test as baseline
from gateway_permissions import module
from gateway_update import UpdateClient, admission

BINARY = baseline.BINARY
UID = 21005


class Bridge(UpdateClient):
    def __init__(self, root, state, enroll=True):
        self.root, self.state = Path(root), state
        self.root.mkdir(mode=0o755, exist_ok=True)
        self.dirs = [self.root / 'unused', self.root / 'journal']
        self.dirs[1].mkdir(mode=0o700, exist_ok=True)
        os.chown(self.dirs[1], UID, UID)
        self.server, child_socket = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_PASSCRED, 1)
        self.server.settimeout(0.1)
        credentials = module(Path(__file__).resolve().parents[2] / 'packaging/service/sbk-edge-supervisor.py', 'channel_credentials')
        command = [BINARY, '--development-boot-confirmation', str(child_socket.fileno()), str(self.dirs[1])]
        if enroll: command.append('--enroll')
        if 'operation_budget_ms' in state: command.append('--operation-budget-ms=' + str(state['operation_budget_ms']))
        if state.get('require_full_confirm_window'): command.append('--require-full-confirm-window')
        command.extend(state.get('confirmation_options', ()))
        self.child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            pass_fds=(child_socket.fileno(),), bufsize=0,
            preexec_fn=lambda: credentials.enter_credentials({'uid': UID, 'gid': UID, 'groups': []}))
        child_socket.close()
        self.buffer, self.sent = bytearray(), 0
        self.stopping = threading.Event()
        self.failure = None
        self.worker = threading.Thread(target=self.serve)
        self.worker.start()
        try:
            self.ready = self.event(lambda x: x.get('event') == 'update_ready')
            assert self.ready['development_confirmation_channel'] and not self.ready['development_file_backend']
            assert not self.ready['storage_catalog_enabled'] and not self.ready['install_authority']
            status = Path(f'/proc/{self.child.pid}/status').read_text()
            assert f'Uid:\t{UID}\t{UID}\t{UID}\t{UID}' in status
            assert 'CapEff:\t0000000000000000' in status and 'NoNewPrivs:\t1' in status
        except BaseException:
            self.stop()
            raise

    def serve(self):
        session, sequence = None, 0
        try:
            while not self.stopping.is_set():
                try: raw, controls, flags, _ = self.server.recvmsg(4097, socket.CMSG_SPACE(12))
                except socket.timeout: continue
                if not raw: break
                assert len(raw) <= 4096 and not flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC)
                assert len(controls) == 1 and controls[0][:2] == (socket.SOL_SOCKET, socket.SCM_CREDENTIALS)
                assert struct.unpack('3i', controls[0][2]) == (self.child.pid, UID, UID)
                request = json.loads(raw)
                assert request['format'] == 'sbk.edge.boot-confirmation' and request['version'] == 1
                if session is None: session = request['session']
                sequence += 1
                assert request['session'] == session and request['sequence'] == sequence
                assert request['boot'] == self.state['admission']['binding']['boot']
                now = time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000000
                assert request['issued']['monotonic_ms'] <= now < request['deadline_ms']
                budget = request['deadline_ms'] - request['issued']['monotonic_ms']
                assert 0 < budget <= self.state.get('operation_budget_ms', 500)
                self.state.setdefault('request_budgets', []).append(budget)
                response = {'format': request['format'], 'version': 1, 'kind': 'response',
                    'session': session, 'sequence': sequence, 'method': request['method'], 'observation': None, 'action': None}
                if request['method'] == 'inspect':
                    a = self.state['admission']
                    no_effect = self.state.get('no_effect', False)
                    if no_effect: response['version'] = 2
                    response['observation'] = {'binding': a['binding'], 'policy': a['policy'], 'begin': a['begin'],
                        'current_boot': a['binding']['boot'], 'operation': self.state['operation'] if self.state['receipt'] or no_effect else '0' * 32,
                        'sampled_ms': now, 'max_attempts': 3, 'phase': 6 if no_effect else 3 if self.state['receipt'] else 1,
                        'admitted': True, 'rollback_permitted': False}
                else:
                    assert request['method'] == 'confirm' and request['binding'] == self.state['admission']['binding']
                    assert not self.state.get('no_effect'), 'terminal outcome must not dispatch again'
                    assert request['operation'] != '0' * 32
                    if self.state.get('require_full_confirm_window'):
                        assert budget == self.state.get('operation_budget_ms', 500), 'confirmation must have its full original budget'
                    self.state['confirms'] += 1
                    assert self.state['operation'] in (None, request['operation'])
                    self.state['operation'] = request['operation']
                    if self.state['confirm_receipt']: self.state['receipt'] = True
                    if self.state.get('unchanged_on_confirm'): self.state['no_effect'] = True
                    if self.state.get('confirmation_delay_ms'):
                        time.sleep(self.state['confirmation_delay_ms'] / 1000)
                        assert time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000000 < request['deadline_ms']
                    if self.state.get('post_effect_reply_delay_ms'):
                        # Synthetic effect/receipt above happened in the original
                        # window. Only its reply is delayed; no deadline renewal.
                        time.sleep(self.state['post_effect_reply_delay_ms'] / 1000)
                        assert time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000000 >= request['deadline_ms']
                    if self.state.get('drop_reply'):
                        self.server.shutdown(socket.SHUT_RDWR)
                        break
                    response['action'] = 1  # accepted ACK only; inspect owns receipt.
                self.server.send(json.dumps(response, separators=(',', ':')).encode())
        except BaseException as error:
            if not self.stopping.is_set(): self.failure = error

    def stop(self):
        try:
            super().stop()
        finally:
            self.stopping.set()
            try: self.server.shutdown(socket.SHUT_RDWR)
            except OSError: pass
            self.worker.join(timeout=2)
            self.server.close()
            assert not self.worker.is_alive(), 'synthetic authority thread still live'
            if self.failure: raise self.failure


@unittest.skipUnless(os.geteuid() == 0 and os.getegid() == 0, 'isolated Root credential fixture')
class ConfirmationChannelProcess(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='sbk-confirmation-channel-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name); self.root.chmod(0o755)
        prepared = admission(baseline.snapshot(1)['services'], 'b' * 64, probation=500)
        prepared['binding']['slot'] = 'B'
        self.state = {'admission': prepared, 'operation': None, 'receipt': False,
                      'confirm_receipt': True, 'confirms': 0}
        self.sequence = 0

    def start(self, enroll=True):
        client = Bridge(self.root, self.state, enroll)
        self.addCleanup(client.stop)
        return client

    def send(self, client, unhealthy=False):
        self.sequence += 1; value = baseline.snapshot(self.sequence)
        if unhealthy: value['services']['runtime']['health']['checks']['telemetry_good'] = False
        return client.send(value)

    def until(self, client, predicate, duration=5):
        end = time.monotonic() + duration
        while True:
            value = self.send(client)
            if predicate(value): return value
            self.assertLess(time.monotonic(), end, value)
            time.sleep(0.05)

    def test_main_health_confirm_requires_receipt_and_actual_owner_journal(self):
        client = self.start()
        result = self.until(client, lambda x: x['phase'] == 3)
        self.assertFalse(result['development_file_backend'])
        self.assertEqual((self.state['confirms'], result['confirm_calls'], result['journal_phase']), (1, 1, 3))
        self.assertEqual(client.journal_record()['trial']['operation'], self.state['operation'])
        self.assertFalse((self.root / 'backend').exists())

    def test_generation_budget_covers_a_slow_valid_reply_without_window_renewal(self):
        self.state.update(operation_budget_ms=1000, confirmation_delay_ms=600, require_full_confirm_window=True)
        client = self.start()
        result = self.until(client, lambda x: x['phase'] == 3)
        self.assertEqual((self.state['confirms'], result['confirm_calls']), (1, 1))
        self.assertIn(1000, self.state['request_budgets'])

    def test_late_ack_reconciles_fresh_receipt_without_reconnect_or_second_confirm(self):
        self.state.update(operation_budget_ms=1000, post_effect_reply_delay_ms=1800, require_full_confirm_window=True)
        client = self.start()
        result = self.until(client, lambda x: x['phase'] == 3)
        self.assertIsNone(client.child.poll())
        self.assertEqual((self.state['confirms'], result['confirm_calls'], result['journal_phase']), (1, 1, 3))
        self.assertEqual(client.journal_record()['trial']['operation'], self.state['operation'])
        self.assertIn(1000, self.state['request_budgets'])

    def test_late_accepted_ack_alone_leaves_intent_pending(self):
        self.state.update(operation_budget_ms=1000, post_effect_reply_delay_ms=1800,
                          require_full_confirm_window=True, confirm_receipt=False)
        client = self.start()
        pending = self.until(client, lambda _: self.state['confirms'] == 1)
        self.assertIsNone(client.child.poll())
        self.assertNotEqual(pending['phase'], 3)
        self.assertEqual(client.journal_record()['trial']['phase'], 2)
        self.state['receipt'] = True
        result = self.until(client, lambda x: x['phase'] == 3)
        self.assertEqual((self.state['confirms'], result['confirm_calls']), (1, 1))

    def test_out_of_contract_request_budget_is_rejected_before_dispatch(self):
        for value in (9, 1001):
            with self.subTest(value=value):
                self.state['operation_budget_ms'] = value
                with self.assertRaises(EOFError): Bridge(self.root / str(value), self.state)
                self.assertEqual(self.state['confirms'], 0)

    def test_duplicate_or_valued_full_window_flags_are_rejected_before_dispatch(self):
        for index, options in enumerate((['--require-full-confirm-window'] * 2, ['--require-full-confirm-window=1'])):
            with self.subTest(options=options):
                self.state.update(operation_budget_ms=1000, confirmation_options=options)
                with self.assertRaises(EOFError): Bridge(self.root / ('bad-full-' + str(index)), self.state, enroll=False)
                self.assertEqual(self.state['confirms'], 0)

    def test_private_journal_bootstrap_requires_readable_root_owned_ancestors(self):
        parent = self.root / 'root-scope'
        parent.mkdir(mode=0o711)
        # Kernel credentials and the first inspect are valid, but DurableFiles
        # must fail closed when a Root-owned ancestor cannot be opened for read.
        with self.assertRaisesRegex(EOFError, 'update_lab_root'):
            Bridge(parent / 'boot', self.state)
        self.assertEqual(self.state['confirms'], 0)
        parent.chmod(0o755)
        client = Bridge(parent / 'boot', self.state)
        self.addCleanup(client.stop)
        self.assertEqual(client.send('status')['phase'], 1)
        directory = client.dirs[1].stat()
        lock = (client.dirs[1] / 'owner.lock').stat()
        self.assertEqual((directory.st_uid, directory.st_gid, directory.st_mode & 0o777), (UID, UID, 0o700))
        self.assertEqual((lock.st_uid, lock.st_gid, lock.st_mode & 0o777), (UID, UID, 0o600))
        self.assertEqual(self.state['confirms'], 0)

    def test_unhealthy_reports_do_not_dispatch_until_new_probation(self):
        client = self.start()
        for _ in range(12):
            self.assertNotEqual(self.send(client, unhealthy=True)['phase'], 3)
            time.sleep(0.06)
        self.assertEqual(self.state['confirms'], 0)
        start = time.monotonic()
        self.until(client, lambda x: x['phase'] == 3)
        self.assertGreaterEqual(time.monotonic() - start, 0.49)
        self.assertEqual(self.state['confirms'], 1)

    def test_accepted_ack_without_readback_cannot_confirm(self):
        self.state['confirm_receipt'] = False
        client = self.start()
        pending = self.until(client, lambda _: self.state['confirms'] == 1)
        self.assertNotEqual(pending['phase'], 3)
        self.assertEqual(client.journal_record()['trial']['phase'], 2)
        self.state['receipt'] = True
        result = self.until(client, lambda x: x['phase'] == 3)
        self.assertEqual(self.state['confirms'], 1)
        self.assertEqual(result['operation'], self.state['operation'])

    def test_lost_reply_resume_reconciles_without_second_dispatch(self):
        self.state['drop_reply'] = True
        client = self.start()
        with self.assertRaises(EOFError): self.until(client, lambda x: x['phase'] == 3)
        self.assertEqual(client.child.wait(timeout=2), 4)
        self.assertEqual(client.journal_record()['trial']['phase'], 2)
        client.stop()
        self.state['drop_reply'] = False
        resumed = self.start(enroll=False)
        result = resumed.send('status')
        self.assertEqual((result['phase'], result['journal_phase'], result['confirm_calls']), (3, 3, 0))
        self.assertEqual(self.state['confirms'], 1)

    def test_closed_health_source_stops_without_dispatch(self):
        client = self.start()
        client.child.stdin.close()
        self.assertEqual(client.child.wait(timeout=2), 0)
        self.assertEqual(self.state['confirms'], 0)

    def test_terminal_unchanged_outcome_resumes_twice_without_success_or_regrant(self):
        self.state.update(confirm_receipt=False, drop_reply=True)
        client = self.start()
        with self.assertRaises(EOFError): self.until(client, lambda x: x['phase'] == 3)
        self.assertEqual(client.child.wait(timeout=2), 4)
        saved = (client.dirs[1] / 'trial-state.json').read_bytes()
        client.stop(); self.state.update(drop_reply=False, no_effect=True)
        for _ in range(2):
            resumed = self.start(enroll=False)
            result = resumed.send('status')
            self.assertEqual((result['phase'], result['journal_phase'], result['confirm_calls']), (8, 2, 0))
            for _ in range(3): self.assertEqual(self.send(resumed)['phase'], 8)
            self.assertEqual((resumed.dirs[1] / 'trial-state.json').read_bytes(), saved)
            self.assertEqual(self.state['confirms'], 1)
            resumed.stop()

    def test_live_terminal_unchanged_outcome_wins_over_accepted_ack(self):
        self.state.update(confirm_receipt=False, unchanged_on_confirm=True)
        client = self.start(); result = self.until(client, lambda x: x['phase'] == 8)
        self.assertEqual((result['journal_phase'], result['confirm_calls'], self.state['confirms']), (2, 1, 1))
        self.assertFalse(self.state['receipt'])
        for _ in range(3): self.assertEqual(self.send(client)['phase'], 8)


if __name__ == '__main__':
    if os.geteuid() != 0 or os.getegid() != 0: sys.exit(77)
    unittest.main()
