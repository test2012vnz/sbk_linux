#!/usr/bin/env python3
"""Private HTTPS staging receiver and QEMU driver for OTA-T15."""
import argparse
from contextlib import closing
import hashlib
import hmac
import http.server
import importlib.util
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import sqlite3
import ssl
import subprocess
import sys
import threading

from ota_uboot_lab import ENV_BYTES, MIB, decode_environment, sha

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'tests/integration'))
from gateway_ota_reporting_lab import ADDRESS, BODY_LIMIT, PHASES, PORT, strict_json, validate_event, wire


def require(value, message):
    if not value:
        raise ValueError(message)


def store(path):
    db = sqlite3.connect(path, timeout=2)
    db.execute('PRAGMA synchronous=FULL')
    db.executescript('''
        CREATE TABLE IF NOT EXISTS events
            (id TEXT PRIMARY KEY, device TEXT, job TEXT, phase INTEGER, body BLOB, UNIQUE(device,job,phase));
        CREATE TABLE IF NOT EXISTS jobs
            (device TEXT, job TEXT, release TEXT, phase INTEGER, PRIMARY KEY(device,job));
        CREATE TABLE IF NOT EXISTS delivery
            (sequence INTEGER PRIMARY KEY, id TEXT, outcome TEXT);
    ''')
    return db


def receive(path, body, device):
    require(len(body) <= BODY_LIMIT, 'oversized report')
    event = strict_json(body)
    validate_event(event, device)
    require(body == wire(event), 'noncanonical report')
    phase = PHASES.index(event['phase'])
    stream = (device, event['job'])
    with closing(store(path)) as db, db:
        db.execute('BEGIN IMMEDIATE')
        event_id = event['id']
        current = db.execute('SELECT id,body FROM events WHERE device=? AND job=? AND phase=?',
                             (*stream, phase)).fetchone()
        if current is None:
            previous = db.execute('SELECT release,phase FROM jobs WHERE device=? AND job=?',
                                  stream).fetchone()
            require(phase == 0 if previous is None else previous[0] == event['release_sha256']
                    and previous[1] < phase, 'unexpected job result order or release')
            require(db.execute('SELECT count(*) FROM events').fetchone()[0] < 3, 'bounded LAB event count')
            db.execute('INSERT INTO events VALUES (?,?,?,?,?)', (event_id, *stream, phase, body))
            db.execute('INSERT INTO jobs VALUES (?,?,?,?) ON CONFLICT(device,job) DO UPDATE SET phase=excluded.phase',
                       (*stream, event['release_sha256'], phase))
            outcome = 'commit_ack_dropped'
        else:
            require(current == (event_id, body), 'conflicting event replay')
            outcome = 'duplicate_acked'
        require(db.execute('SELECT count(*) FROM delivery').fetchone()[0] < 32, 'bounded LAB delivery count')
        db.execute('INSERT INTO delivery(id,outcome) VALUES (?,?)', (event_id, outcome))
    return event_id, outcome


