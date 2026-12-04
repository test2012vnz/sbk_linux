"""Eleven real boots with a declared startup fault and independent disk audit."""
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import time
import uuid

from ota_uboot_lab import ENV_BYTES, FLASH_BYTES, MACS, TAIL_OFFSET, TAIL_SENTINEL, decode_environment, sha
from ota_generation_lab import verify_boot as verify_prefix, write_json

MARKER = {'format': 'sbk.edge.qemu.generation-lab', 'version': 2,
          'scenario': 'post-confirm-fallback-v1', 'production_admission': False}
SCHEDULE = {'format': 'sbk.edge.qemu.startup-fault', 'version': 1, 'slot': 'A',
            'release': 'generation-A2', 'step': 5, 'attempts': 3,
            'cutpoint': 'before_gateway_startup', 'production_admission': False}
SECTOR_BYTES = 262144
COUNTERS = ((2, 0), (2, 0), (2, 2), (0, 3), (2, 3), (2, 3), (1, 3), (0, 3), (0, 2), (0, 2), (0, 3))
SLOTS = ('A', 'B', 'B', 'A', 'A', 'A', 'A', 'A', 'B', 'B', 'A')


def need(condition, message):
    if not condition: raise ValueError(message)


def digest(raw): return hashlib.sha256(raw).hexdigest()


def pairs(items):
    result = {}
    for key, value in items:
        need(key not in result, 'duplicate audit field'); result[key] = value
    return result


def decode(raw):
    need(0 < len(raw) <= 4096 and b'\0' not in raw, 'audit record bound')
    return json.loads(raw, object_pairs_hook=pairs)


def event(observed, name):
    values = [row for row in observed['events'] if row.get('event') == name]
    need(len(values) == 1, 'event cardinality: ' + name)
    return values[0]


def stable(sector, source, *, both=False, restored=None):
    values = decode_environment(sector[:ENV_BYTES])
    if restored: values.update(restored)
    canonical = b''
    for key, value in sorted(values.items()):
        if key == 'BOOT_'+source+'_LEFT' or (both and key in ('BOOT_A_LEFT', 'BOOT_B_LEFT')): value = '0'
        canonical += (key+'='+value).encode('ascii') + b'\0'
    need(len(canonical) < ENV_BYTES-4, 'canonical NOR bound')
    return digest(canonical.ljust(ENV_BYTES-4, b'\0') + sector[ENV_BYTES:])


def stamp(sector, source, *, both=False):
    values = decode_environment(sector[:ENV_BYTES]); other = 'B' if source == 'A' else 'A'
    return {'sector_sha256': digest(sector), 'stable_sha256': stable(sector, source, both=both),
            'source_attempts': int(values['BOOT_'+source+'_LEFT']), 'target_attempts': int(values['BOOT_'+other+'_LEFT'])}


def actual_sector(prepared, *, erased_initial=False):
    path = Path(prepared['envstore']); info = path.lstat()
    need(stat.S_ISREG(info.st_mode) and info.st_nlink == 1 and info.st_size == FLASH_BYTES, 'regular isolated NOR image')
    with path.open('rb') as stream:
        sector = stream.read(SECTOR_BYTES); outside = hashlib.file_digest(stream, 'sha256').hexdigest()
    need(len(sector) == SECTOR_BYTES and sector[TAIL_OFFSET:TAIL_OFFSET+len(TAIL_SENTINEL)] == TAIL_SENTINEL, 'actual NOR tail')
    if erased_initial: need(sector[:ENV_BYTES] == b'\xff'*ENV_BYTES, 'fresh initial NOR must be erased before provisioning')
    else: decode_environment(sector[:ENV_BYTES])
    return sector, outside


