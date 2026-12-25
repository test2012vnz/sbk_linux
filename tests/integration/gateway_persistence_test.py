"""Reopen real service stores after all native owners exit; no slot/boot claim."""
import json
from contextlib import closing
import hashlib
import os
from pathlib import Path
import signal
import shutil
import socket
import sqlite3
import stat
import struct
import subprocess
import sys
import tempfile
import time
import uuid

from gateway_boot_test import launch
from gateway_permissions import stage_native_inputs, verify
from manager_polling_test import exercise, fixture_profiles
from nb03_iec104_master import Peer


class _Iec104DeadlineSocket:
    def __init__(self, connection, deadline):
        self.connection = connection
        self.deadline = deadline

    def _timeout(self):
        remaining = self.deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError('IEC104 readback deadline')
        self.connection.settimeout(remaining)

    def recv(self, size):
        self._timeout()
        return self.connection.recv(size)

    def sendall(self, data):
        self._timeout()
        self.connection.sendall(data)


def await_iec104_live_telemetry(gateway, endpoint, common_address):
    deadline = time.monotonic() + 8
    while (remaining := deadline - time.monotonic()) > 0:
        attempt_deadline = min(deadline, time.monotonic() + 2)
        try:
            with socket.create_connection(endpoint, timeout=min(remaining, 2)) as connection:
                peer = Peer(_Iec104DeadlineSocket(connection, attempt_deadline))
                peer.set_started(True)
                peer.gi(common_address)
                body = peer.asdu(20, 13)
            if (len(body) >= 14 and struct.unpack_from('<H', body, 4)[0] == common_address and
                    int.from_bytes(body[6:9], 'little') == 1 and struct.unpack_from('<fB', body, 9) == (2.5, 0) and
                    time.monotonic() < deadline):
                return
        except (TimeoutError, ConnectionError, EOFError):
            pass  # A new LAB read can retry within the original deadline.
        gateway.drain(timeout=0)
        remaining = deadline - time.monotonic()
        if remaining > 0:
            time.sleep(min(remaining, 0.1))
    raise RuntimeError('pre-OTA IEC104 live GI deadline without the expected value and quality')


def private_files(root, *, credentials=False):
    """Keep bounded private preimages in memory, never in JSON or failure output."""
    result = {}
    total = 0
    for path in root.rglob('*'):
        stamp = path.lstat()
        if stat.S_ISDIR(stamp.st_mode):
            continue
        relative = path.relative_to(root)
        if credentials and not (relative == Path('identity.json') or
                                any(part.endswith('-keys') for part in relative.parts[:-1])):
            continue
        assert stat.S_ISREG(stamp.st_mode), 'unexpected persistent entry'
        assert stamp.st_size <= (4096 if credentials else 1024 * 1024), 'persistent file bound'
        total += stamp.st_size
        assert len(result) < 128 and total <= 8 * 1024 * 1024, 'persistent inventory bound'
        result[str(relative)] = (path.read_bytes(), stamp.st_uid, stamp.st_gid,
                                 stat.S_IMODE(stamp.st_mode), stamp.st_dev, stamp.st_ino)
    assert result, 'missing persistent inventory'
    return result


def archive_state(path, *, through_sequence=None):
    stamp = path.lstat()
    assert stat.S_ISREG(stamp.st_mode) and stamp.st_uid == 21003, 'Connector archive identity'
    with closing(sqlite3.connect(path.as_uri() + '?mode=ro', uri=True, timeout=3)) as connection:
        assert connection.execute('PRAGMA integrity_check').fetchone() == ('ok',), 'archive integrity'
        station = connection.execute(
            'SELECT identity,ca,sbk_lineage_format,sbk_lineage_id,sbk_lineage_origin,sbk_lineage_operation,'
            'cursor,last_seq FROM station WHERE id=1').fetchone()
        query = 'SELECT seq,utc_ms,offset_min,valid,payload FROM sample'
        if through_sequence is None:
            rows = connection.execute(query + ' ORDER BY seq DESC LIMIT 4').fetchall()
        else:
            assert type(through_sequence) is int and through_sequence > 0
            rows = connection.execute(query + ' WHERE seq<=? ORDER BY seq DESC LIMIT 4',
                                      (through_sequence,)).fetchall()
    assert station is not None and len(rows) == 4, 'owner-written archive rows required'
    return station, rows


