"""Report verified OTA receipts from the isolated B1 QEMU scenario."""
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import socket
import sqlite3
import ssl
import stat
import struct
import subprocess
import time


ADDRESS = '192.0.2.100'
PORT = 8443
PHASES = ('installed', 'confirmed', 'rolled_back')
BODY_LIMIT = 4096
FRAME_HEADER_BYTES = 80
HEALTH_BANK_BYTES = 1024 * 1024 + FRAME_HEADER_BYTES
CONFIG = Path('/payload/rl10-reporting.json')
STATE = Path('/state/rl10-reporting')
ROOT = Path('/state/cow')
WAN_MAC = '52:54:00:ab:00:01'


def need(condition, message):
    if not condition:
        raise ValueError(message)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def wire(value):
    return json.dumps(value, sort_keys=True, separators=(',', ':')).encode()


def strict_json(raw):
    def pairs(entries):
        result = dict(entries)
        need(len(result) == len(entries), 'duplicate JSON field')
        return result
    return json.loads(raw, object_pairs_hook=pairs)


def hex_id(value, length):
    return isinstance(value, str) and len(value) == length and re.fullmatch('[0-9a-f]+', value) is not None


def report_event(device, job, release, phase, slot, boot, proof):
    event = dict(version=1, device=device, job=job, generation=1, release_sha256=release,
                 phase=phase, slot=slot, receipt_boot=boot, proof_sha256=proof)
    return event | {'id': sha(wire(event))}


def validate_event(event, device):
    need(isinstance(event, dict) and set(event) == {'version','device','job','generation','release_sha256',
         'phase','slot','receipt_boot','proof_sha256','id'}, 'unexpected report fields')
    phase = event['phase']
    need(type(event['version']) is int and event['version'] == 1 and type(event['generation']) is int
         and event['generation'] == 1 and event['device'] == device and hex_id(device, 32)
         and hex_id(event['job'], 32) and hex_id(event['release_sha256'], 64)
         and hex_id(event['receipt_boot'], 32) and hex_id(event['proof_sha256'], 64)
         and isinstance(phase, str) and phase in PHASES
         and event['slot'] == ('A' if phase == 'rolled_back' else 'B')
         and event['id'] == sha(wire({k: v for k, v in event.items() if k != 'id'})), 'invalid report binding')


def read_file(path, cap):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, 'rb') as stream:
        mark = os.fstat(stream.fileno())
        need(stat.S_ISREG(mark.st_mode) and mark.st_uid == 0 and mark.st_nlink == 1
             and 0 < mark.st_size <= cap, 'untrusted LAB input file')
        raw = stream.read(cap + 1)
        need(len(raw) == mark.st_size, 'LAB input changed')
        return raw


def mapped_records(root, release):
    reserved = root / 'record-jobs/job-22222222222222222222222222222222'
    manifest = read_file(reserved / 'manifest.json', 65536)
    index = strict_json(manifest.rstrip(b'\0'))
    scope = index['scope']
    need(index['format'] == 'sbk.edge.root-job-records' and index['version'] == 1
         and (scope['job'], scope['generation'], scope['source'], scope['target'], scope['release_sha256'])
         == ('b' * 32, 1, 'A', 'B', release) and 1 <= len(index['specs']) <= 126, 'wrong install reservation')
    wanted = {'install-1-intent.json', 'install-1-receipt.json'}
    found = {}
    for number, spec in enumerate(index['specs']):
        if not spec['key'].startswith('journal') or not spec['key'][7:].isdigit():
            continue
        raw = read_file(reserved / f'r{number:03}.bin', 65536)
        if not any(raw):
            continue
        row, count = struct.unpack('>II', raw[8:16])
        payload = raw[80:80 + count]
        need(raw[:8] == b'SBKJR001' and row == number and 2 < count <= spec['max_payload']
             and len(payload) == count and not any(raw[80 + count:])
             and raw[16:48] == hashlib.sha256(manifest.rstrip(b'\0')).digest()
             and raw[48:80] == hashlib.sha256(payload).digest(), 'damaged install envelope')
        name_bytes = int.from_bytes(payload[:2], 'big')
        need(0 < name_bytes <= 128 and 2 + name_bytes < len(payload), 'damaged record name')
        name = payload[2:2 + name_bytes].decode('ascii')
        if name in wanted:
            need(name not in found, 'duplicate install proof')
            found[name] = payload[2 + name_bytes:]
    need(set(found) == wanted, 'missing durable install proof')
    return found['install-1-intent.json'], found['install-1-receipt.json']