class DiskAudit:
    """Read only the quiescent regular ext4 image; dump protected named files."""
    def __init__(self, output, prepared, index):
        need(re.fullmatch(r'/var/tmp/[a-zA-Z0-9._/-]+', str(output)) is not None, 'audit output path')
        self.image = Path(next(row for row in prepared['disks'] if row['name'] == 'journal')['file'])
        info = self.image.lstat()
        need(self.image.resolve().parent == output.resolve() and stat.S_ISREG(info.st_mode) and info.st_nlink == 1,
             'isolated journal image')
        self.root = output / ('audit-'+str(index).zfill(2)); self.root.mkdir(mode=0o700)
        self.cache = {}

    def debugfs(self, command):
        result = subprocess.run(['debugfs', '-R', command, str(self.image)], capture_output=True, timeout=10)
        need(result.returncode == 0 and len(result.stdout) <= 65536 and len(result.stderr) <= 4096, 'bounded readonly debugfs')
        return result.stdout

    def read(self, path, maximum=4096):
        if path in self.cache: return self.cache[path]
        need(re.fullmatch(r'/(?:nor-guard/)?[a-z0-9.-]+', path) is not None, 'closed audit file path')
        attributes = self.debugfs('stat '+path).decode()
        mode = re.search(r'Type:\s+regular\s+Mode:\s+([0-7]+)', attributes)
        owner = re.search(r'User:\s+(\d+)\s+Group:\s+(\d+)', attributes)
        size = re.search(r'\bSize:\s+(\d+)', attributes); links = re.search(r'Links:\s+(\d+)', attributes)
        need(mode and int(mode[1], 8) == 0o600 and owner and owner[1] == owner[2] == '0' and size and links
             and int(links[1]) == 1 and 0 <= int(size[1]) <= maximum, 'protected disk audit file: '+path)
        target = self.root / path.lstrip('/').replace('/', '-')
        self.debugfs('dump -p '+path+' '+str(target))
        need(target.is_file() and not target.is_symlink() and target.stat().st_size == int(size[1]), 'exact bounded dump')
        raw = target.read_bytes(); self.cache[path] = raw; return raw

    def record(self, leaf):
        raw = self.read('/nor-guard/'+leaf); return raw, decode(raw)

    def snapshot(self, observation, kind):
        row = event(observation, 'uboot_generation_'+kind.replace('-', '_')+'_nor')
        boot = str(uuid.UUID(row['boot']))
        leaf = 'generation-'+kind+'-sector-'+boot.replace('-', '')+'.bin'
        need(row['file'] == leaf and row['bytes'] == SECTOR_BYTES and row['production_admission'] is False
             and row['effect_dispatches'] == 0, 'snapshot event binding')
        raw = self.read('/'+leaf, SECTOR_BYTES)
        need(len(raw) == SECTOR_BYTES and digest(raw) == row['sha256'], 'exact startup/effect sector')
        decode_environment(raw[:ENV_BYTES]); return raw

    def namespace(self):
        lines = self.debugfs('ls -p /nor-guard').decode().splitlines(); names = []
        pattern = (r'(owner\.lock|(?:install|activation|disarm)-[1-3]-(?:intent|receipt)\.json|'
                   r'last-good-[1-3]-[1-4]\.json|health-plan-[0-9a-f]{32}\.json|'
                   r'healthy-[0-9a-f]{32}-(?:intent|receipt|outcome)\.json|'
                   r'health-admission-[0-9a-f]{32}\.json|fallback-[1-3]-[0-9a-f]{32}\.json)')
        for line in lines:
            if not line.strip(): continue
            fields = line.split('/'); need(len(fields) >= 7, 'journal listing shape')
            name = fields[5]
            if name in ('.', '..'): continue
            need(re.fullmatch(pattern, name) is not None and name not in names and len(names) < 128, 'journal closure/no staging')
            names.append(name)
        need('owner.lock' in names, 'journal owner lock')
        return {name: digest(self.read('/nor-guard/'+name)) for name in sorted(names)}