def witness_require(condition, message):
    if not condition:
        raise ValueError(message)


def witness_digest(value):
    raw = json.dumps(value, sort_keys=True, separators=(',', ':')).encode()
    return hashlib.sha256(raw).hexdigest()


def unique_witness_fields(pairs):
    result = {}
    for name, value in pairs:
        witness_require(name not in result, 'duplicate service witness field')
        result[name] = value
    return result


def witness_file(path, maximum, uid=0):
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    with os.fdopen(fd, 'rb') as stream:
        before = os.fstat(stream.fileno())
        witness_require(stat.S_ISREG(before.st_mode) and before.st_uid == uid and before.st_nlink == 1 and
                        not before.st_mode & 0o022 and 0 < before.st_size <= maximum,
                        'protected bounded service witness file')
        raw = stream.read(maximum + 1)
        after = os.fstat(stream.fileno())
        identity = lambda value: (value.st_dev, value.st_ino, value.st_size, value.st_mtime_ns, value.st_ctime_ns)
        witness_require(len(raw) == before.st_size and identity(before) == identity(after) ==
                        identity(path.stat(follow_symlinks=False)), 'service witness changed during read')
    return raw


def service_credential_proof(deployment):
    files = private_files(deployment, credentials=True)
    raw = hashlib.sha256(b'sbk.rl09.service-credentials.v1\0')
    for path, (contents, uid, gid, mode, _device, inode) in sorted(files.items()):
        entry = json.dumps([path, uid, gid, mode, inode, len(contents)], separators=(',', ':')).encode()
        raw.update(len(entry).to_bytes(4, 'little'))
        raw.update(entry)
        raw.update(contents)
    return {'files': len(files), 'inventory_commitment': raw.hexdigest()}


def committed_service_config(store, *, binding):
    def json_file(path):
        return json.loads(witness_file(path, 1024 * 1024, 21001), object_pairs_hook=unique_witness_fields)

    index = json_file(store / 'store.json')
    selection = json_file(store / 'bindings' / (binding + '.json'))
    witness_require(selection['binding_id'] == binding, 'service owner binding differs from its store record')
    active = selection['active']
    generation = active['generation_id']
    witness_require(len(generation) == 32 and all(ch in '0123456789abcdef' for ch in generation),
                    'canonical service store generation')
    path = store / 'generations' / generation
    witness_require(not any(directory.is_symlink() for directory in (store,store/'bindings',store/'generations',path)),
                    'real service generation directories')
    manifest_raw = witness_file(path / 'manifest.json', 128 * 1024, 21001)
    manifest = json.loads(manifest_raw, object_pairs_hook=unique_witness_fields)
    witness_require(hashlib.sha256(manifest_raw).hexdigest() == active['manifest_sha256'] and
        manifest['format'] == 'sbk.config.generation' and manifest['generation_id'] == generation and
        manifest['revision'] == active['revision'] and 0 < len(manifest['files']) <= 32,
        'active service generation manifest binding')
    files = []
    for row in manifest['files']:
        name = row['name']
        witness_require(Path(name).name == name and name not in ('.', '..'), 'service generation document name')
        content = witness_file(path / name, 1024 * 1024, 21001)
        digest = hashlib.sha256(content).hexdigest()
        witness_require(len(content) == row['bytes'] and digest == row['sha256'], 'service generation document binding')
        files.append([name, row['schema_id'], row['schema_version'], digest])
    return {'store_format': index['format_version'], 'epoch': manifest['config_epoch'], 'generation': generation,
            'revision': int(active['revision']), 'documents': sorted(files)}


def archive_sample_proof(row):
    sequence, stamp, offset, valid, payload = row
    if isinstance(payload, bytes):
        payload = payload.hex()
    return [sequence, witness_digest([stamp, offset, valid, payload])]


def archive_lineage_proof(station):
    fields = station[:6]
    witness_require(len(fields) == 6 and all(value is None or type(value) in (str, int, bytes) for value in fields),
                    'IEC104 archive lineage field types')
    return witness_digest([{'blob_hex':value.hex()} if type(value) is bytes else value for value in fields])


