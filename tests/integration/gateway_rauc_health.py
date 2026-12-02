"""QEMU-only native Root owner/main handoff; no synthetic admission backend."""
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import time
from types import SimpleNamespace


def confirm_gateway(gateway, info, settings, expected, memory, process_files):
    assert Path('/etc/sbk-health-owner').read_text() == 'native-health-owner-v1\n'
    assert os.uname().machine == 'aarch64' and os.geteuid() == 0
    if Path('/etc/sbk-health-no-effect').is_file() and Path('/etc/sbk-slot').read_text() == 'B\n':
        from gateway_rauc_no_effect import confirm_no_effect
        return confirm_no_effect(gateway, info, settings, expected, memory, process_files)
    recovery = None
    recovery_enabled = Path('/etc/sbk-health-recovery').exists()
    if recovery_enabled:
        from gateway_rauc_recovery import inject
        recovery = inject(gateway, info, settings, memory)
    config = Path('/run/gateway-health-owner.json')
    identity = {key: info['catalog_credentials'][key] for key in ('uid', 'gid')}
    config.write_text(json.dumps({'format': 'sbk.edge.qemu.health-owner', 'version': 1,
        'catalog': settings, 'identity': identity})); config.chmod(0o600)
    owner = subprocess.Popen(['/bin/rauc-health-owner-lab', '--serve', str(config)],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    buffers = {owner.stdout: bytearray(), owner.stderr: bytearray()}
    slot = Path('/etc/sbk-slot').read_text().strip()
    negative = slot == 'B' and Path('/etc/sbk-trial-mode').read_text() == 'fallback\n'
    started = ready = confirmed = status = processes = None
    resumed = False
    stopped_runtime = None
    fault_since = None
    deadline = time.monotonic() + 180
    try:
        while True:
            gateway.drain(0.02); memory.sample()
            assert gateway.child.poll() is None, 'supervisor exited during native confirmation'
            assert time.monotonic() < deadline, ('native health owner deadline', owner.poll(), bytes(buffers[owner.stderr])[-4096:])
            for stream in select.select(list(buffers), [], [], 0.02)[0]:
                data = os.read(stream.fileno(), 4096)
                if not data:
                    assert owner.poll() is None, ('Root owner exited early', owner.poll(), bytes(buffers[owner.stderr])[-8192:])
                    continue
                buffers[stream].extend(data)
                assert len(buffers[stream]) <= 65536, 'bounded owner output'
                if stream is owner.stderr: continue
                while b'\n' in buffers[stream]:
                    line, _, rest = buffers[stream].partition(b'\n'); buffers[stream][:] = rest
                    event = json.loads(line)
                    if event['event'] == 'uboot_health_owner_started': started = event
                    if event['event'] == 'update_ready':
                        assert started and event['owner_updater_pid'] == started['updater_pid']
                        assert event['development_confirmation_channel'] and not event['development_file_backend']
                        ready = event
                        proxy = SimpleNamespace(child=SimpleNamespace(pid=started['updater_pid']))
                        processes = process_files(gateway, proxy, expected)
                        if negative and stopped_runtime is None:
                            stopped_runtime = gateway.snapshot()['runtime']['pid']
                            os.kill(stopped_runtime, signal.SIGSTOP); fault_since = time.monotonic()
                    if event['event'] == 'uboot_scoped_confirmation':
                        assert not negative, 'unhealthy B was physically confirmed'
                        confirmed = event
                    if event['event'] == 'uboot_health_resume':
                        assert recovery is not None and event['physical_dispatches_this_process'] == 0
                        resumed = True; confirmed = event
                    if event['event'] == 'update_status': status = event
                    # The independent host verifier consumes native proof events.
                    if event['event'].startswith('uboot_'):
                        print(json.dumps(event, separators=(',', ':')), flush=True)
            assert owner.poll() is None, ('Root owner failure', owner.returncode, bytes(buffers[owner.stderr])[-8192:])
            if negative:
                if fault_since is not None and time.monotonic() - fault_since >= 8:
                    assert ready and status and status['phase'] != 3 and confirmed is None
                    break
            elif confirmed and status and status['phase'] == 3:
                assert ready and status['confirm_calls'] == (0 if resumed else 1) and status['journal_phase'] == 3
                assert status['operation'] == confirmed['operation'] and confirmed['updater_pid'] == started['updater_pid']
                journal = json.loads((Path('/run/sbk-root-confirmation') / ready['boot'] / 'journal/trial-state.json').read_text())['payload']
                assert journal['trial']['phase'] == 3 and journal['trial']['operation'] == confirmed['operation']
                break
        assert started and ready and processes
        if negative:
            boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
            for path in Path('/state/nor-guard').glob('healthy-*-intent.json'):
                assert json.loads(path.read_text())['boot'] != boot, 'fault boot received physical intent'
        result = {'confirmed': not negative, 'processes': processes, 'job': started['job'], 'resumed': resumed,
            'operation': confirmed['operation'] if confirmed else None, 'native_admission_sha256': started['native_admission_sha256'],
            'service_fault': 'runtime_sigstop' if negative else None, 'root_gate_verified': not negative,
            'file_backend_only': False, 'main_status': status}
        if recovery_enabled:
            from gateway_rauc_recovery import snapshot, finish
            records = snapshot(result['operation']); finish(recovery, result, records)
        return result
    finally:
        if owner.poll() is None:
            try: owner.stdin.write(b'quit\n'); owner.stdin.flush(); owner.wait(timeout=12)
            except (BrokenPipeError, subprocess.TimeoutExpired): owner.kill(); owner.wait(timeout=3)
        if stopped_runtime is not None:
            os.kill(stopped_runtime, signal.SIGCONT)
        error = bytes(buffers[owner.stderr]) + owner.stderr.read(65537)
        for stream in (owner.stdin, owner.stdout, owner.stderr): stream.close()
        if owner.returncode != 0 and error: print(error[-8192:].decode(errors='replace'), file=sys.stderr, flush=True)
        if owner.returncode != 0:
            print(json.dumps({'event': 'uboot_health_owner_diagnostic', 'started': started, 'ready': ready, 'status': status}), file=sys.stderr, flush=True)
            for path in Path('/run/sbk-root-confirmation').glob('*/main.err'):
                print(path.read_bytes()[:8192].decode(errors='replace'), file=sys.stderr, flush=True)
        assert owner.returncode == 0, ('Root owner cleanup', owner.returncode, error[-8192:])