def verify_common(observed, index, previous):
    need(type(index) is int and 0 <= index < 11, 'fallback physical boot bound')
    fault = 5 <= index <= 7
    row = event(observed, 'uboot_generation_fault_boot' if fault else 'uboot_generation_boot_complete')
    boot = row['boot']; need(str(uuid.UUID(boot)) == boot and uuid.UUID(boot).int != 0 and boot not in previous, 'distinct actual boot ID')
    slot = SLOTS[index]; a, b = COUNTERS[index]
    need(observed['selections'] == [f'SBK_BOOT_SELECTION slot={slot} A={a} B={b}'], 'actual fallback selection/counters')
    device = '1:0' if slot == 'A' else '2:0'
    need(observed['kernels'] == [f'SBK_BOOT_KERNEL slot={slot} device={device}'] and row['slot'] == slot, 'actual fallback kernel/root')
    need(type(row['memtotal_kib']) is int and 196608 <= row['memtotal_kib'] <= 262144
         and sorted(row['macs']) == sorted(MACS) and row['production_admission'] is False, '256 MiB/two NIC LAB boundary')
    startup = event(observed, 'uboot_generation_startup_nor')
    logical = index if index < 5 else 5 if fault else index-3
    need(startup['boot'] == boot and startup['slot'] == slot and type(startup['step']) is int and startup['step'] == logical,
         'startup measurement boot/step')
    native = event(observed, 'uboot_native_source')
    need(native['version'] == 2 and native['boot'] == boot.replace('-', '') and native['slot'] == slot
         and native['root_serial'] == 'SBKLAB-'+slot and native['install_authority'] is False and native['mapping_reordered'] is True,
         'actual native root/device identity')
    attempts = {row['bootname']: row['remaining'] for row in native['attempts']}
    need(len(native['attempts']) == 2 and all(type(value) is int for value in attempts.values())
         and attempts == {'A': a, 'B': b}, 'native counter observation')
    if fault:
        need(type(row['attempt']) is int and type(row['a_left']) is int and type(row['b_left']) is int
             and row['attempt'] == index-4 and (row['a_left'], row['b_left']) == (a, b)
             and row['cutpoint'] == 'before_gateway_startup' and row['native_health_started'] is False
             and row['effect_dispatches'] == 0, 'intentional startup fault scope')
        forbidden = ('uboot_gateway_health', 'uboot_generation_step', 'uboot_scoped_confirmation', 'uboot_generation_health_source',
                     'uboot_generation_installed', 'uboot_generation_activated', 'uboot_generation_fallback_observed',
                     'uboot_generation_recovery_health_confirmed', 'update_ready')
        need(not any(item.get('event') in forbidden or item.get('event', '').startswith('uboot_health_')
                     for item in observed['events']), 'fault boot must not start/confirm health')
    return row


def audit_install(audit, prepared, generation, *, source=None, source_release=None):
    raw, installed = audit.record(f'install-{generation}-intent.json')
    receipt_raw, receipt = audit.record(f'install-{generation}-receipt.json')
    active_raw, active = audit.record(f'activation-{generation}-intent.json')
    _, activated = audit.record(f'activation-{generation}-receipt.json')
    need((source is None) == (source_release is None), 'explicit install role and release must be paired')
    if source is None: source, source_release = ('A', 'A0') if generation == 1 else ('B', 'B1')
    need(source in ('A', 'B') and source_release in prepared['generation_images'], 'expected install role/release')
    target = 'B' if source == 'A' else 'A'
    source_image = prepared['generation_images'][source_release]['sha256']
    policy = prepared['generation_policies'][generation-1]
    need(installed['format'] == 'sbk.edge.qemu.install-intent' and installed['version'] == 1
         and installed['generation'] == generation and installed['source_slot'] == source and installed['target_slot'] == target
         and installed['source_sha256'] == source_image and installed['candidate_sha256'] == policy['image_sha256']
         and installed['job'] == policy['job'] and installed['release_sha256'] == policy['release_sha256']
         and installed['bundle_sha256'] == policy['bundle_sha256']
         and installed['policy_sha256'] == prepared['generation_policy_sha256'][generation-1], 'exact install release/image/job')
    need(receipt['format'] == 'sbk.edge.qemu.install-receipt' and receipt['version'] == 1
         and receipt['intent_sha256'] == digest(raw) and receipt['outcome'] == 'installed' and receipt['recovered'] is False,
         'installed receipt raw binding')
    need(active['format'] == 'sbk.edge.qemu.activation-intent' and active['version'] == 1
         and activated['format'] == 'sbk.edge.qemu.activation-receipt' and activated['version'] == 1
         and active['install_intent_sha256'] == digest(raw) and active['install_receipt_sha256'] == digest(receipt_raw)
         and activated['intent_sha256'] == digest(active_raw) and activated['outcome'] == 'activated'
         and activated['recovered'] is False, 'activated exact install pair')
    if generation > 1:
        _, disarm = audit.record(f'disarm-{generation}-intent.json')
        previous_revision = 2 if generation == 2 else 4
        previous_raw, _ = audit.record(f'last-good-{generation-1}-{previous_revision}.json')
        need(disarm['source_confirmation_sha256'] == digest(previous_raw) and disarm['install_intent_sha256'] == digest(raw),
             'next install must bind actual previous source confirmation')
    return installed, digest(raw), digest(active_raw)