def publish_cow_witness(path, witness):
    raw = (json.dumps(witness,sort_keys=True,separators=(',', ':'))+'\n').encode()
    witness_require(len(raw)<=16384, 'pre-OTA service witness size')
    fd=os.open(path,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_CLOEXEC|os.O_NOFOLLOW,0o600)
    with os.fdopen(fd,'wb') as stream:
        stream.write(raw)
        stream.flush()
        os.fsync(stream.fileno())
    directory=os.open(path.parent,os.O_RDONLY|os.O_DIRECTORY|os.O_CLOEXEC|os.O_NOFOLLOW)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)
    return hashlib.sha256(raw).hexdigest()


def read_cow_witness(path, expected_digest, *, job, source_boot, profile_sha256):
    raw = witness_file(path, 16384)
    witness_require(hashlib.sha256(raw).hexdigest() == expected_digest, 'pre-OTA witness commitment')
    value = json.loads(raw, object_pairs_hook=unique_witness_fields)
    witness_require(set(value) == {'format', 'job', 'source_boot', 'source_slot', 'profile_sha256',
                                   'primary', 'polling', 'time', 'archive', 'credentials', 'owner_save'} and
        value['format'] == 'sbk.edge.qemu.pre-ota-service-witness-v1' and value['job'] == job and
        value['source_slot'] == 'A' and value['source_boot'] == source_boot and
        str(uuid.UUID(source_boot)) == source_boot and uuid.UUID(source_boot).int != 0 and value['profile_sha256'] == profile_sha256 and
        value['owner_save'] == {'polling': True, 'time': True, 'iec104_cursor': True}, 'pre-OTA witness job/boot/profile/owner binding')
    archive = value['archive']
    rows = archive['rows']
    witness_require(type(archive['cursor']) is int and archive['cursor'] > 0 and type(archive['sequence']) is int and
        len(rows) == 4 and len({row[0] for row in rows}) == 4 and rows[0][0] == archive['sequence'] and
        all(type(row[0]) is int and 0 < row[0] <= archive['sequence'] and len(row[1]) == 64 for row in rows),
        'pre-OTA owner-written archive witness')
    witness_require(value['polling']['revision'] >= 2 and value['time']['revision'] >= 2 and
                    value['credentials']['files'] >= 8, 'pre-OTA durable save revisions and credentials')
    return value


def verify_cow_archive(path, expected):
    station, rows = archive_state(path, through_sequence=expected['sequence'])
    witness_require(archive_lineage_proof(station) == expected['lineage'] and station[6] >= expected['cursor'] and
                    station[7] >= expected['sequence'] and [archive_sample_proof(row) for row in rows] == expected['rows'],
                    'pre-OTA IEC104 archive rows or acknowledged cursor changed')
    return {'rows': len(rows), 'cursor': station[6], 'sequence': station[7]}


def crash_archive_state(path, sequence):
    """Recover only an isolated copy; the real archive remains for its owner."""
    with tempfile.TemporaryDirectory(prefix='archive-crash-oracle-', dir=path.parent.parent) as directory:
        copied = Path(directory) / path.name
        total = 0
        for suffix in ('', '-journal', '-wal', '-shm'):
            source = path.with_name(path.name + suffix)
            try:
                stamp = source.lstat()
            except FileNotFoundError:
                assert suffix, 'missing crashed archive'
                continue
            assert stat.S_ISREG(stamp.st_mode) and stamp.st_uid == 21003, 'crash archive entry identity'
            assert stamp.st_size <= 4 * 1024 * 1024, 'crash archive entry bound'
            total += stamp.st_size
            assert total <= 16 * 1024 * 1024, 'crash archive snapshot bound'
            target = copied.with_name(copied.name + suffix)
            shutil.copyfile(source, target)
            os.chown(target, stamp.st_uid, stamp.st_gid)
            target.chmod(stat.S_IMODE(stamp.st_mode))
        # A kill may leave a hot journal even though the reported head was
        # already committed. SQLite may replay it on the copy, never the source.
        with closing(sqlite3.connect(copied, timeout=3)) as connection:
            assert connection.execute('PRAGMA integrity_check').fetchone() == ('ok',), 'crash snapshot integrity'
        return archive_state(copied, through_sequence=sequence)


def credentials_unchanged(root, expected):
    assert private_files(root, credentials=True) == expected, 'credential inventory changed'