class Receiver(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        if self.path != '/v1/ota/results':
            self.send_error(404)
            return
        if not hmac.compare_digest(self.headers.get('Authorization', ''), 'Bearer ' + self.server.token):
            self.send_error(403)
            return
        try:
            self.connection.settimeout(3)
            length = self.headers.get('Content-Length', '')
            require(length.isascii() and length.isdecimal() and len(length) <= 4
                    and 0 < int(length) <= BODY_LIMIT
                    and self.headers.get('Content-Type') == 'application/json'
                    and self.headers.get('Transfer-Encoding') is None, 'bounded report headers')
            body = self.rfile.read(int(length))
            require(len(body) == int(length), 'incomplete report')
            event_id, outcome = receive(self.server.db, body, self.server.device)
        except (ValueError, KeyError, TypeError, TimeoutError, sqlite3.Error):
            self.send_error(400)
            return
        if outcome == 'commit_ack_dropped':
            # Closing this connection occurs only after the SQLite commit returned.
            self.close_connection = True
            return
        ack = wire({'id': event_id, 'committed': True})
        self.send_response(200)
        self.send_header('Content-Length', str(len(ack)))
        self.send_header('Content-Type', 'application/json')
        self.end_headers()
        self.wfile.write(ack)


class Staging:
    def __init__(self, output):
        self.device = secrets.token_hex(16)
        self.token = secrets.token_hex(32)
        self.db = output / 'receiver.sqlite'
        self.ca = output / 'receiver.pem'
        self.key = output / 'receiver.key'
        subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1',
                        '-keyout',self.key,'-out',self.ca,'-subj','/CN=RL10-QEMU-Reporting-LAB',
                        '-addext','subjectAltName=IP:' + ADDRESS,
                        '-addext','basicConstraints=critical,CA:TRUE'],
                       check=True, capture_output=True, timeout=30)
        with closing(store(self.db)):
            pass
        self.http = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Receiver)
        self.http.db, self.http.device, self.http.token = self.db, self.device, self.token
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.minimum_version = ssl.TLSVersion.TLSv1_2
        tls.load_cert_chain(self.ca, self.key)
        self.http.socket = tls.wrap_socket(self.http.socket, server_side=True, do_handshake_on_connect=False)
        self.port = self.http.server_address[1]
        self.thread = threading.Thread(target=self.http.serve_forever)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.stop()

    def stop(self):
        if self.thread.is_alive():
            self.http.shutdown()
            self.thread.join(timeout=5)
        self.http.server_close()
        require(not self.thread.is_alive(), 'staging receiver did not stop')

    def stage(self, payload):
        inputs = {
            'gateway_ota_reporting_lab.py': (REPO / 'tests/integration/gateway_ota_reporting_lab.py').read_bytes(),
            'rl10-reporting-ca.pem': self.ca.read_bytes(),
            'rl10-reporting.json': wire(dict(version=1, device=self.device, token=self.token,
                                            ca_sha256=sha(self.ca))),
        }
        self.stage_files(payload, inputs)

    @staticmethod
    def stage_files(payload, inputs):
        manifest = payload / 'harness.json'
        before = strict_json(manifest.read_bytes())
        for name, content in inputs.items():
            target = payload / name
            if target.is_file() and not target.is_symlink():
                target.unlink()
            with target.open('xb') as stream:
                stream.write(content)
            target.chmod(0o400)
            before['files'][name] = {'sha256': hashlib.sha256(content).hexdigest(), 'bytes': len(content)}
        manifest.unlink()
        with manifest.open('xb') as stream:
            stream.write(wire(before))
        manifest.chmod(0o400)

    def netdev_option(self, guest_port=PORT):
        script = str(Path(__file__).resolve())
        require(re.fullmatch(r'/[a-zA-Z0-9_./-]+', script), 'canonical staging bridge path')
        return f',guestfwd=tcp:{ADDRESS}:{guest_port}-cmd:/usr/bin/python3 -B {script} --bridge {self.port}'

    def readback(self):
        with closing(store(self.db)) as db:
            return {'events': [strict_json(row[0]) for row in db.execute('SELECT body FROM events ORDER BY phase')],
                    'delivery': [dict(id=row[0], outcome=row[1]) for row in
                                 db.execute('SELECT id,outcome FROM delivery ORDER BY sequence')],
                    'jobs': [dict(device=row[0], job=row[1], release_sha256=row[2], phase=PHASES[row[3]])
                             for row in db.execute('SELECT * FROM jobs ORDER BY device,job')]}


class CloudLab:
    def __init__(self, receiver, control):
        self.receiver = receiver
        self.control = control
        self.cloud_stopped = False

    def netdev_option(self):
        return self.receiver.netdev_option() + self.control.netdev_option(PORT + 1)

    def stage(self, payload):
        Staging.stage_files(payload, {
            'gateway_ota_reporting_lab.py': (REPO/'tests/integration/gateway_ota_reporting_lab.py').read_bytes(),
            'rl10-cloud-ca.pem': self.receiver.ca.read_bytes(),
            'rl10-cloud-control-ca.pem': self.control.ca.read_bytes(),
            'rl10-cloud-lab.json': wire(dict(version=1, device=self.receiver.device, token=self.receiver.token,
                ca_sha256=sha(self.receiver.ca), control_ca_sha256=sha(self.control.ca))),
        })

    def stop_cloud(self, binding):
        observed = self.receiver.readback()
        rows = observed['events']
        delivery = observed['delivery']
        require(len(rows) == 1 and all(rows[0][key] == binding[key] for key in ('id', 'job')) and
                rows[0]['phase'] == 'installed' and not self.cloud_stopped and len(delivery) >= 2 and
                delivery[0]['outcome'] == 'commit_ack_dropped' and
                all(row['outcome'] == 'duplicate_acked' for row in delivery[1:]) and
                all(row['id'] == binding['id'] for row in delivery),
                'Cloud outlet must prove the installed receipt before stopping')
        self.receiver.stop()
        self.cloud_stopped = True


def bridge(port):
    require(1024 < port < 65536, 'bounded local staging port')
    with socket.create_connection(('127.0.0.1', port), timeout=5) as peer:
        def forward_input():
            try:
                while chunk := os.read(0, 16384):
                    peer.sendall(chunk)
                peer.shutdown(socket.SHUT_WR)
            except OSError:
                pass
        threading.Thread(target=forward_input, daemon=True).start()
        try:
            while chunk := peer.recv(16384):
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
        except OSError:
            pass