def audit_good(audit, prepared, observed, generation, revision, startup, after, *, install_source=None, install_release=None):
    raw, good = audit.record(f'last-good-{generation}-{revision}.json')
    installed, install_sha, active_sha = audit_install(audit, prepared, generation, source=install_source, source_release=install_release)
    boot = event(observed, 'uboot_generation_boot_complete')['boot']; slot = good['running_slot']
    current = event(observed, 'uboot_generation_step')['last_good']; proof = event(observed, 'uboot_scoped_confirmation')
    need(slot == event(observed, 'uboot_generation_boot_complete')['slot'], 'health proof actual running slot')
    need(good['format'] == 'sbk.edge.qemu.last-good' and good['version'] == 1 and good['generation'] == generation
         and good['revision'] == revision and good['boot'] == boot and current['sha256'] == digest(raw)
         and current['record'] == good and good['install_sha256'] == install_sha and good['activation_sha256'] == active_sha,
         'last-good exact record/boot/revision')
    previous = '' if revision == 1 else digest(audit.record(f'last-good-{generation}-{revision-1}.json')[0])
    need(good['previous_sha256'] == previous, 'last-good raw predecessor chain')
    candidate = slot == installed['target_slot']
    need(good['source_sha256'] == installed['candidate_sha256' if candidate else 'source_sha256']
         and good['other_sha256'] == installed['source_sha256' if candidate else 'candidate_sha256'], 'health actual image role')
    operation = good['operation']; need(re.fullmatch('[0-9a-f]{32}', operation) is not None, 'health operation')
    before_values = decode_environment(startup[:ENV_BYTES]); expected_values = dict(before_values)
    expected_values.update(BOOT_ORDER=slot+' '+('B' if slot == 'A' else 'A'), SBK_HEALTH_OP=operation, SBK_HEALTH_BOOT=boot)
    expected_values['BOOT_'+slot+'_LEFT'] = '3'
    need(decode_environment(after[:ENV_BYTES]) == expected_values and startup[ENV_BYTES:] == after[ENV_BYTES:],
         'health may change only its counter/order/markers')
    intent_raw, intent = audit.record('healthy-'+operation+'-intent.json')
    receipt_raw, receipt = audit.record('healthy-'+operation+'-receipt.json')
    _, plan = audit.record('health-plan-'+operation+'.json')
    need(intent['format'] == 'sbk.edge.nor-guard-lab-intent' and receipt['format'] == 'sbk.edge.nor-guard-lab-receipt'
         and good['health_intent_sha256'] == digest(intent_raw) and good['health_receipt_sha256'] == digest(receipt_raw)
         and intent['context'] == receipt['context'] and intent['version'] == receipt['version'] == 5,
         'full original health evidence')
    need(intent['boot'] == receipt['boot'] == boot and intent['operation'] == receipt['operation'] == operation
         and intent['action'] == receipt['action'] == 'rauc-healthy-'+slot
         and intent['before'] == digest(startup) and intent['after'] == receipt['after'] == digest(after), 'exact native before/after measurement')
    need(good['nor'] == stamp(after, slot) and plan['before'] == stamp(startup, slot, both=True), 'independent canonical NOR stamps')
    expected = dict(plan['expected_last_good']); compared = dict(good); compared['health_receipt_sha256'] = expected['health_receipt_sha256']
    need(plan['format'] == 'sbk.edge.qemu.health-plan' and plan['version'] == 1
         and compared == expected and receipt['effect_dispatches'] == 1 and receipt['resolved_by_readback'] is True
         and receipt['child_quiesced'] is True and receipt['completion_ack_used'] is False and receipt['install_authority'] is False,
         'prepared plan and readback scope')
    request = json.loads(intent['context']['request'], object_pairs_hook=pairs)
    window = request['deadline_ms']-request['issued']['monotonic_ms']
    need(0 < window <= 1000 and request['binding']['slot'] == slot and request['binding']['job'] == installed['job']
         and request['binding']['release'] == good['source_sha256'], 'original operation window/release binding')
    need(proof['operation'] == operation and proof['readback_sha256'] == digest(after) and proof['effect_dispatches'] == 1
         and proof['journal_version'] == 5 and proof['boot'].replace('-', '') == boot.replace('-', ''), 'actual physical health proof')
    return good, digest(raw)


