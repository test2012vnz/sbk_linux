"""Private file-only reciprocal OTA LAB; never operate on host block devices."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import time
import uuid

from ota_uboot_lab import REPO, MIB, MACS, ENV_BYTES, TAIL_OFFSET, TAIL_SENTINEL, prepare, sha, run_logged, one, decode_environment
from ota_install_package import prepare_install_modules
from ota_probe_package import stage_executable
from ota_gateway_image import package, stage as stage_gateway, paired_boot
from ota_root_readers import INSTALL_FORMATS, measure

SLOT_BYTES = 256 * MIB
MARKER = {'format': 'sbk.edge.qemu.generation-lab', 'version': 1, 'production_admission': False}
HARNESSES = ('gateway_image_boot.py', 'gateway_rauc_health.py', 'gateway_generation.py', 'gateway_action_health.py')
SELECTIONS = ('SBK_BOOT_SELECTION slot=A A=2 B=0', 'SBK_BOOT_SELECTION slot=B A=2 B=0',
              'SBK_BOOT_SELECTION slot=B A=2 B=2', 'SBK_BOOT_SELECTION slot=A A=0 B=3',
              'SBK_BOOT_SELECTION slot=A A=2 B=3')


def write_json(path, value, mode=0o400):
    path.write_text(json.dumps(value, indent=2) + '\n'); path.chmod(mode)


def capacity_observer():
    spec = importlib.util.spec_from_file_location('sbk_qemu_health_capacity', REPO/'tests/integration/gateway_health_capacity.py')
    module = importlib.util.module_from_spec(spec); spec.loader.exec_module(module)
    return module


def signed_bundle(output, image, generation, args, private):
    directory = output / ('bundle-' + str(generation)); directory.mkdir(mode=0o700)
    content = directory / 'content'; content.mkdir(mode=0o700)
    shutil.copyfile(image, content / 'rootfs.ext4')
    job = hashlib.sha256(('sbk-qemu-generation-' + str(generation)).encode()).hexdigest()[:32]
    release = {'format': 'sbk.edge.qemu.generation-release', 'version': 1, 'generation': generation,
               'job': job, 'image_sha256': sha(image), 'production_admission': False}
    write_json(content / 'sbk-release.json', release)
    compatible = 'sbk.edge.qemu.paired-gateway-lab'
    (content / 'manifest.raucm').write_text('[update]\ncompatible=' + compatible + '\nversion=lab-generation-' + str(generation) +
        '\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.ext4\n')
    config = directory / 'host.conf'; config.write_text('[system]\ncompatible=' + compatible + '\nbootloader=noop\nbundle-formats=verity\n')
    metadata = json.loads(args.host_tool_json.read_text())
    locked = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    if metadata['source'] != locked or sha(Path(metadata['tool'])) != metadata['tool_sha256']:
        raise ValueError('pinned RAUC host tool')
    environment = dict(os.environ); environment.update(metadata['environment']); environment['LC_ALL'] = 'C'
    payload = output / 'payload-stage' / ('job-' + str(generation)); payload.mkdir(mode=0o700)
    target = payload / 'valid.raucb'
    run_logged(directory / 'sign.log', [metadata['tool'], '--conf=' + str(config), 'bundle',
        '--cert=' + str(private / 'trusted-leaf.pem'), '--key=' + str(private / 'trusted-leaf.key'),
        '--mksquashfs-args=-processors 2', content, target], environment, 120)
    if not 0 < target.stat().st_size <= SLOT_BYTES: raise ValueError('bounded generation bundle')
    policy = {'format': 'sbk.edge.qemu.signed-install-policy', 'version': 4, 'compatible': compatible,
        'image_bytes': SLOT_BYTES, 'image_sha256': sha(image), 'production_admission': False,
        'layout': 'qemu-slot-kernel-v1', 'kernel_sha256': sha(output / 'Image'), 'kernel_release': args.kernel_release,
        'reader_gate': True, 'job': job, 'bundle_sha256': sha(target), 'release_sha256': sha(content / 'sbk-release.json')}
    write_json(payload / 'policy.json', policy)
    return policy


def prepare_generation(args, *, trust, rebuild):
    output = args.output.resolve()
    fallback = getattr(args, 'generation_fallback', False)
    preconfirm = getattr(args, 'generation_preconfirm', False)
    health_capacity = getattr(args, 'generation_health_capacity', False)
    if health_capacity and (fallback or preconfirm): raise ValueError('health capacity requires the standard generation sequence')
    if preconfirm and fallback: raise ValueError('one generation startup fault scenario')
    marker = MARKER
    if fallback:
        from ota_generation_fallback import MARKER as marker
    private = output.with_name(output.name + '-keys')
    if Path('/var/tmp') not in output.parents or output.exists() or private.exists():
        raise ValueError('fresh private generation output and keys under /var/tmp required')
    public = trust(private)
    prepared = prepare(output, args.uboot_json, args.packages, args.host_debs, args.kernel_release,
        args.mtd_modules_extra, args.boot_source_probe, args.probe_sysroot, args.env_tools_json,
        args.rauc_target_json, args.boot_handler, args.rauc_launcher, public, args.guarded_env_json, args.boot_effect_lab)
    gateway = package(args.gateway_package_json, args.probe_sysroot)
    if gateway['version'] != 2: raise ValueError('generation requires four running service package')
    modules = prepare_install_modules(output, [one((args.packages / 'debs').glob('linux-modules-' + args.kernel_release + '_*_arm64.deb')),
        args.mtd_modules_extra], args.kernel_release, Path(prepared['qemu']).parents[2])
    extra = {path.name: path for path in (Path(gateway['stage']) / 'lib').iterdir() if path.is_file()}
    # The cached package pins application/stdlib binaries. Its integration
    # scripts can predate this generation runner; overlay their entire declared
    # module closure from one worktree, recording each actual signed-image input.
    harnesses = sorted(set(HARNESSES + (('gateway_generation_fallback.py',) if fallback else ())) | {
        Path(row['destination']).name for row in gateway['boot']['files']
        if str(Path(row['destination']).parent) == 'lab/tests/integration' and row['destination'].endswith('.py')})
    preconfirm_sources = set()
    if health_capacity: harnesses = sorted(set(harnesses) | {'gateway_health_capacity.py'})
    if preconfirm:
        from ota_legacy_recovery import integration_closure
        harnesses = sorted(set(harnesses) | {'gateway_preconfirm_recovery.py', 'gateway_generation_fallback.py'})
        preconfirm_sources = integration_closure({REPO/'tests/integration'/name for name in harnesses}, REPO)
    measured = None
    inputs = []
    for slot in ('A', 'B'):
        root = output / 'stages' / slot
        shutil.copyfile(REPO / 'tests/qemu/generation-install-init.sh', root / 'init'); (root / 'init').chmod(0o755)
        for module in modules['modules']: shutil.copyfile(module['file'], root / 'modules' / (module['name'] + '.ko'))
        (root / 'etc/sbk-install-modules').write_text('\n'.join(row['name'] for row in modules['modules']) + '\n')
        stage_gateway(root, gateway, output / 'Image', args.kernel_release)
        for binary, leaf in ((args.install_lab, 'rauc-install-lab'), (args.rauc_boot_client, 'rauc-boot-client-lab'),
                             (args.trial_lab, 'rauc-trial-lab'), (args.guard_launcher, 'rauc-guard-process-lab'),
                             (args.health_owner, 'rauc-health-owner-lab')):
            record = stage_executable(root, binary, args.probe_sysroot, leaf, extra)
            if slot == 'A': inputs.extend(record['files'])
        observed = measure(root / 'bin/rauc-health-owner-lab', include_install=True)
        if observed['install'] is None or observed['install']['support']['version'] != 6 or [row['id'] for row in observed['install']['support']['formats']] != list(INSTALL_FORMATS):
            raise ValueError('actual Owner generation v6 reader required')
        if measured is not None and measured != observed: raise ValueError('slot Owner readers differ')
        measured = observed
        write_json(root / 'etc/sbk-root-reader.json', observed['artifact'], 0o444)
        write_json(root / 'etc/sbk-generation-lab.json', marker, 0o444)
        if preconfirm:
            write_json(root/'etc/sbk-preconfirm-lab.json', {'format': 'sbk.edge.qemu.preconfirm-recovery', 'version': 1,
                'owner_sha256': sha(root/'bin/rauc-health-owner-lab'), 'production_admission': False}, 0o444)
        (root / 'etc/sbk-health-owner').write_text('native-health-owner-v1\n'); (root / 'etc/sbk-health-owner').chmod(0o444)
        if health_capacity:
            write_json(root/'etc/sbk-health-capacity.json',capacity_observer().marker(sha(root/'bin/rauc-health-owner-lab')),0o444)
        (root / 'etc/sbk-trial-mode').write_text('confirm\n')
        (root / 'etc/sbk-install-policy.json').write_text('{}\n'); (root / 'etc/sbk-install-policy.json').chmod(0o400)
        shutil.copyfile(public, root / 'etc/rauc-guard-lab-ca.pem'); (root / 'etc/rauc-guard-lab-ca.pem').chmod(0o444)
        for leaf in harnesses:
            destination = root / 'lab/tests/integration' / leaf
            shutil.copyfile(REPO / 'tests/integration' / leaf, destination); destination.chmod(0o644)
        for source in preconfirm_sources:
            destination = root/'lab'/source.relative_to(REPO)
            destination.parent.mkdir(mode=0o755, parents=True, exist_ok=True)
            shutil.copyfile(source, destination); destination.chmod(0o644)
        for leaf in ('payload', 'bundle'):
            (root / leaf).mkdir(mode=0o700, exist_ok=True)
        with (root / 'etc/passwd').open('a') as accounts, (root / 'etc/group').open('a') as groups:
            for uid in range(21100, 21116):
                accounts.write(f'rauc{uid}:x:{uid}:{uid}:locked:/:/bin/false\n'); groups.write(f'rauc{uid}:x:{uid}:\n')
    images = {}
    releases = (('A0', 'A'), ('B1', 'B'), ('B2', 'B')) if preconfirm else (
        (('A0', 'A'), ('B1', 'B'), ('A2', 'A')) + ((('A3', 'A'),) if fallback else ()))
    for release, slot in releases:
        root = output / 'stages' / slot
        (root / 'etc/sbk-release').write_text('generation-' + release + '\n')
        images[release] = rebuild(output, 'release-' + release, root, SLOT_BYTES)
    # Never overwrite a release source image during installation.
    for slot, release in (('A', 'A0'), ('B', 'B1')):
        if slot == 'B':
            root = output / 'stages/B'; (root / 'etc/sbk-release').write_text('old-inactive-B\n')
            image = rebuild(output, 'initial-B', root, SLOT_BYTES)
        else:
            image = output / 'active-A.ext4'; shutil.copyfile(images[release], image)
        row = next(row for row in prepared['disks'] if row['name'] == slot)
        row.update(file=str(image), initial_sha256=sha(image), readonly=False)
    paired_boot(output / 'stages/boot', transient_scratch=True)
    image = rebuild(output, 'paired-boot', output / 'stages/boot', 16 * MIB)
    next(row for row in prepared['disks'] if row['name'] == 'boot').update(file=str(image), initial_sha256=sha(image))
    state = output / 'generation-state-stage'; state.mkdir(mode=0o755); state.chmod(0o755)
    image = rebuild(output, 'journal', state, 64 * MIB)
    next(row for row in prepared['disks'] if row['name'] == 'journal').update(file=str(image), initial_sha256=sha(image))
    payload = output / 'payload-stage'; payload.mkdir(mode=0o700)
    targets = ((1, 'B1'), (2, 'B2')) if preconfirm else ((1, 'B1'), (2, 'A2')) + (((3, 'A3'),) if fallback else ())
    policies = [signed_bundle(output, images[release], generation, args, private) for generation, release in targets]
    if fallback:
        from ota_generation_fallback import SCHEDULE
        write_json(payload / 'startup-fault.json', SCHEDULE)
    write_json(payload / 'job-1/sbk-last-good.json', {'format': 'sbk.edge.qemu.initial-last-good', 'version': 1,
        'source_slot': 'A', 'image_sha256': sha(images['A0'])})
    total = sum(path.stat().st_size for path in payload.rglob('*') if path.is_file())
    if total + 32 * MIB > 512 * MIB: raise ValueError('generation payload capacity')
    image = rebuild(output, 'payload', payload, 512 * MIB)
    prepared['disks'].append({'name': 'payload', 'file': str(image), 'serial': 'SBKLAB-payload', 'initial_sha256': sha(image)})
    prepared.update(gateway_boot=True, health_owner=True, candidate_reader_gate=True,
        gateway_clock_model=args.gateway_clock_model, root_readers={'A': measured, 'B': measured},
        generation_policies=policies, generation_fallback=fallback,
        generation_policy_sha256=[sha(payload / ('job-'+str(number)) / 'policy.json') for number in range(1, len(policies)+1)],
        generation_images={key: {'path': str(value), 'sha256': sha(value)} for key, value in images.items()})
    if preconfirm: prepared['generation_preconfirm'] = True
    if health_capacity: prepared['generation_health_capacity'] = True
    sources = [REPO / 'tests/qemu/generation-install-init.sh', REPO / 'tools/qemu/ota_generation_lab.py',
               REPO / 'tools/qemu/run-ota-signed-install-lab.py', REPO / 'tools/qemu/ota_uboot_lab.py',
               REPO / 'tools/qemu/ota_gateway_image.py', *(REPO / 'tests/integration' / leaf for leaf in harnesses)]
    if fallback: sources.append(REPO / 'tools/qemu/ota_generation_fallback.py')
    if preconfirm: sources.extend(sorted(preconfirm_sources))
    write_json(output / 'inputs.json', {**{key: value for key, value in prepared.items() if key != 'environment'},
        'install_modules': modules, 'install_files': inputs, 'gateway_package': gateway,
        'harness': [{'path': str(path), 'sha256': sha(path)} for path in sources]}, 0o600)
    return prepared


def next_selection(predecessor):
    events = predecessor['events']
    activated = [row for row in events if row.get('event') == 'uboot_generation_activated']
    if activated:
        if len(activated) != 1: raise ValueError('previous activation cardinality')
        value = activated[0]['receipt']; source = value['running_slot']; nor = value['observed']
        if value['outcome'] != 'activated': raise ValueError('previous activation not observed')
        selected = 'B' if source == 'A' else 'A'
    else:
        states = [row for row in events if row.get('event') == 'uboot_generation_step']
        if len(states) != 1 or not states[0]['last_good']: raise ValueError('previous boot last-good required')
        value = states[0]['last_good']['record']; source = selected = value['running_slot']; nor = value['nor']
    if source not in ('A', 'B') or any(type(nor[key]) is not int or not 0 <= nor[key] <= 3 for key in ('source_attempts', 'target_attempts')):
        raise ValueError('previous boot counter scope')
    other = 'B' if source == 'A' else 'A'
    counters = {source: nor['source_attempts'], other: nor['target_attempts']}
    if counters[selected] <= 0: raise ValueError('next selected slot has no attempt')
    counters[selected] -= 1
    return f"SBK_BOOT_SELECTION slot={selected} A={counters['A']} B={counters['B']}"


def verify_boot(prepared, observed, step, previous, *, predecessor=None):
    if type(step) is not int or not 0 <= step < 5:
        raise ValueError('actual reciprocal selection/counter sequence')
    expected = next_selection(predecessor) if predecessor is not None else SELECTIONS[step]
    if observed['selections'] != [expected]:
        raise ValueError('actual reciprocal selection/counter sequence')
    events = observed['events']
    def event(name):
        found = [row for row in events if row.get('event') == name]
        if len(found) != 1: raise ValueError('generation evidence cardinality: ' + name)
        return found[0]
    boot = event('uboot_generation_boot_complete'); state = event('uboot_generation_step'); health = event('uboot_gateway_health')
    if str(uuid.UUID(boot['boot'])) != boot['boot'] or uuid.UUID(boot['boot']).int == 0: raise ValueError('native boot UUID')
    slot = ('A', 'B', 'B', 'A', 'A')[step]
    if boot['slot'] != slot or state['step'] != step or state['slot'] != slot or health['slot'] != slot or boot['boot'] != state['boot'] or health['boot'] != boot['boot'] or boot['boot'] in previous:
        raise ValueError('actual generation boot/slot identity')
    if not 196608 <= boot['memtotal_kib'] <= 262144 or sorted(boot['macs']) != sorted(MACS): raise ValueError('256 MiB and two actual NICs required')
    device = '1:0' if slot == 'A' else '2:0'
    if observed['kernels'] != [f'SBK_BOOT_KERNEL slot={slot} device={device}']: raise ValueError('actual per-slot kernel selection')
    if any(row['production_admission'] is not False for row in (boot, state, health)): raise ValueError('LAB authority boundary')
    if not health['catalog_ready'] or not health['lan_gate_closed'] or health['telemetry_kw'] != 2.5: raise ValueError('actual service/storage/network health')
    if step:
        proof = event('uboot_scoped_confirmation')
        recoveries = [row for row in events if row.get('event') == 'uboot_generation_transport_recovery']
        sources = [row for row in events if row.get('event') == 'uboot_generation_health_source']
        if len(recoveries) > 1 or len(sources) != 1 + len(recoveries): raise ValueError('bounded native transport handoff')
        source = sources[-1]
        generation = 1 if step <= 2 else 2
        if not health['native_updater_confirmed'] or health['file_backend_only'] or not health['rauc_health_grant_verified'] or source['binding']['generation'] != generation:
            raise ValueError('native generation health proof')
        if proof['boot'].replace('-', '') != boot['boot'].replace('-', ''): raise ValueError('health proof boot identity')
        good = state['last_good']['record']
        image = prepared['generation_images']['B1' if generation == 1 else 'A2']['sha256']
        other = prepared['generation_images']['A0' if generation == 1 else 'B1']['sha256']
        revision = 1 if step in (1, 3) else 2
        if good['format'] != 'sbk.edge.qemu.last-good' or good['version'] != 1 or good['generation'] != generation or good['revision'] != revision or good['boot'] != boot['boot'] or good['running_slot'] != slot or good['source_sha256'] != image or good['other_sha256'] != other or good['operation'] != proof['operation'] or good['nor']['sector_sha256'] != proof['readback_sha256']:
            raise ValueError('durable last-good current image/boot/health binding')
        if proof['journal_version'] != 5 or proof['effect_dispatches'] != 1 or proof['production_admission'] is not False:
            raise ValueError('scoped v5 actual effect/readback')
        if recoveries:
            recovery = recoveries[0]; resumed = event('uboot_health_resume')
            if recovery['operation'] != proof['operation'] or recovery['readback_sha256'] != proof['readback_sha256'] or recovery['physical_regrant'] is not False or recovery['origin_updater_pid'] != proof['updater_pid'] or recovery['new_updater_pid'] == recovery['origin_updater_pid'] or resumed['physical_dispatches_this_process'] != 0 or resumed['operation'] != proof['operation']:
                raise ValueError('same-operation recovery without physical regrant')
    if step in (0, 2):
        generation = 1 if step == 0 else 2
        policy = prepared['generation_policies'][generation - 1]
        installed = event('uboot_generation_installed'); active = event('uboot_generation_activated')
        receipt, activation = installed['receipt'], active['receipt']
        source_image = prepared['generation_images']['A0' if generation == 1 else 'B1']['sha256']
        if receipt['generation'] != generation or receipt['outcome'] != 'installed' or receipt['recovered'] is not False or receipt['observed']['boot'] != boot['boot'] or receipt['observed']['running_slot'] != slot or receipt['observed']['source_sha256'] != source_image or receipt['observed']['target_sha256'] != policy['image_sha256'] or installed['boot_activation'] is not False:
            raise ValueError('installed image pair/readback')
        if activation['generation'] != generation or activation['outcome'] != 'activated' or activation['boot'] != boot['boot'] or activation['running_slot'] != slot or activation['recovered'] is not False:
            raise ValueError('activated generation receipt')
        gate = event('uboot_generation_candidate_gate')
        q, p = gate['request'], gate['proof']
        if q['boot'] != boot['boot'] or q['transaction']['generation'] != generation or q['transaction']['job'] != policy['job'] or q['transaction']['release_sha256'] != policy['release_sha256'] or q['bundle_sha256'] != policy['bundle_sha256'] or p['image_sha256'] != policy['image_sha256'] or p['decision'] != 'compatible' or not p['signature_verified'] or not p['actual_writers_declared'] or p['candidate_executed'] is not False or not gate['persistent_unchanged']:
            raise ValueError('signed candidate transaction/readers')
    if prepared.get('generation_health_capacity'):
        observer = capacity_observer()
        if step in (0, 2):
            number = 1 if step == 0 else 2
            observer.verify_event_order(events, number, prepared['generation_policies'][number-1]['job'], boot['boot'])
        if step:
            capacity = state['health_capacity']; number = 1 if step <= 2 else 2
            assert capacity['actual_inode_observation'] is True and capacity['generation'] == number
            assert capacity['operation'] == proof['operation'] and capacity['boot'] == boot['boot'] and capacity['revision'] == revision
            assert type(capacity['session']) is int and capacity['session'] == revision-1
            assert observer.hex_text(capacity['manifest_sha256'],64) and observer.hex_text(capacity['preallocation_sha256'],64)
            assert source['preallocation_sha256'] == capacity['preallocation_sha256']
            assert type(capacity['manifest_inode']) is list and len(capacity['manifest_inode']) == 2
            assert all(type(value) is int and value > 0 for value in capacity['manifest_inode'])
            assert all(type(node) is list and len(node) == 2 and all(type(value) is int and value > 0 for value in node)
                and node[0] == capacity['manifest_inode'][0] for node in capacity['files'].values())
            assert set(capacity['files']) == set(observer.ROLES) and len({tuple(node) for node in capacity['files'].values()}) == 6
            assert predecessor is not None
            if step in (1,3):
                prior = observer.verify_event_order(predecessor['events'],number,prepared['generation_policies'][number-1]['job'],
                    next(row for row in predecessor['events'] if row.get('event')=='uboot_generation_boot_complete')['boot'])
                assert capacity['preallocation_sha256'] == prior
            else:
                prior = next(row for row in predecessor['events'] if row.get('event')=='uboot_generation_step')['health_capacity']
                assert capacity['preallocation_sha256'] == prior['preallocation_sha256'] and capacity['manifest_sha256'] == prior['manifest_sha256']
                assert capacity['manifest_inode'] == prior['manifest_inode'] and capacity['session'] != prior['session'] and capacity['operation'] != prior['operation']
    previous.add(boot['boot'])
    return health


def run(args, *, trust, rebuild, exercise):
    started = time.monotonic()
    prepared = prepare_generation(args, trust=trust, rebuild=rebuild)
    output = args.output.resolve()
    print(json.dumps({'event': 'generation_package_ready', 'output': str(output), 'memory_mib': 256,
        'ethernet_count': 2, 'production_admission': False}), flush=True)
    if args.prepare_only: return
    if getattr(args, 'generation_fallback', False):
        from ota_generation_fallback import finish_sequence as finish_fallback
        finish_fallback(output, prepared, exercise, started=started)
    else: finish_sequence(output, prepared, exercise, started=started)


def finish_sequence(output, prepared, exercise, *, existing=(), started=None):
    if len(existing) > 5: raise ValueError('bounded existing boot prefix')
    started = time.monotonic() if started is None else started
    previous, observations, reference, last_good = set(), [], None, None
    for step in range(5):
        if step < len(existing): observed = existing[step]
        else:
            observed = exercise(output, prepared, cold=step != 0, cold_index=step if step >= 2 else None, generation=True)
            write_json(output / ('generation-boot-' + str(step) + '.json'), observed, 0o600)
        health = verify_boot(prepared, observed, step, previous, predecessor=observations[-1] if observations else None)
        current = next(row for row in observed['events'] if row.get('event') == 'uboot_generation_step')['last_good']
        if current and step in (2, 4) and (last_good is None or current['record']['previous_sha256'] != last_good['sha256']):
            raise ValueError('cold-boot last-good hash chain')
        last_good = current
        if reference is not None and health['persistent_pair'] != reference: raise ValueError('persistent owner/identity pair changed through OTA')
        reference = health['persistent_pair']; observations.append(observed)
        print(json.dumps({'event': 'generation_boot_verified', 'step': step, 'slot': health['slot'], 'production_admission': False}), flush=True)
    for slot, release in (('A', 'A2'), ('B', 'B1')):
        image = next(row for row in prepared['disks'] if row['name'] == slot)
        if sha(Path(image['file'])) != prepared['generation_images'][release]['sha256']: raise ValueError('quiescent installed image readback')
    for row in prepared['disks']:
        if row.get('readonly', True) and sha(Path(row['file'])) != row['initial_sha256']: raise ValueError('readonly LAB disk changed')
    with Path(prepared['envstore']).open('rb') as stream:
        variables = decode_environment(stream.read(ENV_BYTES)); stream.seek(TAIL_OFFSET)
        if stream.read(len(TAIL_SENTINEL)) != TAIL_SENTINEL: raise ValueError('NOR tail changed')
    if any(variables[key] != value for key, value in {'BOOT_ORDER': 'A B', 'BOOT_A_LEFT': '3', 'BOOT_B_LEFT': '3', 'SBK_TRIAL_GENERATION': '2'}.items()):
        raise ValueError('final actual NOR lineage')
    report = {'reciprocal_signed_install_verified': True, 'actual_uboot_boots': 5, 'cold_confirmations': 2,
        'native_health_confirmations': 4, 'memory_mib': 256, 'ethernet_count': 2, 'persistent_pair': reference,
        'elapsed_seconds': time.monotonic() - started, 'production_admission': False, 'board_verified': False,
        'post_confirm_fallback_verified': False, 'COW_migration_verified': False, 'generation_retention_verified': False}
    if prepared.get('generation_health_capacity'):
        report.update(preinstalled_health_capacity_verified=True,health_capacity_scope='normal_install_confirm_cold_boot',power_cut_verified=False)
    write_json(output / 'report.json', report, 0o600); print(json.dumps(report), flush=True)
