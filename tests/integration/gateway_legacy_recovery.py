"""Explicit old-Owner LAB scenario; this observer never grants native health."""
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
import uuid

sys.path[:] = [path for path in sys.path if path not in ('/lab/tests/integration', '/lab/tests/qemu')]
from gateway_generation_fallback import decode, exact, need, read, sector_measurement

SCOPE = Path('/run/legacy-probe/scope.json')
STATE = Path('/state/legacy-recovery-state.json')
OWNER_SHA = 'cf6d6530e9149e8c54d661ba21a5e809560dce11621cd9c8e41f3c2c074a0901'
FORMAT = 'sbk.edge.qemu.legacy-recovery'
MACS = ('52:54:00:ab:00:01', '52:54:00:ab:00:02')
PHASES = {'pre-confirm': ('bootstrap', 'fault', 'source'),
          'post-confirm': ('bootstrap', 'candidate', 'fault', 'fault', 'fault', 'source')}


class LegacyRejected(RuntimeError):
    def __init__(self, report):
        super().__init__('actual legacy Owner rejected source recovery')
        self.report = report


class NativeRequestRejected(RuntimeError):
    pass


def rejection_delta(before, after, record, boot, slot, sector, *, native_sha256):
    """Allow only a bound, unfinished admission/intent; never hide a commit."""
    need(all(after.get(name) == digest for name, digest in before.items()), 'legacy existing Root record changed/removed')
    added = sorted(set(after)-set(before))
    result = {'root_journal_unchanged': not added, 'added_root_records': added, 'pending_operation': None}
    if not added: return result
    compact = uuid.UUID(boot).hex
    admission_leaf = 'health-admission-'+compact+'.json'
    need(len(added) <= 2 and admission_leaf in added, 'legacy pending admission closure')
    def checked(leaf):
        raw = record(leaf)
        need(hashlib.sha256(raw).hexdigest() == after[leaf], 'legacy delta record hash')
        return decode(raw)
    admission = checked(admission_leaf)
    need(set(admission) == {'format', 'version', 'admission', 'native_sha256'}
         and admission['format'] == 'sbk.edge.native-health-admission' and type(admission['version']) is int
         and admission['version'] == 1 and type(admission['admission']) is str,
         'legacy pending admission shape')
    encoded = admission['admission'].encode()
    # Native digest covers captured image/context material, not this JSON text.
    need(type(native_sha256) is str and re.fullmatch('[0-9a-f]{64}', native_sha256) is not None
         and admission['native_sha256'] == native_sha256, 'legacy native admission digest binding')
    observation = decode(encoded)['observation']; binding = observation['binding']
    install = decode(record('install-1-intent.json'))
    need(observation['admitted'] is True and observation['current_boot'] == compact
         and binding['boot'] == compact and binding['slot'] == slot == install['source_slot']
         and binding['release'] == install['source_sha256'] and binding['job'] == install['job']
         and install['generation'] == 1 and install['target_slot'] == 'B', 'legacy pending admission binding')
    if len(added) == 1: return result
    leaf = next(name for name in added if name != admission_leaf)
    match = re.fullmatch(r'healthy-([0-9a-f]{32})-intent\.json', leaf)
    need(match is not None and int(match[1], 16) != 0, 'legacy delta is not a pending intent')
    intent = checked(leaf); context = intent['context']; request = decode(context['request'].encode())
    need(intent['format'] == 'sbk.edge.nor-guard-lab-intent' and type(intent['version']) is int and intent['version'] == 5
         and intent['production_admission'] is False and intent['boot'] == boot and intent['operation'] == match[1]
         and intent['action'] == 'rauc-healthy-'+slot and intent['before'] == sector
         and context['admission'] == admission['admission'] and context['native_admission_sha256'] == admission['native_sha256']
         and request['operation'] == match[1] and request['boot'] == compact and request['binding'] == binding
         and request['method'] == 'confirm' and request['kind'] == 'request'
         and type(intent['deadline_ms']) is int and type(intent['issued_monotonic_ms']) is int
         and 0 < intent['deadline_ms']-intent['issued_monotonic_ms'] <= 1000
         and request['deadline_ms'] == intent['deadline_ms'] and request['issued']['monotonic_ms'] == intent['issued_monotonic_ms'],
         'legacy pending intent scope/deadline')
    result['pending_operation'] = match[1]
    return result


def selected_phase(case, step):
    need(type(case) is str and case in PHASES and type(step) is int
         and 0 <= step < len(PHASES[case]), 'legacy phase selector')
    return PHASES[case][step]


def validate_scope(value):
    need(type(value) is dict and type(value.get('case')) is str and value['case'] in PHASES, 'legacy case')
    expected = {'format': FORMAT, 'version': 1, 'case': value['case'],
                'owner_sha256': OWNER_SHA, 'production_admission': False}
    need(exact(value, expected), 'closed legacy scope')
    return value