def load_module(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def read(path):
    return strict_json(path.read_bytes())


def launch_cloud(parent, root):
    require(parent.resolve() == parent and root.resolve() == root and Path('/var/tmp') in root.parents,
            'private isolated Cloud VM root required')
    root.mkdir(mode=0o700)
    receiver, control, trial = [root/name for name in ('receiver', 'control', 'trial')]
    for path in (receiver, control):
        path.mkdir(mode=0o700)
    prepare = load_module(REPO/'tools/qemu/prepare-rl10-cp2.py')
    cow = load_module(REPO/'tools/qemu/run-rl09-cow-lab.py')
    checker = load_module(REPO/'tools/qemu/verify-rl10-cp2.py')
    prepare.fork(parent, trial, activated=True)
    with Staging(receiver) as cloud, Staging(control) as wan:
        cow.target_health_probe(trial, cloud=CloudLab(cloud, wan))
        require(not wan.readback()['events'], 'WAN control must not receive Cloud reporting')
        cloud_event, = cloud.readback()['events']
    report = read(trial/'target-health-report.json')
    root_result = report['health']['root_result']
    deadline = root_result['deadline_ms'] - root_result['issued_ms']
    require(deadline == 1000, 'Cloud outage changed the one-second Root deadline')
    install = read(trial/'install-report.json')
    verified = checker.audit_health(trial, 'B', report, install['images_sha256'], parent/'envstore.img')
    witness = read(trial/'cold-rl10-cloud.json')
    require(witness['confirmed']['boot'] == verified['boot'] and
            witness['positive']['id'] == cloud_event['id'], 'Cloud outage readback belongs to a different boot')
    cow.write(root/'cloud-outage-result.json', {'cloud': witness, 'offline': verified, 'deadline_ms': deadline}, 0o600)


def launch(parent, root):
    require(parent.resolve() == parent and root.resolve() == root and Path('/var/tmp') in root.parents,
            'private isolated VM root required')
    root.mkdir(mode=0o700)
    cow = load_module(REPO / 'tools/qemu/run-rl09-cow-lab.py')
    prepare = load_module(REPO / 'tools/qemu/prepare-rl10-cp2.py')
    signed_runner = load_module(REPO / 'tools/qemu/run-ota-signed-install-lab.py')
    trial, cold, fallback, reboot = [root / name for name in ('trial', 'cold', 'fallback', 'reboot')]
    with Staging(root) as server:
        prepare.fork(parent, trial, activated=True)
        cow.target_health_probe(trial, reporting=server)
        require(not server.readback()['events'], 'receiver saw an event with WAN down')
        cow.confirmed_cold_probe(trial, cold, reporting=server)
        before = server.readback()
        require([row['phase'] for row in before['events']] == ['installed', 'confirmed'],
                'reboot did not deliver installed and confirmed')
        cow.confirmed_cold_probe(cold, fallback, fallback=True, reporting=server)
        require(server.readback() == before, 'fallback report crossed disabled WAN')
        recover_fallback(cow, signed_runner, fallback, reboot, server)
        result = server.readback()
        verify_delivery(root, result, read)
        result['offline'] = verify_ota_journals(parent, trial, cold, fallback, result['events'])
        cow.write(root / 'server-readback.json', result, 0o600)
    require(all(sha(parent / name) == digest for name, digest in
                read(trial / 'rl10-activation-parent.json')['sha256'].items()), 'activated source changed')


def verify_delivery(root, result, read_json):
    events = result['events']
    require([row['phase'] for row in events] == list(PHASES) and [row['phase'] for row in result['jobs']]
            == ['rolled_back'], 'server did not commit all three OTA outcomes in order')
    expected = []
    for row in events:
        expected.extend(dict(id=row['id'], outcome=outcome)
                        for outcome in ('commit_ack_dropped','duplicate_acked'))
    require(result['delivery'] == expected, 'expected one commit and one retry for each event')
    for origin, recovered, phases in (
        (root/'trial/cold-rl10-reporting.json', root/'cold/cold-rl10-reporting.json', PHASES[:2]),
        (root/'fallback/cold-5-rl10-reporting.json', root/'reboot/cold-rl10-reporting.json', PHASES[2:])):
        down, up = read_json(origin), read_json(recovered)
        ids = [row['id'] for row in events if row['phase'] in phases]
        require(down['boot'] != up['boot'] and down['begin']['pending'] == up['begin']['pending'] == ids
                and [row['id'] for row in down['lost']] == ids
                and [row['id'] for row in up['lost']] == ids and [row['id'] for row in up['acks']] == ids
                and down['links'] == [False] and up['links'] == [False, True],
                'WAN/reboot/ACK evidence not bound to exact queued events')


def verify_ota_journals(parent, trial, cold, fallback, events):
    checker = load_module(REPO / 'tools/qemu/verify-rl10-cp2.py')
    signed = read(parent / 'signed.json')
    images = {'A': signed['A0']['image_sha256'], 'B': signed['B1']['image_sha256']}
    install = read(parent / 'install-report.json')
    phase, = [row for row in install['phases'] if row['phase'] == 'install']
    require(install['signed_install_tested'] is True and install['activation_tested'] is True
            and phase['root_result']['receipt']['outcome'] == 'installed'
            and phase['root_result']['receipt']['observed']['target_sha256'] == images['B']
            and install['job'] == events[0]['job'], 'installed outcome differs from audited parent')
    result = {}
    for name, folder, slot, report, reference, event in (
        ('confirmed', trial, 'B', 'target-health-report.json', parent, events[1]),
        ('rolled_back', fallback, 'A', 'fallback-report.json', cold, events[2])):
        target = read(folder / report)
        row = checker.audit_health(folder, slot, target, images, reference / 'envstore.img')
        require(event['receipt_boot'] == row['boot'], 'server event references a different OTA boot')
        def receipt_hash(shadow):
            _, records = checker.read_records(shadow)
            return checker.digest(records['healthy-' + row['operation'] + '-receipt.json'].encode())
        _, digest = checker.replay_readonly(folder / 'state.ext4', receipt_hash)
        require(digest == event['proof_sha256'], 'server proof differs from committed receipt bytes')
        result[name] = row
    return result


def recover_fallback(cow, runner, source, output, server):
    prepared = read(source / 'inputs.json')
    settings = read(source / 'settings.json')
    original = read(source / 'fallback-report.json')
    paths = [Path(prepared['envstore'])] + [Path(row['file']) for row in prepared['disks']]
    require(all(path.parent == source and not path.is_symlink() and path.is_file() for path in paths),
            'canonical stopped fallback snapshot')
    hashes = {path: sha(path) for path in paths}
    output.mkdir(mode=0o700)
    for path in paths:
        subprocess.run(['cp','--reflink=auto','--sparse=always','--',path,output/path.name], check=True)
        require(sha(output / path.name) == hashes[path], 'fallback snapshot copy changed')
    nor = output / Path(prepared['envstore']).name
    prepared['envstore'] = str(nor)
    for row in prepared['disks']:
        row['file'] = str(output / Path(row['file']).name)
    payload = output / 'payload-stage'
    shutil.copytree(source / 'payload-stage', payload)
    cow.stage_helpers(payload, reporting=server)
    cow.write(payload / 'scenario.json', {'mode':'reporting-recovery','job':1})
    payload_image = Path(next(row['file'] for row in prepared['disks'] if row['name'] == 'payload'))
    payload_image.unlink()
    cow.image(output, 'payload', payload, 512 * MIB)
    with nor.open('rb') as f:
        environment = decode_environment(f.read(ENV_BYTES))
        tail = hashlib.file_digest(f, 'sha256').hexdigest()
    host = Path(prepared['qemu']).parents[2]
    prepared.update(gateway_clock_model=settings['gateway_clock_model'], gateway_boot=True,
                    gateway_clock_sleep=settings['gateway_clock_sleep'], candidate_reader_gate=True,
                    environment=dict(os.environ, LD_LIBRARY_PATH=str(host/'usr/lib/x86_64-linux-gnu')+':'+str(host/'lib/x86_64-linux-gnu')),
                    reporting_lab=server, reporting_mode='recover')
    result = runner.exercise(output, prepared, cold=True, generation=True)
    with nor.open('rb') as f:
        after = decode_environment(f.read(ENV_BYTES))
        require(tail == hashlib.file_digest(f, 'sha256').hexdigest(), 'fallback replay changed protected NOR')
    require(result['selections'] == ['SBK_BOOT_SELECTION slot=A A=2 B=0']
            and environment['BOOT_A_LEFT'] == '3' and after == (environment | {'BOOT_A_LEFT': '2'})
            and environment['SBK_HEALTH_OP'] == original['health']['operation']
            and all(sha(path) == hashes[path] for path in paths)
            and all(sha(output / path.name) == hashes[path] for path in paths if path.name.startswith('active-')),
            'reboot and reporting changed protected NOR or the signed slots')
    cow.write(output / 'reporting-recovery-result.json', result, 0o600)


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bridge', type=int)
    parser.add_argument('--parent', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--cloud-outage', action='store_true')
    args = parser.parse_args()
    if args.bridge is not None and args.parent is None and args.output is None and not args.cloud_outage:
        bridge(args.bridge)
    elif args.bridge is None and args.parent is not None and args.output is not None:
        (launch_cloud if args.cloud_outage else launch)(args.parent, args.output)
    else:
        parser.error('provide either --bridge or --parent and --output')


if __name__ == '__main__':
    main()