def verify_recovered(prepared, observed, index):
    step, generation, revision = {8: (5, 2, 3), 9: (6, 2, 4), 10: (7, 3, 1)}[index]
    state = event(observed, 'uboot_generation_step'); health = event(observed, 'uboot_gateway_health')
    boot = event(observed, 'uboot_generation_boot_complete'); proof = event(observed, 'uboot_scoped_confirmation')
    need(state['step'] == step and state['slot'] == boot['slot'] == health['slot'] == SLOTS[index]
         and state['boot'] == boot['boot'] == health['boot'], 'recovery source step/identity')
    good = state['last_good']['record']; image = 'B1' if index < 10 else 'A3'; other = 'A2' if index < 10 else 'B1'
    need(good['generation'] == generation and good['revision'] == revision and good['running_slot'] == SLOTS[index]
         and good['source_sha256'] == prepared['generation_images'][image]['sha256']
         and good['other_sha256'] == prepared['generation_images'][other]['sha256'], 'recovery current image proof')
    need(health['catalog_ready'] and health['lan_gate_closed'] and health['telemetry_kw'] == 2.5
         and health['native_updater_confirmed'] and health['rauc_health_grant_verified'] and not health['file_backend_only']
         and health['production_admission'] is False, 'recovery actual gateway health')
    sources = [row for row in observed['events'] if row.get('event') == 'uboot_generation_health_source']
    recoveries = [row for row in observed['events'] if row.get('event') == 'uboot_generation_transport_recovery']
    need(len(recoveries) <= 1 and len(sources) == 1+len(recoveries) and sources[-1]['binding']['generation'] == generation,
         'bounded recovery transport handoff')
    if recoveries:
        resumed = event(observed, 'uboot_health_resume'); recovery = recoveries[0]
        need(recovery['operation'] == resumed['operation'] == proof['operation'] and recovery['physical_regrant'] is False
             and resumed['physical_dispatches_this_process'] == 0, 'same operation without physical regrant')
    incidents = [row for row in observed['events'] if row.get('event') == 'uboot_generation_fallback_observed']
    confirmed = [row for row in observed['events'] if row.get('event') == 'uboot_generation_recovery_health_confirmed']
    if index == 8:
        need(len(incidents) == len(confirmed) == 1+len(recoveries), 'recovery incident and source health cardinality')
        policy = prepared['generation_policies'][1]
        for row in incidents+confirmed:
            need(row['generation'] == 2 and row['boot'] == boot['boot'] and row['slot'] == 'B'
                 and row['job'] == policy['job'] and row['target_slot'] == 'A'
                 and row['target_release_sha256'] == policy['release_sha256'] and row['target_image_sha256'] == policy['image_sha256']
                 and row['running_image_sha256'] == prepared['generation_images']['B1']['sha256']
                 and row['install_job_history_changed'] is False and row['production_admission'] is False,
                 'recovery does not rewrite original candidate job history')
        need(all(row['current_boot_health_confirmed'] is True and row['operation'] == proof['operation']
                 and row['last_good_sha256'] == state['last_good']['sha256'] for row in confirmed), 'source health commit report')
        need(all(row['observation_sha256'] == incidents[0]['observation_sha256'] for row in incidents+confirmed)
             and all(row['binding']['fallback_observation_sha256'] == incidents[0]['observation_sha256'] for row in sources),
             'restart-stable observation native binding')
    else: need(not incidents and not confirmed and 'fallback_observation_sha256' not in sources[-1]['binding'], 'new boot must not reuse old observation')
    return health, generation, revision


