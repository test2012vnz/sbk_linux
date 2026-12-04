"""Five-boot pre-confirm LAB observer; native Owner remains the authority."""
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import uuid

from gateway_generation_fallback import decode, exact, need, read, record_sector, sector_measurement, environment

MARKER = Path('/etc/sbk-preconfirm-lab.json')
STATE = Path('/state/preconfirm-progress.json')
FORMAT = 'sbk.edge.qemu.preconfirm-recovery'
STEPS = (('A', 0, 1, 'bootstrap'), ('B', 1, None, 'fault'), ('A', 1, None, 'source'),
         ('A', 1, 2, 'cold-source'), ('B', 2, None, 'candidate'))
COUNTERS = ((2, 0), (2, 0), (1, 0), (2, 0), (3, 0))
MACS = ('52:54:00:ab:00:01', '52:54:00:ab:00:02')


def selected(step):
    need(type(step) is int and 0 <= step < len(STEPS), 'preconfirm step')
    slot, generation, install, phase = STEPS[step]
    return dict(step=step, slot=slot, generation=generation, install_generation=install, phase=phase)


def validate_scope(value):
    need(type(value) is dict and type(value.get('owner_sha256')) is str
         and re.fullmatch('[0-9a-f]{64}', value['owner_sha256']) is not None, 'preconfirm Owner digest')
    need(exact(value, {'format': FORMAT, 'version': 1, 'owner_sha256': value['owner_sha256'],
                       'production_admission': False}), 'closed preconfirm fixture')
    return value


def native_scope():
    value = validate_scope(decode(read(MARKER)))
    need(os.geteuid() == 0 and os.uname().machine == 'aarch64' and os.statvfs('/').f_flag & os.ST_RDONLY,
         'readonly native ARM64 preconfirm LAB')
    with Path('/bin/rauc-health-owner-lab').open('rb') as stream:
        need(hashlib.file_digest(stream, 'sha256').hexdigest() == value['owner_sha256'], 'actual preconfirm Owner')
    need(exact(decode(read(Path('/etc/sbk-generation-lab.json'))),
               {'format': 'sbk.edge.qemu.generation-lab', 'version': 1, 'production_admission': False}),
         'preconfirm generation scope')
    return value


def validate_state(value):
    need(type(value) is dict and set(value) == {'step', 'boots', 'pair'} and type(value['step']) is int
         and 0 <= value['step'] <= len(STEPS) and type(value['boots']) is list and len(value['boots']) <= len(STEPS)
         and (value['pair'] is None or type(value['pair']) is dict), 'bounded preconfirm progress')
    boots = value['boots']
    need(len(boots) in (value['step'], value['step']+1), 'preconfirm progress cardinality')
    need(all(type(boot) is str and str(uuid.UUID(boot)) == boot and uuid.UUID(boot).int != 0 for boot in boots)
         and len(set(boots)) == len(boots), 'unique preconfirm boot UUIDs')
    return value


def state():
    return validate_state(decode(read(STATE)) if STATE.exists() else {'step': 0, 'boots': [], 'pair': None})


