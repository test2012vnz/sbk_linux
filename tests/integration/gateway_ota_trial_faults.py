"""Faults limited to children owned by the QEMU OTA fixture."""
import hashlib
from http.client import RemoteDisconnected
import json
import os
from pathlib import Path
import select
import signal
import socket
import ssl
import struct
import time

import gateway_cow_fallback as fallback


def stopped_runtime(gateway):
    healthy = gateway.wait(lambda _: gateway.health().get('trial_candidate') is True, timeout=90)
    pid = healthy['runtime']['pid']
    fallback.need(type(pid) is int and pid > 1, 'live Runtime fixture PID')
    status = Path('/proc') / str(pid) / 'status'

    def process_status():
        return dict(line.split(':', 1) for line in status.read_text().splitlines() if ':' in line)

    with os.fdopen(os.pidfd_open(pid), 'rb') as process:
        fallback.need(int(process_status()['PPid']) == gateway.child.pid,
                      'Runtime is not a child of the fixture supervisor')
        signal.pidfd_send_signal(process.fileno(), signal.SIGSTOP)
        try:
            stalled = gateway.wait(lambda rows:
                rows.get('runtime', {}).get('pid') == pid and
                rows['runtime']['health']['state'] == 'unavailable' and
                gateway.health().get('trial_candidate') is False, timeout=10)
            fallback.need(stalled['runtime']['ready'] is True and process_status()['State'].strip()[0] == 'T',
                          'Runtime was unavailable without being stopped')
            signal.pidfd_send_signal(process.fileno(), 0)
            return {'runtime_pid': pid, 'runtime_stopped': True, 'runtime_health': 'unavailable',
                    'trial_candidate': False, 'candidate_before_fault': True}
        finally:
            signal.pidfd_send_signal(process.fileno(), signal.SIGCONT)


def runtime_stall_preimage(boot):
    fallback.need(not Path('/run/sbk-root-confirmation').exists() and
                  fallback.read(Path('/etc/sbk-cow-rl09-lab'), 64) == b'factory-and-boot-v1\n' and
                  os.statvfs('/').f_flag & os.ST_RDONLY and os.statvfs('/payload').f_flag & os.ST_RDONLY,
                  'isolated Runtime stall boot before Root authorization')
    progress = fallback.PROGRESS
    history = fallback.validate_history(json.loads(fallback.read(progress), object_pairs_hook=fallback.pairs)
                                        if progress.exists() else {'version': 1, 'boots': []})
    raw, values = fallback.sector()
    fallback.need(values['BOOT_ORDER'] == 'B A' and values['SBK_TRIAL_GENERATION'] == '1' and
                  len(values.get('SBK_HEALTH_OP', '')) == 32, 'confirmed B1 stall NOR preimage')
    history['boots'].append({'boot': boot, 'a_left': int(values['BOOT_A_LEFT'], 16),
        'b_left': int(values['BOOT_B_LEFT'], 16), 'sector_sha256': hashlib.sha256(raw).hexdigest()})
    fallback.validate_history(history)
    return raw, history