def audit_observation(audit, observed, startup, candidate_sector):
    boot = event(observed, 'uboot_generation_boot_complete')['boot']
    raw, value = audit.record('fallback-2-'+boot.replace('-', '')+'.json')
    previous_raw, previous = audit.record('last-good-2-2.json')
    installed_raw, installed = audit.record('install-2-intent.json'); active_raw, _ = audit.record('activation-2-intent.json')
    need(value['format'] == 'sbk.edge.qemu.fallback-observation' and value['version'] == 1 and value['generation'] == 2
         and value['previous_revision'] == 2 and value['previous_sha256'] == digest(previous_raw)
         and value['install_sha256'] == digest(installed_raw) and value['activation_sha256'] == digest(active_raw)
         and value['boot'] == boot and value['from_slot'] == 'A' and value['running_slot'] == 'B'
         and value['source_sha256'] == installed['source_sha256'] and value['other_sha256'] == installed['candidate_sha256']
         and value['before'] == stamp(startup, 'B', both=True), 'exact fallback raw previous/reference/preimage')
    values = decode_environment(startup[:ENV_BYTES])
    need(values['BOOT_A_LEFT'] == '0' and values['BOOT_B_LEFT'] == '2' and values['BOOT_ORDER'] == 'A B'
         and startup[ENV_BYTES:] == candidate_sector[ENV_BYTES:], 'actual candidate exhaustion/source consumption')
    restored = stable(startup, 'A', restored={'BOOT_B_LEFT': str(previous['nor']['target_attempts'])})
    need(value['restored_stable_sha256'] == restored == previous['nor']['stable_sha256'], 'independent restored fallback NOR')
    incidents = [row for row in observed['events'] if row.get('event') == 'uboot_generation_fallback_observed']
    need(1 <= len(incidents) <= 2 and all(row['observation_sha256'] == digest(raw) for row in incidents), 'incident raw observation hash')
    return digest(raw)