def store(value):
    validate_state(value)
    raw = (json.dumps(value, sort_keys=True)+'\n').encode(); need(len(raw) <= 4096, 'preconfirm state bytes')
    temporary = STATE.with_suffix('.next')
    fd = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        with os.fdopen(fd, 'wb', closefd=False) as stream:
            stream.write(raw); stream.flush(); os.fsync(fd)
    finally: os.close(fd)
    os.replace(temporary, STATE)
    fd = os.open(STATE.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try: os.fsync(fd)
    finally: os.close(fd)


def selection():
    native_scope(); current = state(); chosen = selected(current['step'])
    need(read(Path('/etc/sbk-slot'), 16).decode() == chosen['slot']+'\n'
         and 'rauc.slot='+chosen['slot'] in Path('/proc/cmdline').read_text().split(), 'preconfirm actual slot')
    release = 'B2' if chosen['generation'] == 2 else 'B1' if chosen['slot'] == 'B' else 'A0'
    need(read(Path('/etc/sbk-release'), 64).decode() == 'generation-'+release+'\n', 'preconfirm actual release')
    return current, chosen


def job():
    native_scope(); chosen = selected(state()['step'])
    return chosen['install_generation'] or chosen['generation']


def before_startup():
    current, chosen = selection(); step = chosen['step']
    need(len(current['boots']) == step, 'one startup per preconfirm step')
    boot = Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    sector = sector_measurement(); values = environment(sector)
    a, b = COUNTERS[step]
    need(values['BOOT_A_LEFT'] == str(a) and values['BOOT_B_LEFT'] == str(b), 'actual preconfirm consumed counters')
    memory = int(next(line.split()[1] for line in Path('/proc/meminfo').read_text().splitlines() if line.startswith('MemTotal:')))
    macs = sorted(path.joinpath('address').read_text().strip() for path in Path('/sys/class/net').iterdir() if path.name != 'lo')
    need(196608 <= memory <= 262144 and macs == sorted(MACS), 'preconfirm 256MiB/two NICs')
    record_sector('startup', step, chosen['slot'], sector)
    current['boots'].append(boot)
    if chosen['phase'] == 'fault':
        need(not Path('/run/sbk-root-confirmation').exists() and values['SBK_TRIAL_GENERATION'] == '1'
             and values['BOOT_ORDER'] == 'B A', 'single declared B1 fault before Owner')
        current['step'] += 1
    store(current)
    print(json.dumps({'event': 'uboot_preconfirm_startup', **chosen, 'boot': boot, 'a_left': a, 'b_left': b,
        'memtotal_kib': memory, 'macs': macs, 'production_admission': False}), flush=True)
    return chosen['phase'] == 'fault'


def scenario():
    current, chosen = selection()
    need(chosen['phase'] != 'fault' and len(current['boots']) == chosen['step']+1
         and current['boots'][-1] == Path('/proc/sys/kernel/random/boot_id').read_text().strip(), 'preconfirm gateway boot')
    if chosen['generation']:
        installed = decode(read(Path(f"/state/nor-guard/install-{chosen['generation']}-intent.json")))
        need(installed['generation'] == chosen['generation'] and installed['source_slot'] == 'A' and installed['target_slot'] == 'B',
             'preconfirm actual generation roles')
    actions = [] if chosen['install_generation'] is None else [
        [Path('/bin/rauc-install-lab'), '--install-generation'], [Path('/bin/rauc-trial-lab'), '--activate-generation']]
    return {**chosen, 'actions': actions}


def pre_action():
    _, chosen = selection()
    need(chosen['step'] == 3 and chosen['slot'] == 'A', 'preconfirm next install after cold source confirmation')
    record_sector('pre-action', chosen['step'], chosen['slot'], sector_measurement())


def confirm_native(gateway, info, settings, expected, memory, process_files):
    from gateway_rauc_health import confirm_gateway
    def observe(value):
        if value['event'] == 'owner_request_error':
            # A failing current Owner is a failed experiment, not a supported
            # negative result. Reap it through the common finally before exit.
            raise RuntimeError('preconfirm native request failed: '+value['reason'])
    return confirm_gateway(gateway, info, settings, expected, memory, process_files, observer=observe)


def complete(result):
    current, chosen = selection(); selected_step = scenario()
    need(result['slot'] == chosen['slot'] and result['telemetry_kw'] == 2.5 and result['catalog_ready']
         and result['lan_gate_closed'] and result['production_admission'] is False, 'preconfirm gateway result')
    pair = result['persistent_pair']
    need(current['pair'] is None or current['pair'] == pair, 'preconfirm persistent pair changed')
    current['pair'] = pair; last_good = None
    if chosen['generation']:
        need(result['native_updater_confirmed'] and not result['file_backend_only'], 'preconfirm native confirmation')
        revision = 2 if chosen['step'] == 3 else 1
        raw = read(Path(f"/state/nor-guard/last-good-{chosen['generation']}-{revision}.json"))
        good = decode(raw)
        need(good['format'] == 'sbk.edge.qemu.last-good' and good['version'] == 1
             and good['generation'] == chosen['generation'] and good['revision'] == revision
             and good['boot'] == current['boots'][-1] and good['running_slot'] == chosen['slot'], 'preconfirm current-boot proof')
        last_good = {'sha256': hashlib.sha256(raw).hexdigest(), 'record': good}
    if chosen['install_generation']:
        need(Path(f"/state/nor-guard/install-{chosen['install_generation']}-receipt.json").is_file()
             and Path(f"/state/nor-guard/activation-{chosen['install_generation']}-receipt.json").is_file(), 'preconfirm native install/activation')
    current['step'] += 1; store(current)
    return {'event': 'uboot_generation_step', **{key: value for key, value in selected_step.items() if key != 'actions'},
            'boot': current['boots'][-1], 'last_good': last_good, 'production_admission': False}


if __name__ == '__main__':
    need(sys.argv[1:] in (['--job'], ['--startup']), 'closed preconfirm fixture arguments')
    if sys.argv[1] == '--job': print(job())
    else: sys.exit(75 if before_startup() else 0)