def finish_runtime_stall(raw, history, witness):
    fallback.need(fallback.sector()[0] == raw and not Path('/run/sbk-root-confirmation').exists(),
                  'stalled B boot changed NOR or opened a Root health owner')
    progress = fallback.PROGRESS
    temporary = progress.with_suffix('.next')
    with temporary.open('x') as stream:
        os.fchmod(stream.fileno(), 0o600)
        json.dump(history, stream, separators=(',', ':'))
        stream.flush()
        os.fsync(stream.fileno())
    os.replace(temporary, progress)
    directory = os.open(progress.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        os.fsync(directory)
    finally:
        os.close(directory)
    import gateway_cow_rl09 as cow
    cow.emit('rl10_cow_runtime_stall', **history['boots'][-1], **witness, slot='B',
             attempt=len(history['boots']), native_health_started=False,
             effect_dispatches=0, production_admission=False)


def cloud_install_ack(send, event_id):
    try:
        ack = send()
    except RemoteDisconnected:
        # The T15 receiver commits the first send and intentionally drops its ACK.
        ack = send()
    fallback.need(ack == {'id': event_id, 'committed': True}, 'Cloud positive control must commit')


def cloud_outage(observed):
    import gateway_ota_reporting_lab as reporting

    path = Path('/payload/rl10-cloud-lab.json')
    config = reporting.strict_json(fallback.read(path, 4096))
    fallback.need(observed['slot'] == 'B' and config['version'] == 1 and
                  set(config) == {'version', 'device', 'token', 'ca_sha256', 'control_ca_sha256'} and
                  reporting.hex_id(config['device'], 32) and reporting.hex_id(config['token'], 64),
                  'explicit B1 Cloud LAB')

    def tls(name, key):
        ca = path.with_name(name)
        fallback.need(reporting.sha(fallback.read(ca, 8192)) == config[key], 'pinned Cloud LAB CA')
        context = ssl.create_default_context(cafile=str(ca))
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        return context

    endpoint = tls('rl10-cloud-ca.pem', 'ca_sha256')
    control = tls('rl10-cloud-control-ca.pem', 'control_ca_sha256')

    def verify_wan():
        with socket.create_connection((reporting.ADDRESS, reporting.PORT + 1), timeout=2) as peer:
            with control.wrap_socket(peer, server_hostname=reporting.ADDRESS) as tunnel:
                fallback.need(tunnel.version() in ('TLSv1.2', 'TLSv1.3'), 'live WAN control endpoint')

    verify_wan()
    release = reporting.strict_json(fallback.read(Path('/payload/releases.json'), 65536))['releases']['B1']
    sample = reporting.install_event(reporting.ROOT, config['device'], release)
    body = reporting.wire(sample)
    cloud_install_ack(lambda: reporting.request(endpoint, config['token'], body), sample['id'])
    binding = {'boot': observed['boot'].replace('-', ''), 'slot': 'B', 'job': sample['job'], 'id': sample['id']}
    reporting.emit('rl10_cloud_ready', **binding)
    deadline = time.monotonic() + 8
    while (remaining := deadline - time.monotonic()) > 0:
        try:
            reporting.request(endpoint, config['token'], body, timeout=min(1, remaining))
        except (ConnectionError, TimeoutError, ssl.SSLEOFError):
            verify_wan()
            reporting.emit('rl10_cloud_unreachable', **binding, wan_control_tls=True)
            return
        time.sleep(0.1)
    raise TimeoutError('Cloud LAB endpoint stayed reachable')


def field_readings(info, timeout=2):
    from nb03_iec104_master import Peer

    address = json.loads(info['connector_settings'].read_text())['iec104']['address']
    with socket.create_connection((address, info['port']), timeout=timeout) as connection:
        peer = Peer(connection)
        peer.set_started(True)
        peer.gi(4660)
        frame = peer.asdu(20, 13)
        return struct.unpack_from('<fB', frame, 9), struct.unpack_from('<fB', frame, 17)


def optional_field_outage(gateway, info, simulator, *, simulator_port=None):

    def quality_change(expected_good):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            power, production = field_readings(info)
            if power == (2.5, 0) and production[1] == (0 if expected_good else 0x80):
                return production[1]
            gateway.drain(0.05)
        raise TimeoutError('actual optional PCS quality did not change with the peer')

    gateway.wait(lambda _: gateway.health().get('trial_candidate') is True, timeout=12)
    quality_change(True)
    task = Path('/proc/self/task')/str(os.getpid())/'children'
    children = [Path('/proc')/pid for pid in task.read_text().split()]
    command = [os.fsencode(simulator), b'serve-simulator']
    if simulator_port is not None:
        command.append(str(simulator_port).encode('ascii'))
    command.append(b'')
    matches = [int(child.name) for child in children if (child/'cmdline').read_bytes().split(b'\0') == command]
    fallback.need(len(matches) == 1, 'one fixture-owned optional Modbus peer')
    with os.fdopen(os.pidfd_open(matches[0]), 'rb') as peer:
        signal.pidfd_send_signal(peer.fileno(), signal.SIGTERM)
        fallback.need(select.select([peer.fileno()], [], [], 3)[0], 'optional Modbus peer did not stop')
    quality = quality_change(False)
    fallback.need(gateway.health().get('trial_candidate') is True, 'optional Modbus peer suppressed trial health')
    return {'peer': 'optional_modbus_pcs', 'peer_exited': True, 'production_quality': quality,
            'pcc_kw': 2.5, 'pcc_quality': 0, 'trial_candidate': True}