def install_event(root, device, release):
    intent_bytes, receipt_bytes = mapped_records(root, release['manifest_sha256'])
    intent = strict_json(intent_bytes)
    receipt = strict_json(receipt_bytes)
    observed = receipt['observed']
    need(intent['format'] == 'sbk.edge.qemu.install-intent' and intent['version'] == 1
         and receipt['format'] == 'sbk.edge.qemu.install-receipt' and receipt['version'] == 1
         and intent['job'] == 'b' * 32 and receipt['generation'] == intent['generation'] == 1
         and receipt['outcome'] == 'installed' and receipt['intent_sha256'] == sha(intent_bytes)
         and intent['bundle_sha256'] == release['bundle_sha256']
         and intent['release_sha256'] == release['manifest_sha256']
         and (intent['source_slot'], intent['target_slot'], observed['running_slot']) == ('A', 'B', 'A')
         and observed['image_bytes'] == intent['image_bytes'] and observed['target_sha256'] == intent['candidate_sha256']
         and observed['source_sha256'] == intent['source_sha256'], 'unverified install receipt')
    return report_event(device, intent['job'], intent['release_sha256'], 'installed', 'B',
                        observed['boot'].replace('-', ''), sha(receipt_bytes))


def frame(path, magic):
    raw = read_file(path, HEALTH_BANK_BYTES)
    size = int.from_bytes(raw[8:16], 'little')
    body = raw[FRAME_HEADER_BYTES:FRAME_HEADER_BYTES + size]
    need(raw[:8] == magic and 0 < size == len(body) and sha(body).encode() == raw[16:FRAME_HEADER_BYTES]
         and not any(raw[FRAME_HEADER_BYTES + size:]), 'invalid rolling journal frame')
    return strict_json(body), sha(body)


def health_event(root, device, installed, health, phase):
    slot = 'B' if phase == 'confirmed' else 'A'
    operation = health['operation']
    boot = health['boot']
    result = health['root_result']
    need(hex_id(operation, 32) and hex_id(boot, 32) and health['generation'] == 1
         and health['slot'] == slot and health['updater_receipt']['reason'] == 12
         and result['event'] == 'uboot_scoped_confirmation' and result['job'] == installed['job']
         and result['operation'] == operation and result['effect_dispatches'] == 1
         and result['deadline_ms'] - result['issued_ms'] == 1000, 'not a verified health result')
    journal = root / 'health-windows/job-b'
    head, _ = frame(journal / 'head.bin', b'SBKHWHD1')
    need(head['bank'] in (0, 1), 'invalid selected bank')
    bank, digest = frame(journal / ('bank-a.bin', 'bank-b.bin')[head['bank']], b'SBKHWN01')
    need(head['sha256'] == digest and head['revision'] == bank['revision'], 'uncommitted journal bank')
    records = dict(bank['records'])
    if bank['checkpoint']:
        for key, value in strict_json(bank['checkpoint'])['witnesses'].items():
            need(key not in records or records[key] == value, 'conflicting checkpoint witness')
            records[key] = value
    prefix = 'healthy-' + operation
    intent_raw = records[prefix + '-intent.json'].encode()
    receipt_raw = records[prefix + '-receipt.json'].encode()
    intent, receipt = strict_json(intent_raw), strict_json(receipt_raw)
    plan = strict_json(records['health-plan-' + operation + '.json'])
    good = plan['expected_last_good']
    actual_goods = [strict_json(raw) for key, raw in records.items() if key.startswith('last-good-')]
    need(actual_goods.count(good) == 1 and receipt['operation'] == intent['operation'] == good['operation'] == operation
         and receipt['boot'].replace('-', '') == intent['boot'].replace('-', '') == boot
         and receipt['action'] == intent['action'] == 'rauc-healthy-' + slot
         and receipt['after'] == intent['after'] == good['nor']['sector_sha256'] == result['readback_sha256']
         and receipt['context'] == intent['context'] and receipt['child_quiesced'] is True
         and receipt['effect_dispatches'] == 1 and good['health_intent_sha256'] == sha(intent_raw)
         and good['health_receipt_sha256'] == sha(receipt_raw), 'missing exact terminal health proof')
    return report_event(device, installed['job'], installed['release_sha256'], phase, slot, boot, sha(receipt_raw))


def open_queue(root):
    root.mkdir(mode=0o700, exist_ok=True)
    stamp = root.lstat()
    need(stat.S_ISDIR(stamp.st_mode) and stat.S_IMODE(stamp.st_mode) == 0o700, 'untrusted outbox directory')
    path = root / 'outbox.sqlite'
    need(not path.is_symlink(), 'untrusted outbox file')
    db = sqlite3.connect(path, timeout=2)
    db.execute('PRAGMA synchronous=FULL')
    db.execute('CREATE TABLE IF NOT EXISTS pending (id TEXT PRIMARY KEY, phase INTEGER UNIQUE, body BLOB, acked INTEGER)')
    return db


def enqueue(db, event, device):
    validate_event(event, device)
    body = wire(event)
    number = PHASES.index(event['phase'])
    with db:
        current = db.execute('SELECT id,body FROM pending WHERE phase=?', (number,)).fetchone()
        if current is None:
            db.execute('INSERT INTO pending VALUES (?,?,?,0)', (event['id'], number, body))
        else:
            need(current == (event['id'], body), 'conflicting event in durable queue')
    return event['id']


