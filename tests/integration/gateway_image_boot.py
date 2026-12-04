"""Actual gateway startup/owners across signed LAB images; never OTA admission."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from gateway_boot_test import launch
from gateway_catalog import CatalogClient, persistent_owners, persistent_time_policy
from gateway_permissions import stage_native_inputs, verify
from gateway_update import UpdateClient, admission
from manager_polling_test import exercise, fixture_profiles
from nb03_iec104_master import Peer


def sha(path):
    with Path(path).open('rb') as stream: return hashlib.file_digest(stream, 'sha256').hexdigest()


def milestone(phase):
    print(json.dumps({'event': 'uboot_gateway_stage', 'phase': phase,
        'monotonic_ms': time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000000}, separators=(',', ':')), file=sys.stderr, flush=True)


class Memory:
    def __init__(self):
        self.minimum_available_kib = None
        self.maximum_process_pss_kib = 0
        self.samples = 0
        self.next_sample = 0

    def sample(self):
        if time.monotonic() < self.next_sample: return
        self.next_sample = time.monotonic() + 0.5
        available = next(int(line.split()[1]) for line in Path('/proc/meminfo').read_text().splitlines() if line.startswith('MemAvailable:'))
        self.minimum_available_kib = available if self.minimum_available_kib is None else min(self.minimum_available_kib, available)
        total = 0
        for directory in Path('/proc').iterdir():
            if not directory.name.isdigit(): continue
            try:
                total += next(int(line.split()[1]) for line in (directory / 'smaps_rollup').read_text().splitlines() if line.startswith('Pss:'))
            except (OSError, StopIteration): pass
        self.maximum_process_pss_kib = max(self.maximum_process_pss_kib, total)
        self.samples += 1

    def report(self):
        return {'samples': self.samples, 'minimum_memavailable_kib': self.minimum_available_kib,
                'maximum_all_process_pss_kib': self.maximum_process_pss_kib, 'peak_verified': False}


def process_files(gateway, client, expected):
    services = gateway.snapshot()
    pids = {name: services[name]['pid'] for name in ('manager', 'runtime', 'connector')}
    pids['updater'] = client.child.pid
    result = {}
    for name, pid in pids.items():
        status = Path(f'/proc/{pid}/status').read_text()
        uid = {'manager': 21001, 'runtime': 21002, 'connector': 21003, 'updater': 21005}[name]
        assert f'Uid:\t{uid}\t{uid}\t{uid}\t{uid}' in status
        assert 'NoNewPrivs:\t1' in status and 'CapEff:\t0000000000000000' in status
        actual = sha(f'/proc/{pid}/exe')
        assert actual == expected[name], (name, 'running image ELF mismatch')
        result[name] = {'pid': pid, 'uid': uid, 'sha256': actual}
    return result


def composition(info, start, supervisor, updater, expected, actions=(), network_ready=None, memory=None,
                *, generation_context=None, native_confirm=None):
    memory = memory or Memory()
    generation = generation_context
    if generation is None and network_ready is not None and Path('/etc/sbk-generation-lab.json').is_file():
        from gateway_generation import scenario
        generation = scenario()
    native_owner = bool(network_ready is not None and Path('/etc/sbk-health-owner').is_file())
    initial_activation = native_owner and (generation['generation'] == 0 if generation else
        not Path('/state/nor-guard/signed-install-receipt.json').exists())
    if generation and initial_activation:
        # A0 is explicitly provisioned. No health marker may precede its
        # bootstrap proof; this boot only exercises the file health gate.
        native_owner = False
    settings_path = info['connector_settings']
    connector = json.loads(settings_path.read_text())
    # Recovery/repeated generation installs need the declared longer scenario
    # budget; retain the same bounded SQLite page/cache and ordinary policy.
    connector['iec104']['archive']['max_records'] = 1024 if generation or Path('/etc/sbk-health-recovery').is_file() or Path('/etc/sbk-health-no-effect').is_file() else 512
    if generation:
        marker = json.loads(Path('/etc/sbk-generation-lab.json').read_text())
        if marker.get('version') == 2:
            from gateway_generation_fallback import archive_record_limit
            connector['iec104']['archive']['max_records'] = archive_record_limit(marker, connector['iec104']['archive'])
    settings_path.write_text(json.dumps(connector))
    gateway, _ = launch(info, start, supervisor, network_ready=network_ready, reset=True,
        provision_script=Path(supervisor).with_name('sbk-edge-provision.py'), health_reporting=True,
        time_service=True, update_lab=updater, failure_observer=lambda current: startup_diagnostic(current, info, updater))
    client = None
    try:
        milestone('services_launched')
        gateway.wait(lambda state: state.get('runtime', {}).get('status', {}).get('active_revision') == 1
            and state.get('connector', {}).get('ready') and gateway.health().get('trial_candidate'), timeout=20)
        settings = {'schema_version': 3, 'hardware': str(info['catalog_hardware']),
            'endpoint': str(info['catalog_endpoint']), 'keys': str(info['catalog_keys']),
            'startup': {'root': str(info['root']), 'files': {'manager': 'manager.json', 'runtime': 'runtime.json', 'connector': 'connector.json'},
                        'supervisor': {'root': str(info['root']), 'path': gateway.state.name}}}
        # New LAB health job each boot. This file Backend is not the RAUC writer.
        ephemeral = Path('/run/sbk-gateway-update') if actions or native_owner else info['root'] / 'boot-update'
        release = hashlib.sha256(json.dumps(expected, sort_keys=True).encode()).hexdigest()
        client = UpdateClient(updater, ephemeral, admission(gateway.snapshot(), release), supervisor,
            settings, info['catalog_credentials'])
        client.start(enroll=True)
        catalog = CatalogClient(updater, info['catalog_endpoint'], info['catalog_keys'], info['catalog_hardware'],
            shared_client=client, require_archive=True, require_time_policy=True)
        catalog.start()
        deadline = time.monotonic() + 20

        def tick():
            gateway.drain(0.05)
            memory.sample()
            assert gateway.child.poll() is None and client.child.poll() is None
            return client.send(json.loads(gateway.state.read_text()))

        while True:
            status = tick()
            if status['phase'] == 3: break
            if time.monotonic() >= deadline:
                failure = {'event': 'uboot_gateway_probation_failure', 'status': status,
                    'checks': {name: row.get('health', {}).get('checks', {}) for name, row in gateway.snapshot().items()}}
                try:
                    pressure = gateway.command('connector', '{"mode":"iec104_archive_stats"}', 'iec104_archive_stats')
                    failure['archive'] = {key: pressure.get(key) for key in ('records', 'faults', 'quota_observed', 'expired', 'acknowledged')}
                except (AssertionError, EOFError, OSError, subprocess.TimeoutExpired) as error:
                    failure['archive_probe_error'] = type(error).__name__
                print(json.dumps(failure, separators=(',', ':')), file=sys.stderr, flush=True)
                raise AssertionError(('native updater health probation', status))
        assert status['confirm_calls'] == 1 and status['rollback_calls'] == 0
        milestone('native_updater_health_confirmed')
        owners = catalog.healthy(gateway)
        archive = gateway.command('connector', '{"mode":"iec104_archive_stats"}', 'iec104_archive_stats')
        assert archive['faults'] == 0 and archive['records'] > 0 and archive['lineage']['branch'] == owners['archive']['branch']
        address = json.loads(info['connector_settings'].read_text())['iec104']['address']
        with socket.create_connection((address, info['port']), timeout=3) as connection:
            peer = Peer(connection); peer.set_started(True); peer.gi(4660)
            assert struct.unpack_from('<fB', peer.asdu(20, 13), 9) == (2.5, 0)
        if network_ready is not None:
            try:
                connection = socket.create_connection(('192.0.2.2', info['port']), timeout=0.5)
            except OSError: pass
            else:
                connection.close(); raise AssertionError('IEC104 listener was accessible through WAN')
        permissions = verify(info, gateway.snapshot())
        processes = process_files(gateway, client, expected)
        persistent = {'owners': persistent_owners(owners), 'time_policy': persistent_time_policy(owners),
            'archive_branch': owners['archive']['branch'], 'identity_sha256': permissions['identity_sha256']}
        reference = info['root'] / 'ota-persistent-reference.json'
        if reference.exists(): assert json.loads(reference.read_text()) == persistent, 'A/B persistent owner pair changed'
        else:
            reference.write_text(json.dumps(persistent, indent=2) + '\n'); reference.chmod(0o600)
        if actions and not (generation and not initial_activation):
            # Keep all services alive and refresh the main updater during RAUC.
            for action in actions:
                name = action[0].name if isinstance(action, (list, tuple)) else action.name
                milestone('before_' + name)
                run_action(action, tick)
                milestone('after_' + name)
        gateway.wait(lambda _: gateway.health().get('trial_candidate'), timeout=10)
        status = tick()
        assert status['phase'] == 3 and process_files(gateway, client, expected) == processes
        until = time.monotonic() + 3
        while True:
            source = client.send('storage-catalog', event='update_source_catalog')
            if source['ready']: break
            assert time.monotonic() < until, source
            tick()
        assert source['ready'] and not source['install_authority'] and not source['catalog_complete'], source
        assert source['control_and_retained_inventory'] and source['startup_files_match_receipts'] and source['startup_receipt_producer_verified']
        native = None
        if native_owner:
            # The old owner is fully reaped before the channel updater starts.
            client.stop(); client = None
            from gateway_rauc_health import confirm_gateway
            native = (native_confirm or confirm_gateway)(gateway, info, settings, expected, memory, process_files)
            processes = native['processes']
        if actions and generation and not initial_activation:
            # The current generation is confirmed and its native Owner fully
            # reaped before the next install acquires the same owner lease.
            from gateway_action_health import InstalledHealth
            monitor = InstalledHealth(gateway, memory,
                lambda value: print(json.dumps(value, separators=(',', ':')), file=sys.stderr, flush=True),
                {name: processes[name]['pid'] for name in ('manager', 'runtime', 'connector')},
                failure_observer=time_failure_diagnostic)
            if Path('/etc/sbk-preconfirm-lab.json').is_file():
                from gateway_preconfirm_recovery import pre_action
                pre_action()
            elif Path('/payload/startup-fault.json').is_file():
                from gateway_generation_fallback import pre_action
                pre_action()
            for action in actions:
                run_action(action, monitor.tick)
                monitor.settled()
        return {'event': 'uboot_gateway_health', 'boot': Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
            'slot': Path('/etc/sbk-slot').read_text().strip() if actions or native_owner else 'native',
            'processes': processes, 'supervisor_pid': gateway.child.pid, 'telemetry_kw': 2.5,
            'native_updater_confirmed': native['confirmed'] if native else True, 'file_backend_only': not native_owner, 'persistent_pair': persistent,
            'lan_gate_closed': bool(info.get('lan_gate_closed')), 'catalog_ready': True,
            'main_install_authority': False, 'rauc_health_grant_verified': native['root_gate_verified'] if native else False,
            **({'generation_step': generation['step'], 'production_admission': False} if generation else {}),
            **({'native_confirmation': native, 'catalog_phase': 'before_owner_handoff',
                'phase': 'activated' if initial_activation else ('confirmed' if native['confirmed'] else 'probation-failed')} if native else {}),
            'memory': memory.report(), 'time_backend': 'declared_virtual_fixture'}
    finally:
        if client: client.stop()
        if gateway.child.poll() is None:
            gateway.child.send_signal(signal.SIGTERM)
            assert gateway.child.wait(timeout=12) == 0


def run_action(executable, tick):
    command = list(map(str, executable)) if isinstance(executable, (list, tuple)) else [str(executable)]
    process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    streams = {process.stdout: bytearray(), process.stderr: bytearray()}
    budget = 60
    if command in (['/bin/rauc-install-lab'], ['/bin/rauc-install-lab', '--install-generation']):
        policy = json.loads(Path('/etc/sbk-install-policy.json').read_text())
        if policy.get('version') in (3, 4): budget = 900
    deadline = time.monotonic() + budget
    try:
        while streams:
            assert time.monotonic() < deadline, 'LAB action deadline'
            tick()
            for stream in select.select(list(streams), [], [], 0.02)[0]:
                chunk = os.read(stream.fileno(), 4096)
                if chunk:
                    streams[stream].extend(chunk)
                    assert len(streams[stream]) <= 65536, 'LAB action output bound'
                else:
                    body = streams.pop(stream)
                    if stream is process.stdout:
                        for line in body.splitlines():
                            value = json.loads(line)
                            assert isinstance(value, dict) and isinstance(value.get('event'), str)
                            print(json.dumps(value, separators=(',', ':')), flush=True)
                    elif body: print(body.decode(errors='replace'), file=sys.stderr)
            if process.poll() is not None and not streams: break
        assert process.wait(timeout=3) == 0, ('LAB action exit', process.returncode)
    except BaseException:
        print(json.dumps({'event': 'uboot_gateway_action_failure', 'command': Path(command[0]).name,
            'returncode': process.poll(), 'output': [
                {'stream': 'stdout' if stream is process.stdout else 'stderr', 'bytes': len(body),
                 'tail': body[-4096:].decode(errors='replace')} for stream, body in streams.items()],
            'production_admission': False}, separators=(',', ':')), file=sys.stderr, flush=True)
        raise
    finally:
        if process.poll() is None: process.kill()
        process.wait(timeout=3)
        process.stdout.close(); process.stderr.close()


def configure_network(gateway, info):
    names = {path.joinpath('address').read_text().strip(): path.name for path in Path('/sys/class/net').iterdir()}
    wan, lan = (names[mac] for mac in ('52:54:00:ab:00:01', '52:54:00:ab:00:02'))
    gateway.wait(lambda state: state.get('runtime', {}).get('ready') and state.get('connector', {}).get('pid') is None)
    assert gateway.snapshot()['connector']['restarts'] == 0
    for interface, address in ((wan, '192.0.2.2/24'), (lan, '198.51.100.2/24')):
        subprocess.run(['/bin/busybox', 'ip', 'link', 'set', interface, 'up'], check=True, timeout=3)
        subprocess.run(['/bin/busybox', 'ip', 'addr', 'add', address, 'dev', interface], check=True, timeout=3)
    info['lan_gate_closed'] = True


def time_failure_diagnostic(gateway):
    """Post-decision LAB probes, two bounded metadata-only CLI replies."""
    record = {'event': 'uboot_gateway_time_failure_diagnostic', 'probes': {}}
    for name, command, event in (('manager', 'time-status', 'time_status'),
            ('connector', '{"mode":"time_status"}', 'connector_time_status')):
        try:
            result = gateway.command(name, command, event, timeout=2)
            allowed = ('status', 'ipc_clock_failure') if name == 'manager' else ('status', 'catalog')
            record['probes'][name] = {key: result.get(key) for key in allowed}
        except (OSError, ValueError, AssertionError, EOFError) as error:
            record['probes'][name] = {'error': type(error).__name__}
    print(json.dumps(record, separators=(',', ':')), file=sys.stderr, flush=True)


def startup_diagnostic(gateway, info, updater):
    """Bounded metadata only; never print key bytes or weaken transport policy."""
    record = {'event': 'uboot_gateway_startup_diagnostic', 'paths': {}, 'runtime_probe': None}
    root = info['root']; names = ['.', 'deployment', 'deployment/manager-rpc', 'deployment/manager-rpc/query.sock',
        'deployment/runtime-manager-keys', 'deployment/runtime-manager-keys/runtime.secret',
        'deployment/runtime-manager-keys/runtime.public', 'deployment/runtime-manager-keys/server.public']
    for name in names:
        try:
            st = (root / name).lstat()
            record['paths'][name] = {'uid': st.st_uid, 'gid': st.st_gid, 'mode': st.st_mode & 0o7777, 'bytes': st.st_size}
        except OSError as error: record['paths'][name] = {'errno': error.errno}
    code = '''import os,json,pathlib,socket,time,sys
root=pathlib.Path(sys.argv[1]); result={"groups":os.getgroups(),"uid":os.geteuid(),"reads":{}}
for leaf in ("runtime.secret","runtime.public","server.public"):
 try: result["reads"][leaf]=len((root/"deployment/runtime-manager-keys"/leaf).read_bytes())==40
 except OSError as error: result["reads"][leaf]={"errno":error.errno}
try:
 st=os.stat("/proc/self/ns/time"); result["time_namespace"]=[st.st_dev,st.st_ino]
 result["boot_id_readable"]=len(pathlib.Path("/proc/sys/kernel/random/boot_id").read_bytes())==37
 first=time.clock_gettime_ns(time.CLOCK_MONOTONIC); boot=time.clock_gettime_ns(time.CLOCK_BOOTTIME); last=time.clock_gettime_ns(time.CLOCK_MONOTONIC)
 result["clock_bracket_ns"]=last-first; result["clock_offset_ns"]=boot-first
except OSError as error: result["clock_errno"]=error.errno
try:
 s=socket.socket(socket.AF_UNIX); s.settimeout(1); s.connect(str(root/"deployment/manager-rpc/query.sock")); s.close(); result["unix_connect"]=True
except OSError as error: result["unix_connect_errno"]=error.errno
print(json.dumps(result))
'''
    try:
        probe = subprocess.run([sys.executable, '-B', '-c', code, str(root)], capture_output=True, text=True, timeout=4,
            preexec_fn=lambda: info['credential_module'].enter_credentials(info['service_identities']['runtime']))
        record['runtime_probe'] = json.loads(probe.stdout) if probe.returncode == 0 else {'exit': probe.returncode}
        client = CatalogClient(updater, info['catalog_endpoint'], info['catalog_keys'], info['catalog_hardware'],
            info['catalog_credentials'], info['credential_module'])
        try:
            client.start(); record['independent_manager_catalog'] = client.capture()
        finally: client.stop()
    except (OSError, ValueError, AssertionError, EOFError, subprocess.TimeoutExpired) as error:
        record['probe_failure'] = type(error).__name__
    print(json.dumps(record, separators=(',', ':')), file=sys.stderr, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--qemu', action='store_true')
    parser.add_argument('--legacy-recovery-lab', action='store_true')
    parser.add_argument('--preconfirm-recovery-lab', action='store_true')
    for name in ('manager', 'runtime', 'key-tool', 'connector', 'rtu', 'tcp', 'hardware', 'supervisor', 'updater'):
        parser.add_argument('--' + name, type=Path)
    args = parser.parse_args()
    if args.legacy_recovery_lab and not args.qemu: parser.error('legacy recovery requires QEMU scope')
    if args.preconfirm_recovery_lab and (not args.qemu or args.legacy_recovery_lab):
        parser.error('preconfirm recovery requires QEMU without another scenario')
    if os.geteuid() != 0: return 77
    scenario_fixture = None; generation_context = None
    if args.qemu:
        assert Path('/etc/sbk-gateway-boot.json').is_file() and os.uname().machine == 'aarch64'
        assert Path('/etc/sbk-trial-mode').read_text() in ('confirm\n', 'fallback\n')
        args.manager, args.runtime = Path('/bin/sbk-edge-manager-config-lab'), Path('/bin/sbk-edge-runtime-service')
        args.key_tool, args.connector = Path('/bin/gateway-key-tool'), Path('/bin/sbk-edge-connector')
        args.rtu, args.tcp = Path('/bin/gateway-rtu-simulator'), Path('/bin/gateway-tcp-simulator')
        args.hardware, args.supervisor = Path('/lab/hardware.json'), Path('/lab/packaging/service/sbk-edge-supervisor.py')
        args.updater = Path('/bin/sbk-edge-update-lab')
        root = Path('/state/gateway'); root.mkdir(mode=0o755, exist_ok=True); root.chmod(0o755)
        if args.legacy_recovery_lab:
            import gateway_legacy_recovery as scenario_fixture
        elif args.preconfirm_recovery_lab:
            import gateway_preconfirm_recovery as scenario_fixture
        if scenario_fixture:
            generation_context = scenario_fixture.scenario()
            actions = generation_context['actions']
        elif Path('/etc/sbk-health-owner').is_file():
            if Path('/etc/sbk-generation-lab.json').is_file():
                from gateway_generation import scenario
                actions = scenario()['actions']
            else:
                actions = [] if Path('/state/nor-guard/signed-install-receipt.json').exists() else [Path('/bin/rauc-install-lab'), [Path('/bin/rauc-trial-lab'), '--activate-only']]
        else:
            actions = ([] if Path('/state/nor-guard/signed-install-receipt.json').exists() else [Path('/bin/rauc-install-lab')]) + [Path('/bin/rauc-trial-lab')]
        expected = {item['id']: item['sha256'] for item in json.loads(Path('/etc/sbk-image-integrity.json').read_text())['applications']}
        names = {path.joinpath('address').read_text().strip(): path.name for path in Path('/sys/class/net').iterdir()}
        interface, address = names['52:54:00:ab:00:02'], '198.51.100.2'
    else:
        if any(value is None for key, value in vars(args).items() if key != 'qemu'): parser.error('native executable/fixture paths required')
        temporary = tempfile.TemporaryDirectory(prefix='sbk-image-boot-', dir='/tmp')
        root = Path(temporary.name); actions = []; interface, address = 'lo', '127.0.0.1'
        expected = {name: sha(getattr(args, name)) for name in ('manager', 'runtime', 'connector', 'updater')}
    try:
        profiles = None
        if not args.qemu:
            names = ('manager', 'runtime', 'key_tool', 'connector', 'rtu', 'tcp', 'updater')
            staged, args.hardware, profiles = stage_native_inputs(
                root, [getattr(args, name) for name in names], args.hardware, fixture_profiles())
            for name, binary in zip(names, staged, strict=True):
                setattr(args, name, binary)
        result = exercise(args.manager, args.runtime, args.key_tool, args.connector, args.rtu, args.tcp, args.hardware, root,
            bootstrap=lambda info, start: composition(info, start, args.supervisor, args.updater, expected, actions,
                configure_network if args.qemu else None, generation_context=generation_context,
                native_confirm=scenario_fixture.confirm_native if scenario_fixture else None), profiles_override=profiles,
            tcp_port=15020 if args.qemu else None, interface=interface, address=address)
        print(json.dumps(result, separators=(',', ':')), flush=True)
        if scenario_fixture:
            print(json.dumps(scenario_fixture.complete(result), separators=(',', ':')), flush=True)
        elif args.qemu and Path('/etc/sbk-generation-lab.json').is_file():
            from gateway_generation import complete
            print(json.dumps(complete(result), separators=(',', ':')), flush=True)
    finally:
        if not args.qemu: temporary.cleanup()
    return 0


if __name__ == '__main__': sys.exit(main())