def credential_guards(root, expected):
    """All owners have exited; restore the same inode after each negative probe."""
    victim = next(root / name for name in expected if name.endswith('.secret'))
    moved = victim.with_name(victim.name + '.guard-probe')
    assert not moved.exists()
    victim.rename(moved)
    try:
        try:
            credentials_unchanged(root, expected)
        except AssertionError:
            pass
        else:
            raise RuntimeError('missing credential was accepted')
    finally:
        moved.rename(victim)
    mode = stat.S_IMODE(victim.stat().st_mode)
    victim.chmod(mode ^ 0o040)
    try:
        try:
            credentials_unchanged(root, expected)
        except AssertionError:
            pass
        else:
            raise RuntimeError('changed credential mode was accepted')
    finally:
        victim.chmod(mode)
    credentials_unchanged(root, expected)


def stop(gateway):
    pids = [row['pid'] for row in gateway.snapshot().values() if row.get('pid')]
    if gateway.child.poll() is None:
        gateway.child.send_signal(signal.SIGTERM)
        try:
            assert gateway.child.wait(timeout=12) == 0, 'clean Supervisor exit'
        except subprocess.TimeoutExpired:
            gateway.child.kill()
            gateway.child.wait(timeout=3)
            raise
    assert gateway.child.returncode == 0, 'Supervisor failed'
    assert all(not Path('/proc', str(pid)).exists() for pid in pids), 'service survived shutdown'


def crash(gateway):
    """Pin this fixture's owner processes before killing; never signal a reused PID."""
    handles = []
    pids = []
    gateway.child.send_signal(signal.SIGSTOP)
    try:
        deadline = time.monotonic() + 3
        status = Path('/proc', str(gateway.child.pid), 'status')
        while '\nState:\tT' not in status.read_text():
            assert time.monotonic() < deadline, 'Supervisor did not stop'
            time.sleep(0.01)
        state = gateway.snapshot()
        assert set(state) == {'manager', 'runtime', 'connector'}
        for name in ('manager', 'runtime', 'connector'):
            pid = state[name]['pid']
            assert type(pid) is int and pid > 1
            handles.append(os.pidfd_open(pid))
            pids.append(pid)
        for handle in handles:
            signal.pidfd_send_signal(handle, signal.SIGKILL)
        gateway.child.kill()
        assert gateway.child.wait(timeout=3) == -signal.SIGKILL
        deadline = time.monotonic() + 3
        for pid in pids:
            status = Path('/proc', str(pid), 'status')
            while status.exists():
                try:
                    if '\nState:\tZ' in status.read_text():
                        break  # The namespace init may reap it later; its FDs are closed.
                except FileNotFoundError:
                    break
                assert time.monotonic() < deadline, 'owner survived forced exit'
                time.sleep(0.01)
    finally:
        for handle in handles:
            os.close(handle)
        if gateway.child.poll() is None:
            gateway.child.send_signal(signal.SIGCONT)


def save_time(gateway, info, policy, stable_ms, operation):
    candidate = info['root'] / 'saved-time-policy.json'
    document = json.loads((info['root'] / 'time-policy.json').read_text())
    document['policy']['stable_ms'] = stable_ms
    candidate.write_text(json.dumps(document))
    candidate.chmod(0o644)
    request = info['root'] / 'saved-time-request.json'
    request.write_text(json.dumps({'schema_version': 1, 'policy_file': str(candidate),
        'expected': policy['persisted'], 'operation_id': operation,
        'actor_id': '2' * 32, 'trace_id': '3' * 32}))
    request.chmod(0o644)
    saved = gateway.command('manager', 'time-policy-save ' + str(request), 'time_policy_reply')
    assert saved['saved'] and saved['status']['phase'] == 'pending_restart'
    assert saved['status']['persisted']['revision'] == policy['persisted']['revision'] + 1
    return saved['status']['persisted']