def emit(event, **fields):
    print(wire({'event': event, **fields}).decode(), flush=True)


def request(context, token, body, timeout=2):
    client = http.client.HTTPSConnection(ADDRESS, PORT, timeout=timeout, context=context)
    try:
        client.request('POST', '/v1/ota/results', body=body,
                       headers={'Authorization': 'Bearer ' + token, 'Content-Type': 'application/json'})
        reply = client.getresponse()
        need(reply.status in (200, 201), 'staging receiver refused an event')
        raw = reply.read(BODY_LIMIT + 1)
        need(len(raw) <= BODY_LIMIT, 'oversized staging ACK')
        return strict_json(raw)
    finally:
        client.close()


def attempt(db, send, mode, boot, wait_link=None):
    rows = list(db.execute('SELECT id,body FROM pending WHERE acked=0 ORDER BY phase'))
    need(0 < len(rows) <= len(PHASES), 'expected durable pending report')
    emit('rl10_reporting_begin', mode=mode, boot=boot, pending=[row[0] for row in rows])
    if mode == 'recover' and wait_link is not None:
        wait_link()
    for event_id, body in rows:
        for turn in range(1 if mode == 'outage' else 8):
            try:
                reply = send(body)
            except ssl.SSLCertVerificationError:
                raise
            except (OSError, http.client.RemoteDisconnected):
                emit('rl10_reporting_transport_lost', id=event_id, boot=boot, attempt=turn + 1)
                if mode == 'outage':
                    break
                time.sleep(0.25)
                continue
            need(mode == 'recover' and set(reply) == {'id', 'committed'}
                 and reply['id'] == event_id and reply['committed'] is True, 'unexpected or mismatched application ACK')
            with db:
                db.execute('UPDATE pending SET acked=1 WHERE id=?', (event_id,))
            emit('rl10_reporting_acked', id=event_id, boot=boot, attempt=turn + 1)
            break
        else:
            raise TimeoutError('bounded reporting retries exhausted')
    pending = db.execute('SELECT count(*) FROM pending WHERE acked=0').fetchone()[0]
    need(pending == (len(rows) if mode == 'outage' else 0), 'unexpected durable pending count')
    emit('rl10_reporting_finished', mode=mode, boot=boot, pending=pending)


def run(mode, observed, proof=None):
    if not CONFIG.exists():
        return
    config = strict_json(read_file(CONFIG, BODY_LIMIT))
    need(os.geteuid() == 0 and os.uname().machine == 'aarch64'
         and set(config) == {'version','device','token','ca_sha256'}
         and config['version'] == 1 and hex_id(config['device'], 32) and hex_id(config['token'], 64),
         'explicit reporting LAB payload required')
    ca = CONFIG.with_name('rl10-reporting-ca.pem')
    need(sha(read_file(ca, 8192)) == config['ca_sha256'], 'reporting CA changed')
    context = ssl.create_default_context(cafile=str(ca))
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    matches = [entry.name for entry in Path('/sys/class/net').iterdir()
               if (entry / 'address').read_text().strip() == WAN_MAC]
    need(len(matches) == 1, 'exact reporting WAN device required')
    interface = matches[0]
    # The health fixture uses .2 while its services run. Slirp reserves .2 for
    # its virtual router. The services are stopped before the reporting hook.
    for arguments in (('addr', 'flush', 'dev', interface), ('link', 'set', interface, 'up'),
                      ('addr', 'add', '192.0.2.15/24', 'dev', interface)):
        subprocess.run(['/bin/busybox', 'ip', *arguments], check=True, timeout=5)

    def wait_link():
        for _ in range(8):
            try:
                with socket.create_connection((ADDRESS, PORT), timeout=1) as raw:
                    with context.wrap_socket(raw, server_hostname=ADDRESS):
                        return
            except ssl.SSLCertVerificationError:
                raise
            except OSError:
                time.sleep(0.25)
        raise TimeoutError('reporting WAN never became ready')

    db = open_queue(STATE)
    try:
        if mode in ('target-health', 'fallback-health'):
            release = strict_json(read_file(Path('/payload/releases.json'), 65536))['releases']['B1']
            installed = install_event(ROOT, config['device'], release)
            enqueue(db, installed, config['device'])
            phase = 'confirmed' if mode == 'target-health' else 'rolled_back'
            enqueue(db, health_event(ROOT, config['device'], installed, proof, phase), config['device'])
        need(mode in ('target-health','fallback-health','confirmed-cold-health','reporting-recovery'),
             'unapproved reporting boot mode')
        boot = observed['boot'].replace('-', '')
        attempt(db, lambda body: request(context, config['token'], body),
                'outage' if proof is not None else 'recover', boot, wait_link)
    finally:
        db.close()
