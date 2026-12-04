"""Explicit QEMU-only reciprocal OTA scenario, separate from journal authority."""
import json
import hashlib
import fcntl
import os
import stat
from pathlib import Path

PROGRESS = Path('/state/generation-progress.json')
MARKER = Path('/etc/sbk-generation-lab.json')
STEPS = (('A', 0, 1), ('B', 1, None), ('B', 1, 2), ('A', 2, None), ('A', 2, None))


def validate_resume(raw, boot, slot, actual_nor):
    """Observer gate only; a fresh native Owner must authenticate the evidence."""
    intent, receipt, plan, good, main = (json.loads(raw[name]) for name in ('intent', 'receipt', 'plan', 'good', 'main'))
    operation = intent['operation']
    assert len(operation) == 32 and set(operation) <= set('0123456789abcdef')
    assert intent['format'] == 'sbk.edge.nor-guard-lab-intent' and intent['version'] == 5
    assert receipt['format'] == 'sbk.edge.nor-guard-lab-receipt' and receipt['version'] == 5
    assert intent['boot'] == receipt['boot'] == good['boot'] == boot and good['running_slot'] == slot
    assert intent['action'] == receipt['action'] == 'rauc-healthy-' + slot
    assert operation == receipt['operation'] == good['operation'] == main['payload']['trial']['operation']
    assert main['payload']['trial']['phase'] in (2, 3)
    assert intent['context'] == receipt['context'] and intent['after'] == receipt['after'] == actual_nor == good['nor']['sector_sha256']
    assert receipt['resolved_by_readback'] is True and receipt['child_quiesced'] is True
    assert receipt['completion_ack_used'] is False and receipt['effect_dispatches'] == 1 and receipt['install_authority'] is False
    assert plan['format'] == 'sbk.edge.qemu.health-plan' and plan['version'] == 1 and plan['expected_last_good'] == good
    assert good['format'] == 'sbk.edge.qemu.last-good' and good['version'] == 1
    assert good['health_intent_sha256'] == hashlib.sha256(raw['intent']).hexdigest()
    assert good['health_receipt_sha256'] == hashlib.sha256(raw['receipt']).hexdigest()
    requester = intent['context']['requester']
    return {'boot': boot, 'operation': operation, 'origin_updater_pid': requester['pid'],
        'native_admission_sha256': intent['context']['native_admission_sha256'],
        'readback_sha256': actual_nor, 'receipt_sha256': hashlib.sha256(raw['receipt']).hexdigest(),
        'last_good_sha256': hashlib.sha256(raw['good']).hexdigest()}