def sha_file(path):
    with Path(path).open('rb') as stream: return hashlib.file_digest(stream, 'sha256').hexdigest()


def native_scope():
    scope = validate_scope(decode(read(SCOPE)))
    need(os.geteuid() == 0 and os.uname().machine == 'aarch64', 'native ARM64 legacy LAB')
    need(os.statvfs('/').f_flag & os.ST_RDONLY and os.statvfs(SCOPE.parent).f_flag & os.ST_RDONLY,
         'legacy root and scope must be readonly')
    need(sha_file('/bin/rauc-health-owner-lab') == OWNER_SHA, 'actual frozen old Owner')
    need(exact(decode(read(Path('/etc/sbk-generation-lab.json'))),
               {'format': 'sbk.edge.qemu.generation-lab', 'version': 1, 'production_admission': False}),
         'old image generation marker')
    return scope


def state():
    value = decode(read(STATE)) if STATE.exists() else {'step': 0, 'boots': [], 'done': False}
    need(type(value) is dict and set(value) == {'step', 'boots', 'done'} and type(value['step']) is int
         and type(value['boots']) is list and len(value['boots']) <= 6 and type(value['done']) is bool,
         'legacy state shape')
    return value


def store(value):
    raw = (json.dumps(value, sort_keys=True) + '\n').encode()
    need(len(raw) <= 4096, 'legacy state quota')
    temporary = STATE.with_suffix('.next')
    descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        with os.fdopen(descriptor, 'wb', closefd=False) as stream:
            stream.write(raw); stream.flush(); os.fsync(descriptor)
    finally: os.close(descriptor)
    os.replace(temporary, STATE)
    descriptor = os.open(STATE.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try: os.fsync(descriptor)
    finally: os.close(descriptor)


def selection():
    scope = native_scope(); current = state()
    need(not current['done'], 'legacy cohort already complete')
    phase = selected_phase(scope['case'], current['step'])
    slot = 'A' if phase in ('bootstrap', 'source') else 'B'
    need(read(Path('/etc/sbk-slot'), 16).decode().strip() == slot
         and 'rauc.slot='+slot in Path('/proc/cmdline').read_text().split(), 'legacy actual slot')
    return scope, current, phase, slot


def scenario():
    _, current, phase, slot = selection()
    need(phase != 'fault', 'fault must stop before gateway startup')
    generation = 0 if phase == 'bootstrap' else 1
    if generation:
        installed = decode(read(Path('/state/nor-guard/install-1-intent.json')))
        need(installed['generation'] == 1 and installed['source_slot'] == 'A' and installed['target_slot'] == 'B',
             'legacy latest install scope')
        need(not Path('/state/nor-guard/install-2-intent.json').exists(), 'no undeclared generation')
    actions = [[Path('/bin/rauc-install-lab'), '--install-generation'],
               [Path('/bin/rauc-trial-lab'), '--activate-generation']] if phase == 'bootstrap' else []
    return {'step': current['step'], 'slot': slot, 'generation': generation,
            'install_generation': 1 if actions else None, 'actions': actions}


def snapshot(kind):
    need(kind in ('startup', 'owner-before', 'owner-after'), 'legacy snapshot kind')
    raw = sector_measurement()
    directory = Path('/state/legacy-snapshots'); directory.mkdir(mode=0o700, exist_ok=True)
    need(len(list(directory.iterdir())) < 12, 'legacy snapshot quota')
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    target = directory/(kind+'-'+boot+'.bin')
    with target.open('xb') as stream:
        os.chmod(target, 0o600); stream.write(raw); stream.flush(); os.fsync(stream.fileno())
    return hashlib.sha256(raw).hexdigest()


def before_startup():
    from gateway_generation_fallback import environment
    scope, current, phase, slot = selection()
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    need(all(row['boot'] != boot for row in current['boots']), 'fresh legacy boot')
    need(len(current['boots']) == current['step'], 'one startup per declared step')
    values = environment(sector_measurement())
    memory = int(next(line.split()[1] for line in Path('/proc/meminfo').read_text().splitlines() if line.startswith('MemTotal:')))
    macs = sorted(path.joinpath('address').read_text().strip() for path in Path('/sys/class/net').iterdir() if path.name != 'lo')
    need(196608 <= memory <= 262144 and macs == sorted(MACS), 'legacy RAM256MiB/two NICs')
    row = {'boot': boot, 'phase': phase, 'slot': slot, 'a_left': int(values['BOOT_A_LEFT']),
           'b_left': int(values['BOOT_B_LEFT']), 'sector_sha256': snapshot('startup')}
    current['boots'].append(row)
    if phase == 'fault': current['step'] += 1
    store(current)
    print(json.dumps({'event': 'uboot_legacy_startup', 'case': scope['case'], **row,
        'memtotal_kib': memory, 'macs': macs, 'native_authority': False}), flush=True)
    return phase == 'fault'


def journal_snapshot():
    root = Path('/state/nor-guard'); result = {}
    for path in sorted(root.iterdir()):
        if path.name == 'owner.lock': continue
        need(len(result) < 128 and path.name.endswith('.json'), 'bounded legacy Root namespace')
        result[path.name] = hashlib.sha256(read(path)).hexdigest()
    return result


def rejection_reason(error):
    chain = []; current = error
    for _ in range(6):
        if current is None: break
        chain.append(str(current)[:4096]); current = current.__context__
    for reason in ('generation health activation contradicted', 'install NOR primary scope'):
        if any(reason in text for text in chain): return reason
    return None


def confirm_native(gateway, info, settings, expected, memory, process_files):
    from gateway_rauc_health import confirm_gateway
    scope, _, phase, slot = selection()
    before = journal_snapshot(); sector = snapshot('owner-before')
    processes = {name: row['pid'] for name, row in gateway.snapshot().items()}
    need(gateway.health().get('trial_candidate'), 'actual service health before old Owner')
    print(json.dumps({'event': 'uboot_legacy_owner_attempt', 'case': scope['case'], 'phase': phase, 'slot': slot,
        'owner_sha256': OWNER_SHA, 'before_journal': before, 'before_sector_sha256': sector,
        'service_pids': processes, 'memory': memory.report(), 'native_authority': False}), flush=True)
    diagnostics = []; last_status = None; native_sha256 = None
    def observe(event):
        nonlocal last_status, native_sha256
        if event['event'] == 'owner_started':
            need(event['slot'] == slot and event['boot'] == uuid.UUID(Path('/proc/sys/kernel/random/boot_id').read_text().strip()).hex,
                 'legacy native start binding')
            native_sha256 = event['native_admission_sha256']
        if event == last_status: return
        last_status = event
        if len(diagnostics) < 16:
            diagnostics.append(event)
            print(json.dumps({'event': 'uboot_legacy_owner_diagnostic', 'diagnostic': event,
                'native_authority': False}), flush=True)
        if phase == 'source' and event['event'] == 'owner_request_error' and event['reason'] != 'other':
            # Raising runs confirm_once's existing finally: reap before raw audit.
            raise NativeRequestRejected(event['reason'])
    try:
        return confirm_gateway(gateway, info, settings, expected, memory, process_files, observer=observe)
    except (AssertionError, EOFError, BrokenPipeError, NativeRequestRejected) as error:
        reason = rejection_reason(error)
        if phase != 'source' or reason is None: raise
        gateway.drain(0.1)
        after = journal_snapshot(); final = snapshot('owner-after')
        need(final == sector, 'rejected legacy recovery mutated NOR')
        boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
        delta = rejection_delta(before, after, lambda leaf: read(Path('/state/nor-guard')/leaf), boot, slot, sector,
                                native_sha256=native_sha256)
        need({name: row['pid'] for name, row in gateway.snapshot().items()} == processes
             and gateway.health().get('trial_candidate'), 'services changed during old rejection')
        raise LegacyRejected({'event': 'uboot_legacy_result', 'case': scope['case'], 'slot': slot,
            'boot': boot,
            'owner_sha256': OWNER_SHA, 'native_owner_executed': True, 'recovery_supported': False,
            'reason': reason, **delta, 'NOR_unchanged': True, 'diagnostics': diagnostics,
            'memory': memory.report(), 'reader_first_rollout_verified': False, 'production_admission': False}) from error


def complete(result):
    scope, current, phase, _ = selection()
    need(phase in ('bootstrap', 'candidate', 'source') and result['catalog_ready'] and result['lan_gate_closed'],
         'legacy completion health')
    if phase == 'source':
        need(result['native_updater_confirmed'] and not result['file_backend_only'], 'native source confirmation required')
        current['done'] = True
    current['step'] += 1; store(current)
    if phase == 'source':
        return {'event': 'uboot_legacy_result', 'case': scope['case'], 'recovery_supported': True,
                'native_owner_executed': True, 'reader_first_rollout_verified': False, 'production_admission': False}
    return {'event': 'uboot_legacy_step', 'case': scope['case'], 'phase': phase,
            'native_confirmed': result['native_updater_confirmed'] and not result['file_backend_only'],
            'production_admission': False}


def main():
    need(sys.argv[1:] in (['--startup'], ['--gateway']), 'closed legacy arguments')
    if sys.argv[1] == '--startup': return 75 if before_startup() else 0
    import gateway_image_boot
    sys.argv = ['gateway_image_boot', '--qemu', '--legacy-recovery-lab']
    try: return gateway_image_boot.main()
    except LegacyRejected as error:
        current = state(); current['done'] = True; store(current)
        print(json.dumps(error.report), flush=True)
        return 0  # Experiment completed; report explicitly says recovery is unsupported.


if __name__ == '__main__':
    # gateway_image_boot imports this same callback by its normal module name.
    sys.modules['gateway_legacy_recovery'] = sys.modules[__name__]
    sys.exit(main())