def phase(info, start, supervisor, expected, *, crash_after_save=False):
    gateway, network = launch(info, start, supervisor, reset=True,
                              provision_script=supervisor.with_name('sbk-edge-provision.py'),
                              health_reporting=True, time_service=True)
    assert network is None
    crashed = False
    try:
        gateway.wait(lambda _: gateway.health().get('trial_candidate'), timeout=20)
        verify(info, gateway.snapshot())
        processes = {name: row['pid'] for name, row in gateway.snapshot().items()}
        primary = gateway.command('manager', 'status', 'status')
        polling = gateway.command('manager', 'polling-status', 'polling_status')
        policy = gateway.command('manager', 'time-policy-status', 'time_policy_status')
        assert policy['phase'] == 'ready' and policy['persisted'] == policy['applied']
        if expected is None:
            assert primary['revision'] == polling['revision'] == 1
            assert gateway.command('manager', 'save RL09 saved before native restart', 'save')['saved']
            candidate = info['root'] / 'saved-polling.json'
            candidate.write_text(json.dumps(info['logical'] | {'poll_interval_ms': 350}))
            candidate.chmod(0o644)
            saved = gateway.command('manager', 'save-polling ' + json.dumps(
                {'path': str(candidate), 'expected_revision': 1}), 'polling_saved')
            assert saved['saved'] and saved['revision'] == 2
        else:
            assert primary['revision'] == expected['primary_revision'] == 2, 'primary config was reset'
            assert polling['revision'] == expected['polling_revision'], 'polling config was reset'
            assert polling['epoch'] == expected['polling_epoch'], 'polling identity changed'
            assert policy['applied'] == expected['time_version'], 'saved time policy was not applied'
            assert policy['active_sha256'] != expected['old_time_sha256'], 'factory time policy reused'
            assert policy['instance'] != expected['time_instance'], 'old TimeOwner instance reused'
            assert all(processes[name] != expected['processes'][name] for name in processes)
        revision = 2 if expected is None else expected['polling_revision']
        gateway.wait(lambda state: state.get('runtime', {}).get('status', {}).get('active_revision') == revision
                     and state.get('connector', {}).get('ready'), timeout=15)
        deadline = time.monotonic() + 8
        while True:
            with socket.create_connection(('127.0.0.1', info['port']), timeout=2) as connection:
                peer = Peer(connection)
                peer.set_started(True)
                peer.gi(4660)
                actual = struct.unpack_from('<fB', peer.asdu(20, 13), 9)
            if actual == (2.5, 0):
                break
            assert time.monotonic() < deadline, 'reopened Runtime/profile telemetry mismatch'
            gateway.drain()
        deadline = time.monotonic() + 8
        while True:
            archive = gateway.command('connector', '{"mode":"iec104_archive_stats"}', 'iec104_archive_stats')
            assert archive['faults'] == 0
            if archive['records'] >= 4:
                break
            assert time.monotonic() < deadline, 'no persisted telemetry'
            gateway.drain()
        if crash_after_save:
            assert expected is not None and polling['revision'] == 2
            candidate = info['root'] / 'saved-polling.json'
            candidate.write_text(json.dumps(info['logical'] | {'poll_interval_ms': 450}))
            candidate.chmod(0o644)
            saved = gateway.command('manager', 'save-polling ' + json.dumps(
                {'path': str(candidate), 'expected_revision': 2}), 'polling_saved')
            assert saved['saved'] and saved['revision'] == 3
            gateway.wait(lambda state: state.get('runtime', {}).get('status', {}).get('active_revision') == 3)
            version = save_time(gateway, info, policy, 700, '4' * 32)
            assert version['revision'] == 3
            committed = gateway.command('connector', '{"mode":"iec104_archive_stats"}', 'iec104_archive_stats')
            assert committed['faults'] == 0 and committed['cursor'] > 0
            assert committed['last_sequence'] > expected['archive_sequence'], 'new committed telemetry required'
            recovered = dict(expected, polling_revision=3, time_version=version,
                old_time_sha256=policy['active_sha256'], time_instance=policy['instance'],
                processes=processes, crash_committed_sequence=committed['last_sequence'],
                crash_committed_cursor=committed['cursor'])
            crash(gateway)
            crashed = True
            # The owner holds SQLite's exclusive lock while alive. Its report
            # pins the committed head; inspect raw rows only after all FDs close.
            station, rows = crash_archive_state(info['deployment_root'] / 'archive/evn.db',
                                                committed['last_sequence'])
            assert station[7] >= committed['last_sequence'] and station[6] >= committed['cursor']
            assert rows[0][0] == committed['last_sequence'], 'acknowledged archive head lost in crash'
            recovered['crash_archive'] = (station, rows)
            return recovered
        if expected is None:
            # A nonzero replay cursor must survive; a default-zero check could
            # accept an archive whose acknowledgement history was reset.
            with socket.create_connection(('127.0.0.1', info['port']), timeout=2) as connection:
                peer = Peer(connection)
                peer.set_started(True)
                peer.asdu(1, 36)
                peer.set_started(False)
            deadline = time.monotonic() + 8
            while gateway.command('connector', '{"mode":"iec104_archive_stats"}',
                                  'iec104_archive_stats')['cursor'] == 0:
                assert time.monotonic() < deadline, 'archive ACK was not persisted'
                gateway.drain()
            version = save_time(gateway, info, policy, 600, '1' * 32)
            expected = {'primary_revision': gateway.command('manager', 'status', 'status')['revision'],
                'polling_revision': 2, 'polling_epoch': gateway.command('manager', 'polling-status', 'polling_status')['epoch'],
                'time_version': version, 'old_time_sha256': policy['active_sha256'],
                'time_instance': policy['instance'], 'processes': processes}
        return expected
    finally:
        if not crashed:
            stop(gateway)