def committed_resume(info):
    assert os.geteuid() == 0 and os.uname().machine == 'aarch64' and MARKER.is_file()
    from gateway_rauc_recovery import protected_file
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    slot = Path('/etc/sbk-slot').read_text().strip()
    journal = Path('/state/nor-guard')
    lease = os.open(journal / 'owner.lock', os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        identity = os.fstat(lease)
        assert stat.S_ISREG(identity.st_mode) and identity.st_uid == identity.st_gid == 0 and identity.st_nlink == 1
        fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
        paths = list(journal.glob('healthy-*-intent.json')); assert len(paths) <= 128
        current = []
        for path in paths:
            contents = protected_file(path)
            if json.loads(contents)['boot'] == boot: current.append(contents)
        assert len(current) == 1
        intent = json.loads(current[0]); operation = intent['operation']
        assert len(operation) == 32 and set(operation) <= set('0123456789abcdef')
        plan = protected_file(journal / ('health-plan-' + operation + '.json'))
        expected = json.loads(plan)['expected_last_good']
        generation, revision = expected['generation'], expected['revision']
        assert type(generation) is int and generation > 0 and type(revision) is int and revision > 0
        main = Path('/run/sbk-root-confirmation') / boot.replace('-', '') / 'journal/trial-state.json'
        raw = {'intent': current[0], 'receipt': protected_file(journal / ('healthy-' + operation + '-receipt.json')),
            'plan': plan, 'good': protected_file(journal / f'last-good-{generation}-{revision}.json'),
            'main': protected_file(main, uid=info['catalog_credentials']['uid'], maximum=8192)}
        nor = os.open('/dev/mtd0', os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW)
        try:
            assert stat.S_ISCHR(os.fstat(nor).st_mode)
            sector = os.pread(nor, 262144, 67108864); assert len(sector) == 262144
        finally: os.close(nor)
        return validate_resume(raw, boot, slot, hashlib.sha256(sector).hexdigest())
    finally: os.close(lease)


def scenario():
    marker = json.loads(MARKER.read_text())
    fallback = marker.get('version') == 2
    if fallback:
        from gateway_generation_fallback import MARKER as expected, STEPS as steps, exact, history
        assert exact(marker, expected)
    else:
        assert marker == {'format': 'sbk.edge.qemu.generation-lab', 'version': 1, 'production_admission': False}
        steps = STEPS
    progress = json.loads(PROGRESS.read_text()) if PROGRESS.exists() else {'step': 0}
    assert set(progress) == {'step'} and type(progress['step']) is int and 0 <= progress['step'] < len(steps)
    slot, generation, install = steps[progress['step']]
    if fallback and progress['step'] >= 5: assert len(history()['boots']) == 3
    assert Path('/etc/sbk-slot').read_text() == slot + '\n'
    if generation:
        intent = json.loads(Path(f'/state/nor-guard/install-{generation}-intent.json').read_text())
        role = 'source_slot' if fallback and progress['step'] in (5, 6) else 'target_slot'
        assert intent['generation'] == generation and intent[role] == slot
    actions = [] if install is None else [
        [Path('/bin/rauc-install-lab'), '--install-generation'],
        [Path('/bin/rauc-trial-lab'), '--activate-generation']]
    return {'step': progress['step'], 'slot': slot, 'generation': generation,
            'install_generation': install, 'actions': actions}


def complete(result):
    selected = scenario()
    assert result['slot'] == selected['slot'] and result['telemetry_kw'] == 2.5
    assert result['catalog_ready'] and result['lan_gate_closed'] and result['production_admission'] is False
    last_good = None
    if selected['generation']:
        assert result['native_updater_confirmed'] and not result['file_backend_only']
        proofs = sorted(Path('/state/nor-guard').glob(f"last-good-{selected['generation']}-*.json"))
        assert proofs, 'native confirmation must persist a last-good proof'
        latest = max(proofs, key=lambda path: int(path.stem.rsplit('-', 1)[1]))
        raw = latest.read_bytes()
        last_good = {'sha256': hashlib.sha256(raw).hexdigest(), 'record': json.loads(raw)}
    if selected['install_generation']:
        number = selected['install_generation']
        assert Path(f'/state/nor-guard/install-{number}-receipt.json').is_file()
        assert Path(f'/state/nor-guard/activation-{number}-receipt.json').is_file()
    temporary = PROGRESS.with_suffix('.next')
    with temporary.open('x') as stream:
        stream.write(json.dumps({'step': selected['step'] + 1}) + '\n')
        stream.flush(); os.fsync(stream.fileno())
    os.replace(temporary, PROGRESS)
    directory = os.open(PROGRESS.parent, os.O_RDONLY | os.O_DIRECTORY)
    try: os.fsync(directory)
    finally: os.close(directory)
    capacity = {}
    if os.path.lexists('/etc/sbk-health-capacity.json') and selected['generation']:
        from gateway_health_capacity import observe
        good = last_good['record']
        capacity['health_capacity'] = observe(Path('/state'),Path('/state/nor-guard'),selected['generation'],good['operation'],good['revision'],good['boot'])
    return {'event': 'uboot_generation_step', **{key: value for key, value in selected.items() if key != 'actions'}, **capacity,
            'boot': Path('/proc/sys/kernel/random/boot_id').read_text().strip(), 'last_good': last_good,
            'production_admission': False}