def finish_sequence(output, prepared, exercise, *, started=None):
    started = time.monotonic() if started is None else started
    seen, previous, reference, candidate_sector, journal_before = set(), None, None, None, None
    _, outside = actual_sector(prepared, erased_initial=True); proofs = []
    for index in range(11):
        observed = exercise(output, prepared, cold=index != 0, cold_index=index if index >= 2 else None, generation=True)
        write_json(output/('fallback-boot-'+str(index)+'.json'), observed, 0o600)
        common = verify_common(observed, index, seen)
        audit = DiskAudit(output, prepared, index); startup = audit.snapshot(observed, 'startup')
        sector, remaining = actual_sector(prepared); need(remaining == outside, 'NOR outside erase sector changed')
        files = audit.namespace(); health = None
        if index < 5:
            health = verify_prefix(prepared, observed, index, seen, predecessor=previous)
            if index:
                after = audit.snapshot(observed, 'pre-action') if index == 2 else sector
                generation = 1 if index <= 2 else 2; revision = 1 if index in (1, 3) else 2
                good, raw_sha = audit_good(audit, prepared, observed, generation, revision, startup, after)
                proofs.append({'generation': generation, 'revision': revision, 'sha256': raw_sha, 'boot': good['boot']})
            if index in (0, 2):
                generation = 1 if index == 0 else 2; audit_install(audit, prepared, generation)
                _, active = audit.record(f'activation-{generation}-receipt.json')
                need(active['observed']['sector_sha256'] == digest(sector), 'actual activation sector')
            if index == 4: candidate_sector = sector
        elif index <= 7:
            need(files == journal_before and startup == sector and digest(sector) == common['sector_sha256'], 'fault boot changed owner journal or NOR')
            current = decode_environment(sector[:ENV_BYTES]); restored = dict(current); restored['BOOT_A_LEFT'] = '3'
            need(restored == decode_environment(candidate_sector[:ENV_BYTES]) and sector[ENV_BYTES:] == candidate_sector[ENV_BYTES:],
                 'fault may consume only candidate attempts')
            seen.add(common['boot'])
        else:
            health, generation, revision = verify_recovered(prepared, observed, index)
            after = audit.snapshot(observed, 'pre-action') if index == 9 else sector
            good, raw_sha = audit_good(audit, prepared, observed, generation, revision, startup, after)
            proofs.append({'generation': generation, 'revision': revision, 'sha256': raw_sha, 'boot': good['boot']})
            if index == 8: audit_observation(audit, observed, startup, candidate_sector)
            if index == 9:
                audit_install(audit, prepared, 3)
                _, active = audit.record('activation-3-receipt.json')
                need(active['observed']['sector_sha256'] == digest(sector), 'actual third activation')
                gate = event(observed, 'uboot_generation_candidate_gate'); policy = prepared['generation_policies'][2]
                need(gate['proof']['decision'] == 'compatible' and gate['proof']['signature_verified'] is True
                     and gate['proof']['candidate_executed'] is False and gate['proof']['actual_writers_declared'] is True
                     and gate['proof']['image_sha256'] == policy['image_sha256']
                     and gate['request']['transaction']['generation'] == 3 and gate['request']['transaction']['job'] == policy['job'], 'signed A3 candidate floor')
            seen.add(common['boot'])
        if health is not None:
            if reference is not None: need(health['persistent_pair'] == reference, 'persistent config/profile/archive/identity pair changed')
            reference = health['persistent_pair']
        release_a = 'A0' if index < 2 else 'A2' if index < 9 else 'A3'
        for slot, release in (('A', release_a), ('B', 'B1')):
            image = Path(next(row for row in prepared['disks'] if row['name'] == slot)['file'])
            need(sha(image) == prepared['generation_images'][release]['sha256'], 'quiescent actual root image changed: '+slot)
        journal_before = files; previous = observed
        write_json(audit.root/'audit.json', {'boot': common['boot'], 'index': index, 'slot': common['slot'], 'files': files,
            'startup_sha256': digest(startup), 'final_sector_sha256': digest(sector), 'production_admission': False}, 0o600)
        print(json.dumps({'event': 'generation_fallback_boot_verified', 'index': index, 'slot': common['slot'], 'fault': 5 <= index <= 7}), flush=True)
    for row in prepared['disks']:
        if row.get('readonly', True): need(sha(Path(row['file'])) == row['initial_sha256'], 'readonly LAB disk changed')
    sector, remaining = actual_sector(prepared); values = decode_environment(sector[:ENV_BYTES])
    need(remaining == outside and all(values[key] == value for key, value in {'BOOT_ORDER': 'A B', 'BOOT_A_LEFT': '3',
        'BOOT_B_LEFT': '3', 'SBK_TRIAL_GENERATION': '3'}.items()), 'final actual NOR lineage')
    report = {'post_confirm_fallback_verified': True, 'actual_uboot_boots': 11, 'intentional_failed_startups': 3,
        'native_health_confirmations': 7, 'signed_installs': 3, 'health_proofs': proofs, 'memory_mib': 256, 'ethernet_count': 2,
        'persistent_pair': reference, 'elapsed_seconds': time.monotonic()-started, 'production_admission': False,
        'board_verified': False, 'COW_migration_verified': False, 'generation_retention_verified': False, 'reader_first_rollout_verified': False}
    write_json(output/'report.json', report, 0o600); print(json.dumps(report), flush=True)
