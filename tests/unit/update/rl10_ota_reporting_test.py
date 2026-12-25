"""OTA-T15 LAB durable receiver and outbox regressions."""
from contextlib import closing
import http.client
from pathlib import Path
import socket
import ssl
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO / 'tools/qemu'), str(REPO / 'tests/integration')]
import gateway_ota_reporting_lab as guest
import rl10_ota_reporting_lab as staging


DEVICE = 'a' * 32


def event(phase, proof='c' * 64):
    return guest.report_event(DEVICE, 'b'*32, 'd'*64, phase, 'A' if phase == 'rolled_back' else 'B', 'e'*32, proof)


class Reporting(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.db = self.root / 'receiver.sqlite'

    def receive(self, value):
        return staging.receive(self.db, guest.wire(value), DEVICE)

    def receiver_rows(self):
        with closing(staging.store(self.db)) as db:
            return db.execute('SELECT COUNT(*) FROM events').fetchone()[0], db.execute('SELECT phase FROM jobs').fetchall()

    def test_one_commit_and_application_ack_for_each_exact_replay(self):
        for phase in guest.PHASES:
            value = event(phase)
            self.assertEqual(self.receive(value), (value['id'], 'commit_ack_dropped'))
            self.assertEqual(self.receive(value), (value['id'], 'duplicate_acked'))
        self.assertEqual(self.receiver_rows(), (3, [(2,)]))
        self.assertEqual(self.receive(event('installed'))[1], 'duplicate_acked')
        self.assertEqual(self.receiver_rows(), (3, [(2,)]))

    def test_conflict_cannot_replace_an_event_or_change_its_job(self):
        start = event('installed')
        self.receive(start)
        with self.assertRaises(ValueError):
            self.receive(event('installed', '1'*64))
        with self.assertRaises(ValueError):
            self.receive(start | {'proof_sha256':'1'*64})
        self.assertEqual(self.receiver_rows(), (1, [(0,)]))

    def test_jobs_must_start_at_install_and_may_roll_back_without_confirm(self):
        with self.assertRaises(ValueError):
            self.receive(event('confirmed'))
        self.receive(event('installed'))
        self.receive(event('rolled_back'))
        with self.assertRaises(ValueError):
            self.receive(event('confirmed'))
        self.assertEqual(self.receiver_rows(), (2, [(2,)]))

    def test_reboot_and_lost_ack_reuse_exact_durable_queue(self):
        path = self.root / 'queue'
        values = [event(phase) for phase in guest.PHASES]
        with closing(guest.open_queue(path)) as db, patch.object(guest, 'emit'):
            for value in values:
                guest.enqueue(db, value, DEVICE)
            def offline(_):
                raise OSError('WAN cut')
            guest.attempt(db, offline, 'outage', '1'*32)
        with closing(guest.open_queue(path)) as db, patch.object(guest, 'emit'), patch.object(guest.time, 'sleep'):
            def send(body):
                event_id, outcome = staging.receive(self.db, body, DEVICE)
                if outcome == 'commit_ack_dropped':
                    raise http.client.RemoteDisconnected()
                return {'id': event_id, 'committed': True}
            guest.attempt(db, send, 'recover', '2'*32)
            self.assertEqual(db.execute('SELECT count(*) FROM pending WHERE acked=1').fetchone(), (3,))
        self.assertEqual(self.receiver_rows(), (3, [(2,)]))

    def test_ack_must_match_event_and_pending_survives_wrong_ack(self):
        path = self.root / 'queue'
        with closing(guest.open_queue(path)) as db, patch.object(guest, 'emit'):
            guest.enqueue(db, event('installed'), DEVICE)
            with self.assertRaises(ValueError):
                guest.attempt(db, lambda _: {'id': '0'*64, 'committed': True}, 'recover', '2'*32)
            self.assertEqual(db.execute('SELECT acked FROM pending').fetchone(), (0,))

    def test_outage_requires_transport_failure_not_ack(self):
        with closing(guest.open_queue(self.root / 'queue')) as db, patch.object(guest, 'emit'):
            value = event('installed')
            guest.enqueue(db, value, DEVICE)
            with self.assertRaises(ValueError):
                guest.attempt(db, lambda _: {'id': value['id'], 'committed': True}, 'outage', '1'*32)
            self.assertEqual(db.execute('SELECT acked FROM pending').fetchone(), (0,))

    def test_tls_authenticated_receiver_loses_first_ack_after_commit(self):
        with staging.Staging(self.root) as server:
            def post(token, trusted=True):
                context = ssl.create_default_context(cafile=server.ca if trusted else None)
                with closing(http.client.HTTPSConnection(guest.ADDRESS, guest.PORT, timeout=3,
                                                          context=context)) as client:
                    def connect():
                        raw = socket.create_connection(('127.0.0.1', server.port), timeout=3)
                        client.sock = context.wrap_socket(raw, server_hostname=guest.ADDRESS)
                    client.connect = connect
                    value = guest.report_event(server.device, 'b'*32, 'd'*64, 'installed', 'B', 'e'*32, 'c'*64)
                    client.request('POST', '/v1/ota/results', body=guest.wire(value),
                                   headers={'Authorization':'Bearer ' + token, 'Content-Type':'application/json'})
                    reply = client.getresponse()
                    return reply.status, reply.read()
            with self.assertRaises(ssl.SSLCertVerificationError):
                post(server.token, trusted=False)
            self.assertEqual(post('0'*64)[0], 403)
            self.assertEqual(server.readback()['events'], [])
            with self.assertRaises(http.client.RemoteDisconnected):
                post(server.token)
            committed, = server.readback()['events']
            status, body = post(server.token)
            self.assertEqual((status, guest.strict_json(body)),
                             (200, {'committed':True, 'id':committed['id']}))
            self.assertEqual(len(server.readback()['events']), 1)


if __name__ == '__main__':
    unittest.main()