def run(arguments):
    if os.geteuid() != 0:
        return 77
    crash_mode = bool(arguments and arguments[-1] == '--crash')
    if crash_mode:
        arguments = arguments[:-1]
    assert len(arguments) == 7, 'six native binaries and hardware required'
    supervisor = Path(__file__).resolve().parents[2] / 'packaging/service/sbk-edge-supervisor.py'
    with tempfile.TemporaryDirectory(prefix='sbk-services-persistence-', dir='/tmp') as directory:
        root = Path(directory)
        binaries, hardware, profiles = stage_native_inputs(root, arguments[:6], arguments[6], fixture_profiles())
        with socket.socket() as probe:
            probe.bind(('127.0.0.1', 0))
            port = probe.getsockname()[1]
        expected = exercise(*binaries, hardware, root, profiles_override=profiles, tcp_port=port,
                            bootstrap=lambda info, start: phase(info, start, supervisor, None))
        deployment = root / 'deployment'
        credentials = private_files(deployment, credentials=True)
        credential_guards(deployment, credentials)
        primary = private_files(deployment / 'store')
        database = deployment / 'archive/evn.db'
        station, rows = archive_state(database)
        assert station[6] > 0, 'nonzero archive cursor preimage required'
        expected['archive_sequence'] = station[7]
        def reopen(info, start, *, with_crash=False):
            credentials_unchanged(deployment, credentials)
            return phase(info, start, supervisor, expected, crash_after_save=with_crash)
        if crash_mode:
            expected = exercise(*binaries, hardware, root, profiles_override=profiles, tcp_port=port,
                                bootstrap=lambda info, start: reopen(info, start, with_crash=True))
            station, rows = expected.pop('crash_archive')
            assert private_files(deployment / 'store') == primary, 'primary config changed during crash'
            credentials_unchanged(deployment, credentials)
        exercise(*binaries, hardware, root, profiles_override=profiles, tcp_port=port, bootstrap=reopen)
        credentials_unchanged(deployment, credentials)
        assert private_files(deployment / 'store') == primary, 'saved primary config changed'
        reopened, _ = archive_state(database)
        assert reopened[:6] == station[:6], 'archive identity/lineage changed'
        assert reopened[6] >= station[6] and reopened[7] >= station[7], 'archive counters regressed'
        with closing(sqlite3.connect(database.as_uri() + '?mode=ro', uri=True, timeout=3)) as connection:
            for row in rows:
                assert connection.execute('SELECT seq,utc_ms,offset_min,valid,payload FROM sample WHERE seq=?',
                                          (row[0],)).fetchone() == row, 'persisted archive row lost or changed'
        print(json.dumps({'native_service_persistence': True, 'service_launches': 3 if crash_mode else 2,
            'primary_revision': 2, 'polling_revision': expected['polling_revision'],
            'time_policy_revision': expected['time_version']['revision'],
            'forced_owner_exits': 3 if crash_mode else 0, 'supervisor_crashed': crash_mode,
            'acknowledged_sequence_before_crash': expected.get('crash_committed_sequence'),
            'acknowledged_cursor_before_crash': expected.get('crash_committed_cursor'),
            'retained_archive_rows': len(rows), 'credential_files': len(credentials),
            'archive_cursor_before': station[6], 'archive_cursor_after': reopened[6],
            'credential_rename_denied': True, 'credential_mode_change_denied': True,
            'credential_values_exported': False, 'qemu_executed': False, 'os_reboot_tested': False,
            'ota_install_tested': False, 'cow_slot_selection_tested': False, 'board_tested': False}))
    return 0


if __name__ == '__main__':
    sys.exit(run(sys.argv[1:]))
