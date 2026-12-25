#!/usr/bin/env python3
"""Prepare private signed ARM64 images for the RL09 COW boot scenario."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess

from ota_gateway_image import package, paired_boot, stage as stage_gateway
from ota_install_package import prepare_install_modules
from ota_probe_package import arm64, stage_executable, stage_guard
from ota_root_readers import B8_NOTE, B8_NOTE_TYPE, measure
from ota_uboot_lab import ENV_BYTES, MIB, REPO, decode_environment, exercise, one, prepare, run_logged, sha, verify_environment

HEALTH_OWNER_HELPER = 'sbk-edge-rauc-health-owner-window-lab'
FACTORY_RELEASES = (('A0', 'A'), ('B0', 'B'))
FIRST_JOB_RELEASES = (('B1', 'B'), ('A2', 'A'))
NOR_ERASE_BYTES = 256 * 1024  # CONFIG_ENV_SECT_SIZE for this QEMU profile.


def signed_release_set(settings):
    factory_only = settings.get('factory_only', False)
    five_jobs = settings.get('five_job_releases', False)
    reader_v2 = settings.get('job5_reader_v2_fixture', False)
    legacy_b8 = settings.get('b8_legacy_fallback_fixture', False)
    if (type(factory_only) is not bool or type(five_jobs) is not bool or type(reader_v2) is not bool or
            type(legacy_b8) is not bool or (factory_only and five_jobs) or (reader_v2 and not five_jobs) or
            (legacy_b8 and (factory_only or five_jobs or settings.get('b8_abandonment') is not True))):
        raise ValueError('exclusive RL09 signed release set')
    if factory_only:
        return FACTORY_RELEASES
    releases = FACTORY_RELEASES + FIRST_JOB_RELEASES
    if five_jobs:
        releases += (('B3', 'B'), ('A4', 'A'), ('B5', 'B'))
    return releases


def stage_b8_legacy_reader_fixture(tree):
    """Remove only recognition of the B8 note on the unsigned A0 copy."""
    elf=tree/'bin/rauc-health-owner-lab'
    before=measure(elf,183,include_install=True,require_b8=True)
    data=bytearray(elf.read_bytes())
    note=struct.pack('<III',8,len(B8_NOTE),B8_NOTE_TYPE)+b'SBKEDGE\0'+B8_NOTE
    if data.count(note)!=1 or hashlib.sha256(data).hexdigest()!=before['artifact']['helper']['sha256']:
        raise ValueError('A0 fixture requires the exact original B8 reader')
    offset=data.index(note)
    struct.pack_into('<I',data,offset+8,0x53424B40)
    elf.write_bytes(data)
    after=measure(elf,183,include_install=True)
    if (after['install']!=before['install'] or after['artifact']['note_sha256']!=before['artifact']['note_sha256'] or
            after['artifact']['helper']['bytes']!=before['artifact']['helper']['bytes']):
        raise ValueError('A0 fixture changed unrelated reader declarations')
    try:
        measure(elf,183,require_b8=True)
    except ValueError:
        pass
    else:
        raise ValueError('A0 fixture still declares B8')
    write(tree/'etc/sbk-root-reader.json',after['artifact'],0o444)
    (tree/'etc/sbk-cow-b8-legacy').write_text('fallback-root-reader-v0\n')
    return {'release':'A0','slot':'A','capability':'absent','elf_sha256':after['artifact']['helper']['sha256'],
            'original_elf_sha256':before['artifact']['helper']['sha256']}


def stage_job5_reader_v2_fixture(tree):
    """Restrict one declaration on the private, unsigned A4 staging copy."""
    elf = tree/'bin/rauc-health-owner-lab'
    before = measure(elf,183,include_install=True)
    data = bytearray(elf.read_bytes())
    if hashlib.sha256(data).hexdigest() != before['artifact']['helper']['sha256']:
        raise ValueError('A4 reader fixture source changed during measurement')
    body = b'sbk.edge.qemu.lineage-checkpoint:3'
    note = struct.pack('<III',8,len(body),0x53424B4C)+b'SBKEDGE\0'+body
    headers = struct.unpack_from('<Q',data,32)[0]
    size, count = struct.unpack_from('<HH',data,54)
    matches = []
    for index in range(count):
        header = headers+index*size
        if struct.unpack_from('<I',data,header)[0] == 4:
            start = struct.unpack_from('<Q',data,header+8)[0]
            end = start+struct.unpack_from('<Q',data,header+32)[0]
            at = data.find(note,start,end)
            if at >= 0:
                matches.append(at)
    if len(matches) != 1 or data.count(note) != 1:
        raise ValueError('A4 fixture requires one v3 lineage note in PT_NOTE')
    data[matches[0]+len(note)-1] = ord('2')
    replacement = elf.with_name(elf.name+'.fixture')
    with replacement.open('xb') as stream:
        stream.write(data)
    replacement.chmod(0o755)
    after = measure(replacement,183,include_install=True)
    if (after['install'] != before['install'] or after['artifact']['note_sha256'] != before['artifact']['note_sha256'] or
            after['artifact']['helper']['bytes'] != before['artifact']['helper']['bytes']):
        raise ValueError('A4 fixture changed unrelated reader declarations')
    replacement.replace(elf)
    write(tree/'etc/sbk-root-reader.json',after['artifact'],0o444)
    return {'release':'A4','slot':'A','lineage_reader_version':2,
            'elf_sha256':after['artifact']['helper']['sha256'],'original_elf_sha256':before['artifact']['helper']['sha256']}


def cohort_artifact(root, relative):
    path = root / relative
    if path.resolve() != path or not path.is_file():
        raise ValueError('regular cohort artifact required: ' + relative)
    return path


def successor_signed_origin(source, signed):
    origin = Path(signed['A0']['bundle']).parent
    if (origin.parent != source.parent or origin.resolve() != origin or not origin.is_dir() or
            any(Path(row['bundle']) != origin/(name+'.raucb') or
                Path(row['image']) != origin/('content-'+name)/'rootfs.ext4' for name,row in signed.items())):
        raise ValueError('signed release index must name one original sibling cohort')
    if origin != source:
        for name in ('signed.json','settings.json','cohort-lineage.json'):
            original, copied = (cohort_artifact(root,name) for root in (origin,source))
            if original.stat().st_size != copied.stat().st_size or sha(original) != sha(copied):
                raise ValueError('signed origin metadata differs from snapshot: '+name)
    return origin


def successor_install_report_name(source):
    report = source/'successor-install-report.json'
    return report.name if report.exists() or report.is_symlink() else 'install-report.json'


def successor_inputs(source, *, job5_cold=False):
    """Pin a confirmed LAB source and, except after B5, its next signed candidate."""
    if Path('/var/tmp') not in source.parents or source.resolve() != source or not source.is_dir():
        raise ValueError('private confirmed source directory required')

    def read(relative, root=source):
        path = cohort_artifact(root,relative)
        if path.stat().st_size > 128 * 1024:
            raise ValueError('cohort metadata size limit: ' + relative)
        return json.loads(path.read_text())

    install_name = successor_install_report_name(source)
    installed = read(install_name)
    successor = install_name == 'successor-install-report.json'
    prior = read('target-health-report.json')
    generation = installed['generation']
    if (type(generation) is not int or
            not (successor and generation == 5 if job5_cold else (2 <= generation < 5 if successor else generation == 1)) or
            installed['signed_install_tested'] is not True or installed['activation_tested'] is not True or
            installed['execution_actor_package'] is not None or
            prior['fully_signed_updated_root_cohort'] is not True or prior['health_confirmation_tested'] is not True):
        raise ValueError('signed confirmed predecessor required for jobs 2–5')
    active, inactive = ('B', 'A') if generation % 2 else ('A', 'B')
    target, health, release = (prior[key] for key in ('target', 'health', 'source_release'))
    root, receipt = (health[key] for key in ('root_result', 'updater_receipt'))
    boot = target['boot'].replace('-', '')
    operation = health['operation']
    binding = {'boot': boot, 'slot': active, 'generation': generation, 'operation': operation}
    if (target['slot'] != active or not target['config_branch'] or
            any(any(row.get(key) != value for key, value in binding.items())
                for row in (health, release['confirmation'])) or
            root['job'] != installed['job'] or root['operation'] != operation or
            root['boot'] != boot or root['slot'] != active or
            receipt['operation'] != operation or receipt['reason'] != 12 or
            receipt['journal_phase'] != 3 or receipt['phase'] != 3 or
            any(release['root_result'].get(key) != value for key, value in
                {'state': 'observed', 'error': 0, 'broker_error': 0}.items())):
        raise ValueError('predecessor confirmation or source release binding differs')
    signed = read('signed.json')
    lineage = read('cohort-lineage.json')
    signed_sha = sha(cohort_artifact(source,'signed.json'))
    if lineage['signed_index_sha256'] != signed_sha:
        raise ValueError('signed release index differs from cohort lineage')
    release_order = signed_release_set(read('settings.json'))
    if set(signed) != {name for name,_ in release_order} or any(signed[name]['slot'] != slot for name,slot in release_order):
        raise ValueError('signed index must contain the exact cohort release set')
    origin = successor_signed_origin(source,signed)
    previous = signed[active + str(generation)]
    snapshots = {slot: sha(cohort_artifact(source,'active-'+slot+'.ext4')) for slot in ('A','B')}
    expected_images = {active:previous['image_sha256'],inactive:signed[inactive+str(generation-1)]['image_sha256']}
    if snapshots != installed['images_sha256'] or snapshots != expected_images:
        raise ValueError('signed predecessor slot images differ')
    nor_path = cohort_artifact(source,'envstore.img')
    with nor_path.open('rb') as stream:
        sector = stream.read(NOR_ERASE_BYTES if successor else ENV_BYTES)
        flash = hashlib.sha256(sector)
        while chunk := stream.read(MIB):
            flash.update(chunk)
    nor_sha = flash.hexdigest()
    nor = decode_environment(sector[:ENV_BYTES])
    if (nor.get('BOOT_ORDER') != active + ' ' + inactive or nor.get('BOOT_' + active + '_LEFT') != '3' or
            nor.get('SBK_HEALTH_BOOT', '').replace('-', '') != boot or nor.get('SBK_HEALTH_OP') != operation):
        raise ValueError('confirmed predecessor NOR differs')
    if successor:
        job = installed['job']
        origin_release = active+str(generation)
        reserve = installed['phases'][0]['root_result']
        activated = installed['phases'][-1]
        if (installed['signed_index_sha256'] != signed_sha or
                installed['candidate'] != dict(previous,release=origin_release,generation=generation) or
                prior['target_boot_tested'] is not True or prior['nor_tail_unchanged'] is not True or
                any(row.get('job') != job or row.get('generation') != generation for row in (prior,target,reserve,activated)) or
                target['plan_sha256'] != reserve['plan_sha256'] or
                release['root_result']['registry_revision'] != activated['registry_revision']+1 or
                prior['confirmed_nor_sha256'] != nor_sha or
                len(sector) != NOR_ERASE_BYTES or hashlib.sha256(sector).hexdigest() != root['readback_sha256'] or
                nor['SBK_TRIAL_GENERATION'] != str(generation) or nor['SBK_TRIAL_BOOT'] != installed['boot']['boot'] or
                target['boot'] == installed['boot']['boot']):
            raise ValueError('successor predecessor differs from its installed job and confirmed sector')
        rolling_health_summary(health.get('health_window'),slot=active,boot=boot,generation=generation)
    pinned = {'version': 1, 'cohort': lineage['cohort'], 'signed_index_sha256': signed_sha,
              'predecessor': binding | {'job': installed['job'], 'config_branch': target['config_branch']},
              'snapshot_sha256': snapshots | {'state':sha(cohort_artifact(source,'state.ext4')),'nor':nor_sha},
              'live_manager_catalog_verified': False, 'install_authority': False}
    if job5_cold:
        job5_install_evidence(installed,signed)
        report = installed['observed_source']['retained']['job5_rollover']
        protected = job5_protected_state(prior.get('job5_protected_sha256'),report['proposal']['proposal_sha256'],
                                         hashlib.sha256(sector).hexdigest())
        return pinned | {'job5_protected_sha256':protected}
    release_name = inactive + str(generation + 1)
    candidate = signed.get(release_name)
    if candidate is None:
        raise ValueError('next release missing from this signed cohort: '+release_name)
    if candidate['platform'] != previous['platform']:
        raise ValueError('next signed candidate slot or platform differs')
    bundle = cohort_artifact(origin,release_name+'.raucb')
    image_path = cohort_artifact(origin,'content-'+release_name+'/rootfs.ext4')
    manifest_name = 'content-' + release_name + '/sbk-release.json'
    manifest = read(manifest_name,origin)
    if (str(bundle) != candidate['bundle'] or str(image_path) != candidate['image'] or
            bundle.stat().st_size != candidate['bundle_bytes'] or sha(bundle) != candidate['bundle_sha256'] or
            sha(image_path) != candidate['image_sha256'] or sha(cohort_artifact(origin,manifest_name)) != candidate['manifest_sha256'] or
            manifest['release_id'] != candidate['release_id'] or manifest['platform'] != candidate['platform'] or
            manifest['release_version']['patch'] != release_order.index((release_name, inactive))):
        raise ValueError('next signed candidate bytes or manifest differ')
    return pinned | {'candidate': {'generation': generation + 1, 'release': release_name, **candidate}}


def successor_branch_plan(source, predecessor, candidate):
    fixture = runpy.run_path(str(REPO/'tests/integration/gateway_cow_rl09.py'))
    return fixture['successor_branch_plan'](source, predecessor, candidate)


def successor_policy_template(source, candidate):
    origin = Path(candidate['bundle']).parent
    integrity_path = origin/'stages'/candidate['slot']/'etc/sbk-image-integrity.json'
    kernel = origin/'Image'
    prepared_path = source/'inputs.json'
    for path in (integrity_path, kernel, prepared_path):
        if path.resolve() != path or not path.is_file():
            raise ValueError('regular successor kernel and integrity files required')
    if (not 0 < integrity_path.stat().st_size <= 8192 or
            sha(integrity_path) != candidate['platform']['layout_sha256']):
        raise ValueError('successor signed image integrity digest differs')
    integrity = json.loads(integrity_path.read_text())
    if not 0 < prepared_path.stat().st_size <= 128 * 1024:
        raise ValueError('bounded successor inputs required')
    prepared = json.loads(prepared_path.read_text())
    candidate_kernel = integrity['kernel']
    if (integrity['layout'] != 'qemu-slot-kernel-v1' or candidate_kernel['path'] != 'boot/Image' or
            kernel.stat().st_size != candidate_kernel['bytes'] or
            sha(kernel) != candidate_kernel['sha256'] or candidate_kernel['sha256'] != prepared['kernel_image_sha256'] or
            candidate_kernel['release'] != prepared['kernel_release']):
        raise ValueError('successor kernel or boot layout differs from the signed image')
    image_bytes = Path(candidate['image']).stat().st_size
    if image_bytes != 256 * MIB:
        raise ValueError('successor signed image size differs from the fixed slot size')
    return {'format':'sbk.edge.qemu.signed-install-policy', 'version':4,
              'compatible':candidate['platform']['compatible'], 'image_bytes':image_bytes,
              'image_sha256':candidate['image_sha256'], 'production_admission':False,
              'layout':integrity['layout'], 'kernel_sha256':candidate_kernel['sha256'],
              'kernel_release':candidate_kernel['release'], 'reader_gate':True,
              'bundle_sha256':candidate['bundle_sha256'], 'release_sha256':candidate['manifest_sha256']}


def stage_successor_inputs(source, output):
    """Stage signed bytes and the job-independent policy fields without booting."""
    if (output is None or output.parent != source.parent or output.parent.resolve() != output.parent or
            output.exists() or output.is_symlink()):
        raise ValueError('successor staging requires a fresh sibling directory')
    inputs = successor_inputs(source)
    candidate = inputs['candidate']
    policy = successor_policy_template(source, candidate)
    output.mkdir(mode=0o700)
    bundle = output/'valid.raucb'
    template = output/'policy-template.json'
    report_path = output/'staged-successor.json'
    try:
        with Path(candidate['bundle']).open('rb') as original, bundle.open('xb') as staged:
            shutil.copyfileobj(original, staged, MIB)
        if bundle.stat().st_size != candidate['bundle_bytes'] or sha(bundle) != candidate['bundle_sha256']:
            raise ValueError('staged successor bundle differs from the signed index')
        bundle.chmod(0o400)
        write(template, policy)
        report = inputs | {'policy_template_sha256':sha(template), 'snapshot_modified':False,
                           'requires_fresh_source_for_install':True}
        write(report_path, report)
        return report
    except BaseException:
        for path in (report_path, template, bundle):
            path.unlink(missing_ok=True)
        output.rmdir()
        raise


def load_successor_policy_template(staged, source, inputs):
    """Verify a staged bundle and template belong to this closed predecessor."""
    if staged.resolve() != staged or not staged.is_dir():
        raise ValueError('private staged successor directory required')
    bundle, template, report = (staged/name for name in ('valid.raucb','policy-template.json','staged-successor.json'))
    if any(path.resolve() != path or not path.is_file() for path in (bundle, template, report)):
        raise ValueError('regular staged successor files required')
    if not 0 < report.stat().st_size <= 128 * 1024 or not 0 < template.stat().st_size <= 4096:
        raise ValueError('bounded staged successor metadata required')
    staged_report = json.loads(report.read_text())
    release = inputs['candidate']
    if (any(staged_report.get(key) != value for key,value in inputs.items()) or
            staged_report.get('policy_template_sha256') != sha(template) or
            bundle.stat().st_size != release['bundle_bytes'] or sha(bundle) != release['bundle_sha256']):
        raise ValueError('staged successor evidence or bundle differs')
    policy = json.loads(template.read_text())
    if policy != successor_policy_template(source, release):
        raise ValueError('staged successor template policy differs')
    return policy


def bind_successor_install_policy(template, canonical_plan):
    plan = json.loads(canonical_plan)
    job = plan['job_id']
    if ('job' in template or plan['format'] != 'sbk.config.branch-plan' or plan['format_version'] != 1 or
            plan['target_release_sha256'] != template['release_sha256'] or
            type(job) is not str or len(job) != 32 or job == '0'*32 or
            any(char not in '0123456789abcdef' for char in job)):
        raise ValueError('successor policy and job plan differ')
    return template | {'job':job}


def write(path, value, mode=0o400):
    if path.exists():
        path.chmod(0o600)
    path.write_text(json.dumps(value, indent=2)+'\n')
    path.chmod(mode)


def rolling_health_summary(value, *, slot, boot, previous=None, generation=1):
    fields = {'generation', 'boot', 'slot', 'storage_revision', 'health_revision'}
    if not isinstance(value, dict) or set(value) != fields:
        raise ValueError('committed rolling health summary required')
    if (type(value['generation']) is not int or value['generation'] != generation or value['slot'] != slot or
            value['boot'] != boot or type(value['storage_revision']) is not int or value['storage_revision'] <= 0 or
            type(value['health_revision']) is not int or value['health_revision'] <= 0):
        raise ValueError('rolling health does not match the signed boot')
    if previous is not None and (value['health_revision'] != previous['health_revision'] + 1 or
                                 value['storage_revision'] <= previous['storage_revision']):
        raise ValueError('rolling health head did not advance after reopen')
    return value


def stage_helpers(payload, *, reporting=None, trial_fault=False, ipsec_lab=False, b8_cancel=False):
    files={}
    sources = ('tests/integration/gateway_cow_rl09.py','tests/integration/gateway_cow_health.py',
                     'tests/integration/gateway_cow_fallback.py',
                     'tests/integration/gateway_boot_test.py','tests/integration/gateway_permissions.py',
                     'tests/integration/gateway_persistence_test.py',
                     'tests/integration/manager_polling_test.py','packaging/service/sbk-edge-supervisor.py',
                     'tools/qemu/ota_root_readers.py')
    if trial_fault:
        sources += ('tests/integration/gateway_ota_trial_faults.py',)
    if ipsec_lab:
        sources += ('tests/integration/gateway_ota_ipsec_lab.py',)
    if b8_cancel:
        sources += ('tests/integration/gateway_cow_b8.py',)
    if (payload/'rl10-web-status.json').exists():
        if json.loads((payload/'rl10-web-status.json').read_bytes()) != {'version':1, 'job':'b'*32}:
            raise ValueError('explicit B1 Web status fixture required')
        sources += ('tests/integration/gateway_ota_status_lab.py','tests/integration/gateway_ota_reporting_lab.py')
    for relative in sources:
        source=REPO/relative
        if source.is_symlink() or not source.is_file() or source.stat().st_size>MIB:
            raise ValueError('fixed COW helper source')
        target=payload/source.name
        if target.exists(): target.chmod(0o600)
        shutil.copyfile(source,target)
        target.chmod(0o400)
        files[source.name]={'sha256':sha(target),'bytes':target.stat().st_size}
    write(payload/'harness.json',{'format':'sbk.edge.qemu.cow-harness','version':1,'files':files})
    if reporting is not None:
        reporting.stage(payload)
    elif (payload/'rl10-reporting.json').exists():
        raise ValueError('reporting payload requires explicit OTA-T15 LAB')


def service_data_result(events, event, *, boot, slot, expected=None, job=1):
    rows = [row for row in events if row.get('event') == event]
    if expected is False:
        if rows:
            raise ValueError('unexpected pre-OTA service evidence')
        return None
    if len(rows) != 1:
        raise ValueError('pre-OTA service evidence cardinality')
    row = rows[0]
    proof = {key:row.get(key) for key in ('witness_sha256','profile_sha256')}
    if any(type(value) is not str or len(value) != 64 or any(ch not in '0123456789abcdef' for ch in value)
           for value in proof.values()):
        raise ValueError('pre-OTA service evidence digest')
    if (type(row.get('job')) is not int or row['job'] != job or row.get('boot') != boot or row.get('slot') != slot or
            row.get('production_admission') is not False or type(row.get('rows')) is not int or row['rows'] != 4 or
            any(type(row.get(key)) is not int or row[key] < minimum for key, minimum in
                (('polling_revision',2),('time_revision',2),('cursor',1),('sequence',1))) or row['cursor'] > row['sequence']):
        raise ValueError('pre-OTA service evidence boot/owner/data binding')
    if expected is not None and (any(value != expected[key] for key,value in proof.items()) or
                                 boot == expected['source_boot'] or row.get('credentials_preserved') is not True or
                                 row.get('credential_values_exported') is not False or type(row.get('primary_revision')) is not int or
                                 row['primary_revision'] < 1 or any(row[key] < expected[key] for key in ('cursor','sequence')) or
                                 any(row[key] != expected[key] for key in ('polling_revision','time_revision'))):
        raise ValueError('post-OTA service witness or credential binding')
    return row


def predecessor_service_readback(prior, seed, predecessor):
    target = prior['target']
    if target['boot'].replace('-','') != predecessor['boot'] or target['slot'] != predecessor['slot']:
        raise ValueError('service readback predecessor boot or slot differs')
    row = prior.get('pre_ota_service_readback')
    return service_data_result([] if row is None else [row], 'rl09_cow_verified_pre_ota_services',
        boot=target['boot'],slot=predecessor['slot'],job=predecessor['generation'],
        expected=seed if seed is not None else False)


def successor_service_baseline(output, installed, factory):
    seed = factory.get('pre_ota_services')
    if installed.get('pre_ota_services') != seed:
        raise ValueError('successor must preserve the factory service witness')
    prior_path = cohort_artifact(output,'prior-target-health-report.json')
    if prior_path.stat().st_size > 128 * 1024 or sha(prior_path) != installed['prior_target_health_sha256']:
        raise ValueError('successor service evidence differs from the pinned predecessor report')
    preceding = predecessor_service_readback(json.loads(prior_path.read_text()),seed,installed['predecessor'])
    if preceding is None:
        return None, False
    # The witness is immutable. The latest verified predecessor raises the
    # minimum cursor/sequence for this boot while leaving the original rows pinned.
    return seed, seed | {key:preceding[key] for key in ('cursor','sequence')}


def image(output, name, tree, size, *, log_name=None):
    if name not in ('state', 'payload') or size not in (512*MIB, 1024*MIB):
        raise ValueError('RL09 file image scope')
    target = output/(name+'.ext4')
    with target.open('xb') as stream:
        stream.truncate(size)
    run_logged(output/(log_name or ('mkfs-'+name+'.log')),
               ['mke2fs', '-q', '-F', '-t', 'ext4', '-m', '0', '-E',
                'lazy_itable_init=0,lazy_journal_init=0', '-d', tree, target])
    return target


def build(settings):
    # Imported callers must produce the same protected inputs as the CLI,
    # even when their shell uses a group-writable umask. This is a serial tool.
    previous=os.umask(0o077)
    try:
        return build_private(settings)
    finally:
        os.umask(previous)


def build_private(settings):
    output = Path(settings['output']).resolve()
    if Path('/var/tmp') not in output.parents or output.exists():
        raise ValueError('fresh private RL09 output required')
    releases = signed_release_set(settings)
    abandonment = settings.get('b8_abandonment', False)
    if type(abandonment) is not bool or (abandonment and settings.get('execution_actors')):
        raise ValueError('B8 requires signed Root and Manager without an execution actor overlay')
    runner_spec = importlib.util.spec_from_file_location('signed_runner', REPO/'tools/qemu/run-ota-signed-install-lab.py')
    runner = importlib.util.module_from_spec(runner_spec)
    runner_spec.loader.exec_module(runner)
    private = output.with_name(output.name+'-keys')
    public = runner.trust(private)
    sysroot = Path(settings['sysroot'])
    ipsec = settings.get('rl10_t08_ipsec')
    packages = Path(settings['packages'])
    root_helpers = Path(settings['root_helpers'])
    root_manifest = json.loads((root_helpers/'manifest.json').read_text())
    def helper(name):
        path = root_helpers/'stripped'/name
        if sha(path) != root_manifest[name]['files'][0]['sha256']:
            raise ValueError('Root helper package changed')
        return path
    prepared = prepare(output, Path(settings['uboot']), packages, Path(settings['host_debs']),
        '6.8.0-151-generic', Path(settings['modules_extra']),
        helper('sbk-edge-boot-source-probe'), sysroot, Path(settings['env_tools']),
        Path(settings['rauc_target']), helper('sbk-edge-boot-handler-lab'),
        helper('sbk-edge-rauc-process-lab'), public)
    host = Path(prepared['qemu']).parents[2]
    modules = prepare_install_modules(output, [
        one((packages/'debs').glob('linux-modules-6.8.0-151-generic_*_arm64.deb')),
        Path(settings['modules_extra'])], '6.8.0-151-generic', host, ipsec_lab=ipsec is not None)
    gateway = package(Path(settings['gateway_package']), sysroot)
    if gateway['version'] != 2:
        raise ValueError('gateway runtime package v2 required')
    reader_metadata = json.loads(Path(settings['reader_metadata']).read_text())
    reader = Path(settings['reader_metadata']).parent/'sbk-edge-rauc-reader'
    if sha(reader) != reader_metadata['closure']['sbk-edge-rauc-reader']['files'][0]['sha256']:
        raise ValueError('ARM64 signature reader changed')
    components = {'update-agent' if row['id']=='updater' else row['id']: row['path'] for row in gateway['applications']}
    root_readers = {}
    for slot in ('A', 'B'):
        tree = output/'stages'/slot
        integrity = stage_gateway(tree, gateway, output/'Image', '6.8.0-151-generic')
        stage_guard(tree, Path(settings['guarded_env']), sysroot, helper('sbk-edge-boot-effect-lab'),
                    prepared['firmware_sha256'], helper('sbk-edge-rauc-effect-lab'),
                    helper('sbk-edge-rauc-boot-client-lab'), helper('sbk-edge-rauc-guard-process-lab'))
        for name in ('state', 'payload', 'bundle', 'slot-a', 'slot-b'):
            (tree/name).mkdir(mode=0o755, exist_ok=True)
        for module in modules['modules']:
            shutil.copyfile(module['file'], tree/'modules'/(module['name']+'.ko'))
        (tree/'etc/sbk-install-modules').write_text('\n'.join(row['name'] for row in modules['modules'])+'\n')
        for source, name in [
            (helper('sbk-edge-rauc-install-lab'), 'rauc-install-lab'),
            (helper('sbk-edge-rauc-trial-dispatch-v2-lab'), 'rauc-trial-lab'),
            (helper(HEALTH_OWNER_HELPER), 'rauc-health-owner-lab'),
            (helper('sbk-edge-ota-reader-sandbox'), 'sbk-edge-ota-reader-sandbox'),
            (Path(settings['factory_helper']), 'config-branch-factory-lab'),
            (Path(settings['stage_helper']), 'ota-stage-probe'), (reader, 'sbk-edge-rauc-reader')]:
            stage_executable(tree, source, sysroot, name)
        extra = {}
        for closure in reader_metadata['closure'].values():
            for item in closure['files']:
                if item['destination'].startswith('lib/'):
                    source_path = Path(settings['reader_metadata']).parent/'stage'/item['destination']
                    if sha(source_path) != item['sha256']:
                        raise ValueError('reader runtime closure changed')
                    extra[Path(item['destination']).name] = source_path
        stage_executable(tree, Path(settings['unsquashfs']), sysroot, 'unsquashfs', extra)
        root_readers[slot] = measure(tree/'bin/rauc-health-owner-lab', include_install=True, require_b8=abandonment)
        write(tree/'etc/sbk-root-reader.json', root_readers[slot]['artifact'], 0o444)
        if sha(public) != sha(tree/'etc/rauc-guard-lab-ca.pem'):
            raise ValueError('guard CA differs from the signing CA')
        (tree/'etc/sbk-cow-rl09-lab').write_text('factory-and-boot-v1\n')
        if abandonment:
            marker = tree/'etc/sbk-cow-b8-lab'
            marker.write_text('branch-abandonment-v1\n')
            marker.chmod(0o444)
        (tree/'etc/sbk-install-policy.json').write_text('{}\n')
        fixture = tree/'lab/tests/fixtures/config/site'
        fixture.mkdir(parents=True, mode=0o755, exist_ok=True)
        for name in ('lab-2eth.hardware.json', 'site.json', 'network-2eth.json'):
            shutil.copyfile(REPO/'tests/fixtures/config/site'/name, fixture/name)
            (fixture/name).chmod(0o444)
        if ipsec is not None:
            profile = fixture/'rl10-t08-polling.json'
            shutil.copyfile(REPO/'tests/fixtures/config/site'/profile.name, profile)
            profile.chmod(0o444)
            ip_record = stage_t08_ipsec(tree, sysroot, ipsec)
            write(tree/'etc/sbk-rl10-t08-artifacts.json', {
                'version':1, 'polling_profile_sha256':sha(profile),
                'iproute2':ip_record, 'kernel_modules':{row['name']:row['sha256'] for row in modules['modules']}}, 0o444)
        source = (REPO/'tests/qemu/uboot-slot-init.sh').read_text()
        source = source.replace('set -eu\n', 'set -eu\ntrap \'printf "{\\"event\\":\\"uboot_rauc_failure\\",\\"phase\\":\\"rl09_init\\"}\\n"; /bin/busybox poweroff -f\' EXIT\n', 1)
        source = source.replace('if [ -f /etc/sbk-nor-guard-lab ] && [ "$slot" = A ]; then',
            'if [ -f /etc/sbk-nor-guard-lab ] && [ ! -f /etc/sbk-cow-rl09-lab ] && [ "$slot" = A ]; then')
        source = source.replace('if [ -f /etc/sbk-nor-guard-lab ]; then',
            'if [ -f /etc/sbk-nor-guard-lab ] && [ ! -f /etc/sbk-cow-rl09-lab ]; then')
        order_check = '    [ "$(/bin/fw_printenv -c /etc/fw_env.config -l /run -n BOOT_ORDER)" = "$expected_order" ]\n'
        if source.count(order_check)!=1:
            raise ValueError('boot init order check changed')
        source = source.replace(order_check, '''    if [ -f /etc/sbk-cow-rl09-lab ]; then
        expected_order=$(/bin/fw_printenv -c /etc/fw_env.config -l /run -n BOOT_ORDER)
        case "$expected_order" in 'A B'|'B A') ;; *) exit 2 ;; esac
    fi
'''+order_check)
        source = source.replace('$b sync\nif [ "$slot" = B ]; then', '$b sync\ntrap - EXIT\nif [ "$slot" = B ]; then')
        anchor = 'macs=\ncount=0\n'
        if source.count(anchor) != 1:
            raise ValueError('boot init hook changed')
        hook = '''while IFS= read -r module; do
  case "$module" in ''|*[!A-Za-z0-9_]*) exit 2 ;; esac
  /bin/busybox insmod "/modules/$module.ko"
done < /etc/sbk-install-modules
/bin/busybox hwclock -s -u -f /dev/rtc0
case "$slot" in A) active=/dev/vdb; inactive=/dev/vdc ;; B) active=/dev/vdc; inactive=/dev/vdb ;; esac
/bin/busybox blockdev --setro "$active"
/bin/busybox blockdev --setrw "$inactive"
/bin/busybox mount -t tmpfs -o remount,size=8m,mode=0755 /run
/bin/busybox chmod 0755 /run
case "$(/bin/busybox cat /etc/sbk-slot 2>/dev/null)" in
    A|a) inactive_slot=slot-b ;;
    B|b) inactive_slot=slot-a ;;
    *) echo 'invalid SBK slot marker' >&2; exit 1 ;;
esac
/bin/busybox mkdir -p /run/sbk/slots/"$inactive_slot"
/bin/busybox chmod 0755 /run/sbk /run/sbk/slots /run/sbk/slots/"$inactive_slot"
/bin/busybox mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
/bin/busybox mount -t ext4 -o rw /dev/vdd /state
/bin/busybox mount -t ext4 -o ro,noload /dev/vde /payload
/bin/busybox ip link set lo up
/bin/python3 -B /payload/gateway_cow_rl09.py --startup-probe
/bin/busybox sync
/bin/busybox umount /payload
/bin/busybox umount /state
'''
        (tree/'init').write_text(source.replace(anchor, hook+anchor))
        (tree/'init').chmod(0o755)
        subprocess.run(['/bin/sh', '-n', tree/'init'], check=True, timeout=5)
    paired_boot(output/'stages/boot',transient_scratch=True)
    boot_image = runner.rebuild(output, 'paired-boot', output/'stages/boot', 16*MIB)
    next(row for row in prepared['disks'] if row['name']=='boot').update(file=str(boot_image), initial_sha256=sha(boot_image))
    host_metadata = json.loads(Path(settings['rauc_host']).read_text())
    environment = dict(os.environ)
    environment.update(host_metadata['environment'])
    environment['PATH'] = settings['squashfs_host']+'/usr/bin:'+environment['PATH']
    signed = {}
    for number, (release, slot) in enumerate(releases):
        tree = output/'stages'/slot
        legacy_b8=release=='A0' and settings.get('b8_legacy_fallback_fixture',False)
        if legacy_b8:
            tree=Path(shutil.copytree(tree,output/'b8-legacy-stage'))
            write(output/'b8-legacy-reader-fixture.json',stage_b8_legacy_reader_fixture(tree),0o600)
        if release=='B1' and settings.get('b8_legacy_fallback_fixture',False):
            (tree/'etc/sbk-cow-b8-reader-transition').write_text('a0-to-b1-lab-v1\n')
        if release == 'A4' and settings.get('job5_reader_v2_fixture',False):
            write(output/'job5-reader-v2-fixture.json',stage_job5_reader_v2_fixture(tree),0o600)
        (tree/'etc/sbk-release').write_text('rl09-'+release+'\n')
        bom = {'bomFormat':'CycloneDX', 'specVersion':'1.5', 'version':1, 'components':[
            {'type':'application', 'name':name, 'hashes':[{'alg':'SHA-256', 'content':sha(tree/path)}]}
            for name,path in components.items()]}
        write(tree/'etc/sbk-application-bom.json', bom, 0o444)
        manifest = json.loads((REPO/'tests/fixtures/update/release-storage-v1.json').read_text())
        manifest['release_id'] = 'sbk-edge-linux.rl09-cow-'+release.lower()
        manifest['build_id'] = 'qemu-vmware-rl09-manager-v3'
        manifest['release_version']['patch'] = number
        manifest['platform'].update(compatible='sbk.edge.qemu.paired-gateway-lab',
                                    layout_sha256=sha(tree/'etc/sbk-image-integrity.json'))
        manifest['sbom_sha256'] = sha(tree/'etc/sbk-application-bom.json')
        for row in manifest['components']:
            row['sha256'] = sha(tree/components[row['id']])
        content = output/('content-'+release)
        content.mkdir(mode=0o700)
        write(content/'sbk-release.json', manifest)
        raw = runner.rebuild(content, 'rootfs', tree, 256*MIB)
        (content/'install-mkfs-rootfs.log').unlink()
        manifest_sha = sha(content/'sbk-release.json')
        version = '.'.join(str(manifest['release_version'][key]) for key in ('major', 'minor', 'patch'))
        (content/'manifest.raucm').write_text('[update]\ncompatible=sbk.edge.qemu.paired-gateway-lab\nversion='+version+
            '\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.ext4\n[meta.sbk-edge]\nrelease-manifest-sha256='+manifest_sha+'\n')
        config = output/'host.conf'
        config.write_text('[system]\ncompatible=sbk.edge.qemu.paired-gateway-lab\nbootloader=noop\nbundle-formats=verity\n')
        bundle = output/(release+'.raucb')
        run_logged(output/(release+'-sign.log'), [host_metadata['tool'], '--conf='+str(config), 'bundle',
            '--cert='+str(private/'trusted-leaf.pem'), '--key='+str(private/'trusted-leaf.key'),
            '--mksquashfs-args=-processors 2 -comp xz', content, bundle], environment, 150)
        signed[release] = {'slot':slot, 'bundle':str(bundle), 'bundle_sha256':sha(bundle),
            'bundle_bytes':bundle.stat().st_size, 'image':str(raw), 'image_sha256':sha(raw),
            'manifest_sha256':manifest_sha, 'release_id':manifest['release_id'], 'platform':manifest['platform']}
        if bundle.stat().st_size > 64*MIB:
            raise ValueError('RL09 fixture bundle exceeds 64 MiB')
        if abandonment:
            signed[release]['b8_readers'] = {
                'root_sha256': measure(tree/'bin/rauc-health-owner-lab',require_b8=not legacy_b8)['helper']['sha256'],
                'manager_sha256': sha(tree/components['manager'])}
        if legacy_b8:
            shutil.rmtree(tree)
        print('Signed', release, bundle.stat().st_size, flush=True)
    for slot, release in (('A','A0'), ('B','B0')):
        target = output/('active-'+slot+'.ext4')
        shutil.copyfile(signed[release]['image'], target)
        next(row for row in prepared['disks'] if row['name']==slot).update(
            file=str(target), initial_sha256=sha(target), readonly=False)
    state = output/'state-stage'
    state.mkdir(mode=0o755)
    state_image = image(output, 'state', state, 1024*MIB)
    prepared['disks'].append({'name':'journal', 'file':str(state_image), 'serial':'SBKLAB-journal',
                              'initial_sha256':sha(state_image), 'readonly':False})
    payload = output/'payload-stage'
    payload.mkdir(mode=0o700)
    stage_helpers(payload)
    public_records = {}
    startup_releases = {name for name, _ in FACTORY_RELEASES + FIRST_JOB_RELEASES}
    for name, row in signed.items():
        if name in startup_releases:
            shutil.copyfile(row['bundle'], payload/(name+'.raucb'))
        public_records[name] = {key:value for key,value in row.items() if key not in ('bundle','image')}
    write(payload/'releases.json', {'releases':public_records, 'components':components})
    platform = json.loads((REPO/'tests/fixtures/update/platform-deployment-v1.json').read_text())
    platform['platform'] = signed['A0']['platform']
    write(payload/'platform.json', platform)
    payload_image = image(output, 'payload', payload, 512*MIB)
    prepared['disks'].append({'name':'payload', 'file':str(payload_image), 'serial':'SBKLAB-payload',
                             'initial_sha256':sha(payload_image)})
    write(output/'inputs.json', {key:value for key,value in prepared.items() if key!='environment'}, 0o600)
    write(output/'settings.json', settings, 0o600)
    write(output/'signed.json', signed, 0o600)
    return prepared


def stage_t08_ipsec(tree, sysroot, inputs):
    if (type(inputs) is not dict or set(inputs) != {'ip', 'libraries'} or
            type(inputs['libraries']) is not dict or not set(inputs['libraries']) <=
            {'libbpf.so.1', 'libelf.so.1', 'libmnl.so.0', 'libcap.so.2', 'libzstd.so.1'}):
        raise ValueError('explicit T08 IPsec inputs')

    def artifact(row):
        path = Path(row['file'])
        if (set(row) != {'file', 'sha256'} or Path('/var/tmp') not in path.parents or
                path.resolve() != path or not arm64(path) or sha(path) != row['sha256']):
            raise ValueError('pinned ARM64 IPsec ELF input required')
        return path

    packaged = stage_executable(tree, artifact(inputs['ip']), sysroot, 'sbk-t08-ip',
                               {name:artifact(row) for name,row in inputs['libraries'].items()})
    return {row['destination']:row['sha256'] for row in packaged['files']}


def stage_first_install_policy(output, signed):
    release = signed['B1']
    job = output/'payload-stage/job-1'
    if sha(job/'valid.raucb') != release['bundle_sha256']:
        raise ValueError('first install payload must match signed B1')
    write(job/'policy.json', {'format':'sbk.edge.qemu.signed-install-policy', 'version':4,
        'compatible':'sbk.edge.qemu.paired-gateway-lab', 'image_bytes':256*MIB,
        'image_sha256':release['image_sha256'], 'production_admission':False,
        'layout':'qemu-slot-kernel-v1', 'kernel_sha256':sha(output/'Image'),
        'kernel_release':'6.8.0-151-generic', 'reader_gate':True, 'job':'b'*32,
        'bundle_sha256':release['bundle_sha256'], 'release_sha256':release['manifest_sha256']})
    write(job/'sbk-last-good.json', {'format':'sbk.edge.qemu.initial-last-good', 'version':1,
        'source_slot':'A', 'image_sha256':signed['A0']['image_sha256']})


def install_probe(output, *, retry_reserve=False, rl10_stage=None):
    if Path('/var/tmp') not in output.parents or not output.is_dir() or output.is_symlink():
        raise ValueError('existing private RL09 output required')
    if not (output/'startup-report.json').is_file() or (output/'install-report.json').exists():
        raise ValueError('completed startup checkpoint and fresh install probe required')
    if retry_reserve:
        serial = output/'install-serial.log'
        if not (output/'install-command.json').is_file() or not serial.is_file() or serial.stat().st_size>4*MIB:
            raise ValueError('existing bounded preflight evidence required')
        events = []
        for line in serial.read_text().splitlines():
            if line.startswith('{'):
                try:
                    events.append(json.loads(line))
                except ValueError:
                    pass  # A killed guest may end with an incomplete diagnostic.
        started = [row['phase'] for row in events if row.get('event')=='config_cow_phase_started']
        completed = [row['phase'] for row in events if row.get('event')=='config_cow_phase_completed']
        if (started, completed) not in ((['reserve'], []), (['reserve','hold'], ['reserve'])) or any(
                row.get('event')=='uboot_generation_installed' for row in events):
            raise ValueError('retry is limited to reserve or an uncompleted first hold')
        attempt = 1
        while (output/('reserve-attempt-'+str(attempt)+'-install-serial.log')).exists():
            attempt += 1
        for name in ('install-command.json','install-serial.log','install-mkfs-payload.log'):
            if (output/name).exists():
                (output/name).rename(output/('reserve-attempt-'+str(attempt)+'-'+name))
    elif (output/'install-command.json').exists():
        raise ValueError('an install boot was already started; inspect native recovery before replay')
    prepared = json.loads((output/'inputs.json').read_text())
    for row in prepared['disks']:
        if row['name']!='journal' and sha(Path(row['file']))!=row['initial_sha256']:
            raise ValueError('pre-install slot or payload changed')
    if not (output/'startup-inputs.json').exists():
        write(output/'startup-inputs.json', prepared, 0o600)
    signed = json.loads((output/'signed.json').read_text())
    release = signed['B1']
    payload = output/'payload-stage'
    job = payload/'job-1'
    ingress = None
    if retry_reserve:
        if not job.is_dir() or job.is_symlink() or sha(job/'valid.raucb')!=release['bundle_sha256']:
            raise ValueError('same preflight candidate required')
    else:
        job.mkdir(mode=0o700)
        if rl10_stage is None:
            shutil.copyfile(release['bundle'], job/'valid.raucb')
        else:
            from rl10_ota_handoff import copy_ready
            ingress = copy_ready(rl10_stage, job/'valid.raucb', release)
            write(output/'rl10-staging-handoff.json', ingress, 0o600)
    stage_first_install_policy(output, signed)
    scenario = {'mode':'install', 'job':1}
    settings = json.loads((output/'settings.json').read_text())
    seed_services = settings.get('pre_ota_service_data', False)
    if type(seed_services) is not bool or (seed_services and retry_reserve):
        raise ValueError('pre-OTA seed requires a fresh install on the LAB source')
    if seed_services:
        scenario['pre_ota_services'] = True
    if retry_reserve:
        scenario['retry_reserve'] = True
    write(payload/'scenario.json', scenario)
    stage_helpers(payload)
    actors = None
    if settings.get('execution_actors'):
        source = Path(settings['execution_actors'])
        manifest = json.loads((source/'manifest.json').read_text())
        target = payload/'root-actors'
        target.mkdir(mode=0o700, exist_ok=True)
        roles = {'installer':('sbk-edge-rauc-install-lab','rauc-install-lab'),
                 'trial':('sbk-edge-rauc-trial-dispatch-v2-lab','rauc-trial-lab')}
        actors = {'format':'sbk.edge.qemu.actor-package', 'version':1, 'actors':{}}
        for role, (binary, leaf) in roles.items():
            program = source/'stripped'/binary
            if sha(program)!=manifest[binary]['files'][0]['sha256'] or not arm64(program):
                raise ValueError('measured ARM64 Root actor required')
            shutil.copyfile(program, target/leaf)
            (target/leaf).chmod(0o755)
            actors['actors'][role] = {'path':'/payload/root-actors/'+leaf, 'sha256':sha(program)}
        write(payload/'actor-package.json', actors)
    payload_image = output/'payload.ext4'
    payload_image.unlink()
    payload_image = image(output, 'payload', payload, 512*MIB, log_name='install-mkfs-payload.log')
    next(row for row in prepared['disks'] if row['name']=='payload')['initial_sha256'] = sha(payload_image)
    write(output/'inputs.json', prepared, 0o600)
    prepared.update(gateway_clock_model=settings.get('gateway_clock_model', 'wall'), gateway_boot=True,
                    gateway_clock_sleep=settings.get('gateway_clock_sleep', False), candidate_reader_gate=True)
    if ingress:
        prepared['rl10_wan_fault'] = 'install'
    host = Path(prepared['qemu']).parents[2]
    prepared['environment'] = dict(os.environ, LD_LIBRARY_PATH=str(host/'usr/lib/x86_64-linux-gnu')+':'+str(host/'lib/x86_64-linux-gnu'))
    spec = importlib.util.spec_from_file_location('signed_runner', REPO/'tools/qemu/run-ota-signed-install-lab.py')
    runner = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runner)
    observed = runner.exercise(output, prepared, generation=True)
    events = observed['events']
    def event(name):
        rows = [row for row in events if row.get('event')==name]
        if len(rows)!=1:
            raise ValueError('COW install event cardinality '+name)
        return rows[0]
    phases = [row for row in events if row.get('event')=='config_cow_phase_completed']
    if [row['phase'] for row in phases]!=['reserve','hold','prepare','install','activate']:
        raise ValueError('COW complete Root phase sequence')
    awaiting = event('config_cow_awaiting_reboot')
    installed = event('rl09_cow_installed')
    boot = event('rl09_cow_boot_complete')
    if awaiting['job']!='b'*32 or awaiting['generation']!=1 or installed['job']!=awaiting['job'] or boot['slot']!='A':
        raise ValueError('COW install job/boot binding')
    receipt = phases[3]['root_result']['receipt']
    if receipt['outcome']!='installed' or receipt['recovered'] or receipt['generation']!=1:
        raise ValueError('COW installed native receipt')
    images = {row['name']:sha(Path(row['file'])) for row in prepared['disks'] if row['name'] in ('A','B')}
    if images!={'A':signed['A0']['image_sha256'], 'B':release['image_sha256']}:
        raise ValueError('COW direct slot readback')
    startup = event('rl09_cow_startup')
    if startup['boot']!=boot['boot'] or startup['slot']!='A' or not installed['identity_preserved'] or not installed['credential_preserved']:
        raise ValueError('COW source startup and factory preservation')
    report = {'boot':boot, 'job':awaiting['job'], 'generation':1, 'phases':phases,
        'execution_actor_package':actors,
        'images_sha256':images, 'identity_sha256':startup['identity_sha256'],
        'credential_sha256':startup['credential_sha256'], 'gateway_clock_model':prepared['gateway_clock_model'],
        'signed_install_tested':True, 'activation_tested':True, 'health_confirmation_tested':False,
        'target_boot_tested':False, 'physical_timing_verified':False, 'board_tested':False, 'production_admission':False}
    seeded = service_data_result(events, 'rl09_cow_pre_ota_services',boot=startup['boot'],slot='A',
                                 expected=None if seed_services else False)
    if seeded is not None:
        reserve_enter = next(i for i,row in enumerate(events) if row.get('event')=='config_cow_phase_started' and row.get('phase')=='reserve')
        if not events.index(startup) < events.index(seeded) < reserve_enter:
            raise ValueError('real service saves must precede the install reservation')
        report['pre_ota_services'] = {'source_boot':startup['boot'],
            **{key:seeded[key] for key in ('witness_sha256','profile_sha256','cursor','sequence','polling_revision','time_revision')}}
    write(output/'install-report.json', report, 0o600)
    print(json.dumps(report), flush=True)


def successor_health_scenario(installed, environment, sector_sha):
    phases = installed['phases']
    reserve, _, prepare, _, activate = phases
    job = installed['job']
    generation = installed['generation']
    if type(generation) is not int or not 2 <= generation <= 5:
        raise ValueError('successor health requires generation 2–5')
    source, target = ('A','B') if generation % 2 else ('B','A')
    expected = {'BOOT_ORDER':target+' '+source,'BOOT_'+target+'_LEFT':'1','BOOT_'+source+'_LEFT':'2',
                'SBK_TRIAL_GENERATION':str(generation),
                'SBK_TRIAL_BOOT':installed['boot']['boot']}
    operation = environment.get('SBK_TRIAL_OP','')
    if (installed['boot']['slot'] != source or
            installed['candidate']['release'] != target+str(generation) or installed['candidate']['slot'] != target or
            installed['target_boot_tested'] is not False or installed['health_confirmation_tested'] is not False or
            installed['production_admission'] is not False or
            [row['phase'] for row in phases] != ['reserve','hold','prepare','install','activate'] or
            any(row['job'] != job or row['generation'] != generation for row in phases) or
            reserve['root_result']['job'] != job or
            prepare['registry_revision'] != activate['registry_revision'] or
            activate['root_result']['receipt']['observed']['sector_sha256'] != sector_sha or
            any(environment.get(key) != value for key,value in expected.items()) or
            len(operation) != 32 or operation == '0'*32 or any(char not in '0123456789abcdef' for char in operation)):
        raise ValueError('exact activation required for successor target health')
    return {'mode':'successor-target-health','job':generation,'job_id':job,
            'plan_sha256':reserve['root_result']['plan_sha256'],'install_boot':installed['boot']['boot'],
            'trial_operation':operation,'registry_revision':activate['registry_revision']}


def successor_confirmation_readback(report, scenario, before_nor, after_nor, sector_sha):
    target, health, release = (report[key] for key in ('target','health','source_release'))
    root, main = health['root_result'], health['updater_receipt']
    root_release = release['root_result']
    boot = target['boot'].replace('-','')
    operation = health['operation']
    generation = scenario['job']
    slot = 'B' if generation % 2 else 'A'
    binding = {'boot':boot,'generation':generation,'slot':slot,'operation':operation}
    expected = before_nor | {'BOOT_'+slot+'_LEFT':'3','SBK_HEALTH_BOOT':target['boot'],'SBK_HEALTH_OP':operation}
    if (target['job'] != scenario['job_id'] or target['generation'] != generation or target['slot'] != slot or
            target['plan_sha256'] != scenario['plan_sha256'] or target['counter_rearmed'] is not False or
            any(any(row.get(key) != value for key,value in binding.items()) for row in (health,release['confirmation'])) or
            any(release['confirmation'][key] != health[key] for key in ('root_result','updater_receipt','health_window')) or
            root['job'] != scenario['job_id'] or root['operation'] != operation or root['boot'] != boot or root['slot'] != slot or
            root['readback_sha256'] != sector_sha or root['production_admission'] is not False or
            main['operation'] != operation or main['phase'] != 3 or main['journal_phase'] != 3 or main['reason'] != 12 or
            len(operation) != 32 or operation == '0'*32 or any(char not in '0123456789abcdef' for char in operation) or
            operation == before_nor.get('SBK_HEALTH_OP') or
            any(root_release.get(key) != value for key,value in
                {'state':'observed','error':0,'broker_error':0,'production_admission':False,
                 'registry_revision':scenario['registry_revision']+1}.items()) or after_nor != expected):
        raise ValueError('successor confirmation or release readback differs')
    rolling_health_summary(health.get('health_window'), slot=slot, boot=boot, generation=generation)


def target_health_probe(output, *, successor=False, rl10_wan_cut=False, reporting=None, cloud=None, dependency=None):
    if Path('/var/tmp') not in output.parents or not output.is_dir() or output.is_symlink():
        raise ValueError('existing private RL09 output required')
    install_report = output/('successor-install-report.json' if successor else 'install-report.json')
    if not install_report.is_file() or install_report.is_symlink():
        raise ValueError('verified install and activation required before target health')
    installed=json.loads(install_report.read_text())
    if installed.get('signed_install_tested') is not True or installed.get('activation_tested') is not True or installed.get('execution_actor_package') is not None:
        raise ValueError('fully signed native Root cohort required before target health')
    cold_index = 2 if successor else None
    prefix = 'cold-2' if successor else 'cold'
    if any((output/name).exists() or (output/name).is_symlink() for name in
           (prefix+'-command.json',prefix+'-serial.log','target-health-report.json')):
        raise ValueError('target boot already started; inspect recovery instead of replay')
    if successor and any(not (output/name).is_file() for name in ('cold-command.json','cold-serial.log')):
        raise ValueError('verified successor install requires its completed source boot evidence')
    prepared=json.loads((output/'inputs.json').read_text())
    settings=json.loads((output/'settings.json').read_text())
    factory_reference = installed
    generation = installed['generation'] if successor else 1
    if type(generation) is not int or not 1 <= generation <= 5:
        raise ValueError('target health generation out of range')
    slot, previous_slot = ('B','A') if generation % 2 else ('A','B')
    if successor:
        paths = [Path(prepared['envstore'])]+[Path(row['file']) for row in prepared['disks']]
        if (len(set(paths)) != len(paths) or
                any(path.parent != output or path.resolve() != path or not path.is_file() for path in paths)):
            raise ValueError('successor target requires regular sibling disk images')
        signed_path = output/'signed.json'
        signed = json.loads(signed_path.read_text())
        signed_sha = json.loads((output/'cohort-lineage.json').read_text())['signed_index_sha256']
        successor_signed_origin(output,signed)
        release, previous = slot+str(generation), previous_slot+str(generation-1)
        if (sha(signed_path) != signed_sha or installed['signed_index_sha256'] != signed_sha or
                installed['candidate'] != dict(signed[release],release=release,generation=generation) or
                installed['images_sha256'] != {slot:signed[release]['image_sha256'],previous_slot:signed[previous]['image_sha256']}):
            raise ValueError('successor target requires the original signed slot pair')
        if generation == 5:
            job5_install_evidence(installed,signed)
        factory_reference = json.loads((output/'install-report.json').read_text())
        seed, expected_data = successor_service_baseline(output,installed,factory_reference)
    else:
        seed = installed.get('pre_ota_services')
        expected_data = seed if seed is not None else False
    before={row['name']:sha(Path(row['file'])) for row in prepared['disks'] if row['name'] in ('A','B')}
    if before!=installed['images_sha256']:
        raise ValueError('activated signed slot pair changed')
    with Path(prepared['envstore']).open('rb') as source:
        sector = source.read(NOR_ERASE_BYTES)
        environment=decode_environment(sector[:ENV_BYTES])
        if successor:
            source.seek(ENV_BYTES)
            nor_tail_sha = hashlib.file_digest(source,'sha256').hexdigest()
    if successor:
        scenario = successor_health_scenario(installed,environment,hashlib.sha256(sector).hexdigest())
    else:
        if environment.get('BOOT_ORDER')!='B A' or int(environment.get('BOOT_B_LEFT','0'),16)!=1 or environment.get('SBK_TRIAL_GENERATION')!='1' or environment.get('SBK_TRIAL_BOOT')!=installed['boot']['boot']:
            raise ValueError('native activated trial environment required')
        scenario = {'mode':'target-health','job':1}
    payload=output/'payload-stage'
    if reporting is not None and (successor or rl10_wan_cut):
        raise ValueError('OTA-T15 reporting requires an isolated B1 trial')
    if cloud is not None and (successor or rl10_wan_cut or reporting is not None):
        raise ValueError('Cloud outage requires its own B1 trial')
    if dependency is not None and (dependency not in ('vpn','modbus') or successor or rl10_wan_cut or
            reporting is not None or cloud is not None or 'rl10_t08_ipsec' not in settings):
        raise ValueError('dependency outage requires its own signed T08 B1 trial')
    if reporting is None:
        stage_helpers(payload, trial_fault=cloud is not None or dependency is not None, ipsec_lab=dependency == 'vpn')
    else:
        stage_helpers(payload, reporting=reporting)
    if cloud is not None:
        scenario['rl10_cloud_outage'] = True
        cloud.stage(payload)
    if dependency is not None:
        scenario['rl10_t08_dependency'] = dependency
    if seed is not None:
        scenario['pre_ota_services'] = {key:seed[key] for key in ('source_boot','witness_sha256','profile_sha256')}
        if successor:
            scenario['pre_ota_services'].update(predecessor_cursor=expected_data['cursor'],
                                                predecessor_sequence=expected_data['sequence'])
    write(payload/'scenario.json',scenario)
    payload_image=output/'payload.ext4'
    payload_image.unlink()
    image(output,'payload',payload,512*MIB,log_name='target-health-mkfs-payload.log')
    next(row for row in prepared['disks'] if row['name']=='payload')['initial_sha256']=sha(payload_image)
    write(output/'inputs.json',prepared,0o600)
    prepared.update(gateway_clock_model=settings.get('gateway_clock_model','wall'),gateway_boot=True,
        gateway_clock_sleep=settings.get('gateway_clock_sleep',False),candidate_reader_gate=True)
    host=Path(prepared['qemu']).parents[2]
    prepared['environment']=dict(os.environ,LD_LIBRARY_PATH=str(host/'usr/lib/x86_64-linux-gnu')+':'+str(host/'lib/x86_64-linux-gnu'))
    spec=importlib.util.spec_from_file_location('signed_runner',REPO/'tools/qemu/run-ota-signed-install-lab.py')
    runner=importlib.util.module_from_spec(spec);spec.loader.exec_module(runner)
    if rl10_wan_cut:
        if successor or not (output/'rl10-staging-handoff.json').is_file():
            raise ValueError('RL10 trial WAN cut requires the staged B1 install')
        prepared['rl10_wan_fault'] = 'trial'
    if reporting is not None:
        prepared.update(reporting_lab=reporting, reporting_mode='outage')
    if cloud is not None:
        prepared['rl10_cloud_lab'] = cloud
    result=runner.exercise(output,prepared,cold=True,cold_index=cold_index,generation=True)
    def unique(name):
        rows=[row for row in result['events'] if row.get('event')==name]
        if len(rows)!=1: raise ValueError('target health event cardinality '+name)
        return rows[0]
    startup=unique('rl09_cow_startup');target=unique('rl09_cow_target_boot')
    probe=unique('uboot_env_tools')
    if probe.get('wrote') is not False or probe.get('counter_write') is not False:
        raise ValueError('target boot smoke probe wrote NOR after activation')
    healthy=unique('rl09_cow_target_healthy');released=unique('rl09_cow_source_released')
    boot=unique('rl09_cow_boot_complete')
    if (startup['slot']!=boot['slot'] or boot['slot']!=slot or startup['boot']!=boot['boot'] or
            healthy['boot']!=boot['boot'].replace('-','') or startup['boot']==installed['boot']['boot']):
        raise ValueError('actual target reboot and native health binding')
    if not successor:
        rolling_health_summary(healthy.get('health_window'), slot=slot, boot=boot['boot'].replace('-',''))
    if any(startup[key]!=factory_reference[key] for key in ('identity_sha256','credential_sha256')):
        raise ValueError('target boot factory identity changed')
    after={row['name']:sha(Path(row['file'])) for row in prepared['disks'] if row['name'] in ('A','B')}
    if after!=before or not released['identity_preserved'] or not released['credential_preserved']:
        raise ValueError('target health changed slots or factory identity')
    report={'target':target,'health':healthy,'source_release':released,'signed_slots_unchanged':True,
        'boot_probe_nor_write':False,
        'factory_identity_preserved':True,'fully_signed_updated_root_cohort':True,
        'target_boot_tested':True,'health_confirmation_tested':True,'rollback_tested':False,
        'counter_rearmed':False,'physical_timing_verified':False,'board_tested':False,'production_admission':False}
    if dependency is not None:
        outage=unique('rl10_t08_dependency_down'); lan=unique('rl10_t08_lan_readback')
        report['dependency_outage']=validate_t08_dependency(dependency, outage, lan, startup, healthy, installed)
        if not result['events'].index(outage) < result['events'].index(lan) < result['events'].index(healthy):
            raise ValueError('T08 outage, LAN readback and confirmation event order')
    if successor:
        counters = 'A=0 B=2' if slot == 'A' else 'A=2 B=0'
        if (result['selections'] != ['SBK_BOOT_SELECTION slot='+slot+' '+counters] or
                target['boot'] != boot['boot'] or target['config_branch'] != startup['config_branch'] or
                not result['events'].index(startup) < result['events'].index(target) < result['events'].index(healthy) <
                    result['events'].index(released) < result['events'].index(boot)):
            raise ValueError('successor target boot and release sequence differs')
        with Path(prepared['envstore']).open('rb') as source:
            confirmed = source.read(NOR_ERASE_BYTES)
            tail = hashlib.sha256(confirmed[ENV_BYTES:])
            flash = hashlib.sha256(confirmed)
            while chunk := source.read(MIB):
                tail.update(chunk)
                flash.update(chunk)
        if tail.hexdigest() != nor_tail_sha:
            raise ValueError('successor health changed NOR tail')
        successor_confirmation_readback(report,scenario,environment,decode_environment(confirmed[:ENV_BYTES]),
                                        hashlib.sha256(confirmed).hexdigest())
        report.update(nor_tail_unchanged=True,confirmed_nor_sha256=flash.hexdigest(),job=installed['job'],generation=generation)
        if generation == 5:
            protected = unique('rl09_cow_job5_protected_state')
            if (protected['job'] != installed['job'] or protected['boot'] != boot['boot'] or
                    protected.get('production_admission') is not False or
                    not result['events'].index(released) < result['events'].index(protected) < result['events'].index(boot)):
                raise ValueError('B5 protected state must follow the applied release on the same boot')
            report['job5_protected_sha256'] = job5_protected_state(protected['protected_sha256'],
                installed['observed_source']['retained']['job5_rollover']['proposal']['proposal_sha256'],
                hashlib.sha256(confirmed).hexdigest())
    preserved = service_data_result(result['events'],'rl09_cow_verified_pre_ota_services',boot=boot['boot'],slot=slot,
                                     expected=expected_data,job=generation)
    if preserved is not None:
        report['pre_ota_service_readback'] = preserved
    write(output/'target-health-report.json',report,0o600)
    print(json.dumps(report),flush=True)


def validate_t08_dependency(dependency, outage, lan, startup, healthy, installed):
    profile = startup.get('rl10_polling_profile_sha256')
    binding = {'boot':healthy['boot'], 'slot':'B', 'job':installed['job'], 'dependency':dependency}
    root = healthy['root_result']
    if (any(any(row.get(key)!=value for key,value in binding.items()) for row in (outage,lan)) or
            startup['boot'].replace('-','')!=healthy['boot'] or not profile or
            outage.get('polling_profile_sha256')!=profile or lan.get('operation')!=healthy['operation'] or
            lan.get('pcc_kw')!=2.5 or lan.get('pcc_quality')!=0 or
            root['deadline_ms']-root['issued_ms']!=1000 or root['effect_dispatches']!=1):
        raise ValueError('T08 signed trial, LAN health or Root proof did not match')
    if dependency == 'vpn':
        packets=outage.get('esp_packets')
        if (type(packets) is not list or len(packets)!=2 or any(type(value) is not int or value<=0 for value in packets) or
                any(outage.get(key) is not True for key in ('peer_states_removed','protected_path_down',
                                                           'underlay_reachable','wan_reachable')) or
                lan.get('production_quality')!=0):
            raise ValueError('T08 VPN fault and independent controls required')
    elif (outage.get('peer')!='optional_modbus_pcs' or outage.get('peer_exited') is not True or
            outage.get('trial_candidate') is not True or outage.get('production_quality')!=0x80 or
            lan.get('production_quality')!=0x80):
        raise ValueError('T08 optional PCS fault must preserve local trial health')
    return {'outage':outage,'lan':lan,'root_deadline_ms':1000}


def successor_install_result(events, boot, inputs, image_bytes, images, before_nor, after_nor, sector_sha):
    def one_event(name):
        rows = [row for row in events if row.get('event') == name]
        if len(rows) != 1:
            raise ValueError('successor install event cardinality '+name)
        return rows[0]

    predecessor, candidate = inputs['predecessor'], inputs['candidate']
    source, target = predecessor['slot'], candidate['slot']
    generation = candidate['generation']
    installed = one_event('rl09_cow_installed')
    awaiting = one_event('config_cow_awaiting_reboot')
    job = installed['job']
    binding = {'job':job, 'generation':generation, 'production_admission':False}
    phase_order = ('reserve','hold','prepare','install','activate')
    started = [row for row in events if row.get('event') == 'config_cow_phase_started']
    completed = [row for row in events if row.get('event') == 'config_cow_phase_completed']
    timeline = [row for row in events if row.get('event') in ('config_cow_phase_started','config_cow_phase_completed')]
    if ([row['phase'] for row in started] != list(phase_order) or
            [row['phase'] for row in completed] != list(phase_order) or
            timeline != [row for pair in zip(started, completed) for row in pair] or
            any(any(row.get(key) != value for key,value in binding.items()) for row in completed+[installed,awaiting]) or
            any(row['job'] != job or row['production_admission'] is not False for row in started) or
            not events.index(completed[-1]) < events.index(awaiting) < events.index(installed) < events.index(boot) or
            type(job) is not str or len(job) != 32 or any(char not in '0123456789abcdef' for char in job) or
            job == predecessor['job'] or boot['slot'] != source or installed['boot'] != boot['boot'] or
            installed['source_slot'] != source or installed['target_slot'] != target or
            installed['identity_preserved'] is not True or installed['credential_preserved'] is not True):
        raise ValueError('successor install job, boot or Root phase binding differs')

    reserve, hold, prepare, install, activate = (row['root_result'] for row in completed)
    reserved = {'event':'config_branch_reservations_ready', 'source_slot':'slot-'+source.lower(),
                'target_slot':'slot-'+target.lower(), 'plan_sha256':installed['plan_sha256'], **binding}
    if (any(reserve.get(key) != value for key,value in reserved.items()) or
            any(row.get('event') != 'config_branch_writer_result' or row.get('state') != 'observed' or
                row.get('error') != 0 or row.get('broker_error') != 0 for row in (hold,prepare)) or
            not completed[0]['registry_revision'] < hold['registry_revision'] < prepare['registry_revision']):
        raise ValueError('successor reservation or branch publication differs')

    receipt, activation = install['receipt'], activate['receipt']
    observed, activated = receipt['observed'], activation['observed']
    expected_images = {source:inputs['snapshot_sha256'][source], target:candidate['image_sha256']}
    expected_nor = before_nor | {'BOOT_ORDER':target+' '+source, 'BOOT_'+target+'_LEFT':'1',
        'SBK_TRIAL_GENERATION':str(generation), 'SBK_TRIAL_BOOT':boot['boot']}
    trial_operation = after_nor.get('SBK_TRIAL_OP', '')
    expected_nor['SBK_TRIAL_OP'] = trial_operation
    if (install.get('event') != 'uboot_generation_installed' or install.get('boot_activation') is not False or
            activate.get('event') != 'uboot_generation_activated' or activate.get('full_app_health') is not False or
            any(row.get('production_admission') is not False for row in (install,activate)) or
            any(row['outcome'] != outcome or row['recovered'] is not False or row['generation'] != generation
                for row,outcome in ((receipt,'installed'),(activation,'activated'))) or
            observed['boot'] != boot['boot'] or observed['running_slot'] != source or
            observed['source_sha256'] != expected_images[source] or observed['target_sha256'] != expected_images[target] or
            observed['image_bytes'] != image_bytes or observed['nor']['source_attempts'] != int(before_nor['BOOT_'+source+'_LEFT'],16) or
            observed['nor']['target_attempts'] != 0 or activation['boot'] != boot['boot'] or activation['running_slot'] != source or
            activated['sector_sha256'] != sector_sha or activated['source_attempts'] != observed['nor']['source_attempts'] or
            activated['target_attempts'] != 1 or after_nor != expected_nor or images != expected_images or
            len(trial_operation) != 32 or any(char not in '0123456789abcdef' for char in trial_operation) or
            trial_operation == before_nor.get('SBK_TRIAL_OP')):
        raise ValueError('successor install or activation readback differs')
    return {'boot':boot, 'job':job, 'generation':generation, 'phases':completed, 'images_sha256':images,
            'execution_actor_package':None,
            'signed_install_tested':True, 'activation_tested':True, 'target_boot_tested':False,
            'health_confirmation_tested':False, 'five_jobs_tested':False, 'production_admission':False}


def validate_factory_reclaim_preview(preview, signed):
    if set(preview) == {'status'} and preview['status'] in ('retention_unresolved','no_new_prefix','predecessor_unverified'):
        return
    expected = {'slot-'+slot.lower():{key:signed[slot+'0'][key] for key in ('manifest_sha256','bundle_sha256','bundle_bytes')}
                for slot in ('A','B')}
    digest = preview.get('proposal_sha256','')
    if (set(preview) != {'status','generation','proposal_sha256','archives'} or preview['status'] != 'verified' or
            type(preview['generation']) is not int or preview['generation'] != 0 or
            type(digest) is not str or len(digest) != 64 or digest == '0'*64 or any(ch not in '0123456789abcdef' for ch in digest) or
            preview['archives'] != expected):
        raise ValueError('factory reclaim preview differs from signed A0/B0')


def validate_factory_reclaim(retained, signed):
    evidence = retained.get('factory_reclaim', {})
    proposal = evidence.get('proposal', {})
    if (set(evidence) != {'proposal','archive_counts_before','checkpoint'} or
            evidence['checkpoint'] != '/state/cow/lineage' or proposal.get('status') != 'verified'):
        raise ValueError('B3 requires the verified factory checkpoint before reservation')
    validate_factory_reclaim_preview(proposal, signed)
    before, after = evidence['archive_counts_before'], retained['archive_counts']
    slots = {'slot-a','slot-b'}
    if (set(before) != slots or set(after) != slots or retained['new_reservation_blockers'] or
            before['slot-b']['entries'] != before['slot-b']['quota'] or
            any(set(before[slot]) != {'entries','quota'} or type(before[slot]['entries']) is not int or
                type(before[slot]['quota']) is not int or not 1 < before[slot]['entries'] <= before[slot]['quota'] or
                after[slot] != {'entries':before[slot]['entries']-1,'quota':before[slot]['quota']}
                for slot in slots)):
        raise ValueError('B3 factory archive quota readback differs')


def validate_job5_rollover_preview(preview, signed):
    digests = {'previous_sha256','proposal_sha256','boundary_last_good_sha256','active_last_good_sha256'}
    archives = {'slot-'+slot.lower():{key:signed[release][key]
        for key in ('manifest_sha256','bundle_sha256','bundle_bytes')}
        for slot,release in (('A','A2'),('B','B1'))}
    if (set(preview) != digests | {'status','archives'} or preview['status'] != 'verified' or
            any(type(preview[key]) is not str or len(preview[key]) != 64 or preview[key] == '0'*64 or
                any(ch not in '0123456789abcdef' for ch in preview[key]) for key in digests) or
            preview['previous_sha256'] == preview['proposal_sha256'] or preview['archives'] != archives):
        raise ValueError('B5 rollover proposal differs from signed archive and checkpoint evidence')


def validate_job5_rollover(retained, signed):
    report = retained.get('job5_rollover', {})
    if (set(report) != {'proposal','checkpoint','archive_counts_before','registry_revision_before',
                       'retired_generations','retained_generations','protected_before'} or
            report['checkpoint'] != '/state/cow/lineage' or report['retired_generations'] != [1,2] or
            report['retained_generations'] != [3,4] or retained['new_reservation_blockers'] or
            type(report['registry_revision_before']) is not int or
            type(retained['registry_revision']) is not int or
            retained['registry_revision'] <= report['registry_revision_before']):
        raise ValueError('B5 requires committed rollover before reservation')
    validate_job5_rollover_preview(report['proposal'],signed)
    before, after = report['archive_counts_before'], retained['archive_counts']
    if (set(before) != {'slot-a','slot-b'} or set(after) != set(before) or
            before['slot-b']['entries'] != before['slot-b']['quota'] or
            any(set(row) != {'entries','quota'} or type(row['entries']) is not int or
                type(row['quota']) is not int or not 1 < row['entries'] <= row['quota'] or
                after[slot] != {'entries':row['entries']-1,'quota':row['quota']} for slot,row in before.items())):
        raise ValueError('B5 rollover quota readback differs')


def job5_install_evidence(installed, signed):
    quota_sha = installed.get('job5_quota_report_sha256')
    if (type(quota_sha) is not str or len(quota_sha) != 64 or quota_sha == '0'*64 or
            any(ch not in '0123456789abcdef' for ch in quota_sha)):
        raise ValueError('B5 target requires the verified quota and rollover evidence')
    validate_job5_rollover(installed['observed_source']['retained'],signed)


def job5_protected_state(state, lineage_sha, nor_sha):
    if (not isinstance(state,dict) or set(state) != {'selection','context','registry','head','lineage','nor_sector'} or
            state['lineage'] != lineage_sha or state['nor_sector'] != nor_sha or
            any(type(value) is not str or len(value) != 64 or value == '0'*64 or
                any(ch not in '0123456789abcdef' for ch in value) for value in state.values())):
        raise ValueError('B5 protected state must bind the committed v3 lineage and actual NOR sector')
    return state


def job5_cold_result(events, startup, boot, inputs, expected_manifests, nor_sha, prior, service_witness):
    rows = [row for row in events if row.get('event') == 'rl09_cow_job5_cold_readback']
    probes = [row for row in events if row.get('event') == 'uboot_env_tools']
    readonly = [row for row in events if row.get('event') == 'uboot_rauc_readonly']
    forbidden = {'rl09_cow_target_healthy','rl09_cow_source_released','rl09_cow_successor_source',
                 'config_cow_phase_started','config_cow_phase_completed','uboot_generation_installed',
                 'uboot_generation_activated','config_branch_reservations_ready'}
    if len(rows) != 1 or len(probes) != 1 or len(readonly) != 1 or any(row.get('event') in forbidden for row in events):
        raise ValueError('B5 cold readback requires exactly one read-only observation and no OTA effects')
    observed, = rows
    prior_state = inputs['job5_protected_sha256']
    protected = job5_protected_state(observed['protected_sha256'],prior_state['lineage'],nor_sha)
    retained = observed['retained']
    job = inputs['predecessor']['job']
    data = service_data_result(events,'rl09_cow_verified_pre_ota_services',boot=boot['boot'],slot='B',
                               expected=service_witness,job=5)
    if (observed['job'] != job or type(observed['generation']) is not int or observed['generation'] != 5 or
            observed['slot'] != 'B' or observed['boot'] != boot['boot'] or
            type(observed['effect_dispatches']) is not int or observed['effect_dispatches'] != 0 or
            observed.get('production_admission') is not False or
            readonly[0]['status']['boot_primary'] != 'rootfs.1' or readonly[0].get('mark_denied') is not True or
            readonly[0].get('environment_unchanged') is not True or readonly[0].get('credentials_verified') is not True or
            probes[0].get('wrote') is not False or probes[0].get('counter_write') is not False or
            any(protected[key] != prior_state[key] for key in prior_state if key != 'nor_sector') or
            retained['slots'] != expected_manifests or retained['registry_sha256'] != prior_state['registry'] or
            retained['lineage_sha256'] != prior_state['lineage'] or
            retained['registry_revision'] != prior['source_release']['root_result']['registry_revision'] or
            retained['release_operation'] != hashlib.sha256(('rl09-release-source:'+job).encode()).hexdigest()[:32] or
            not events.index(startup) < events.index(data) < events.index(observed) < events.index(boot)):
        raise ValueError('B5 cold state, release or service evidence differs from confirmed B5')
    return observed, data


def job5_reader_v2_fixture(source):
    signed = json.loads(cohort_artifact(source,'signed.json').read_text())
    origin = successor_signed_origin(source,signed)
    marker = cohort_artifact(origin,'job5-reader-v2-fixture.json')
    if not 0 < marker.stat().st_size <= 4096:
        raise ValueError('bounded A4 v2 fixture evidence required')
    fixture = json.loads(marker.read_text())
    digests = ('elf_sha256','original_elf_sha256')
    if (set(fixture) != {'release','slot','lineage_reader_version',*digests} or
            (fixture['release'],fixture['slot'],fixture['lineage_reader_version']) != ('A4','A',2) or
            fixture['elf_sha256'] == fixture['original_elf_sha256'] or
            any(type(fixture[key]) is not str or len(fixture[key]) != 64 or fixture[key] == '0'*64 or
                any(ch not in '0123456789abcdef' for ch in fixture[key]) for key in digests)):
        raise ValueError('exact A4 v2 fixture evidence required')
    return fixture


def job5_reader_v2_result(events, startup, boot, inputs, expected_manifests, nor_sha, signed, fixture):
    rows = [row for row in events if row.get('event') == 'rl09_cow_job5_reader_v2_denied']
    forbidden = {'config_lineage_checkpoint_prepared','config_lineage_checkpoint_published',
                 'config_lineage_checkpoint_reclaimed','config_cow_phase_started','config_cow_phase_completed',
                 'rl09_cow_successor_source','rl09_cow_successor_reserved','config_branch_reservations_ready',
                 'rl09_cow_installed','rl09_cow_target_healthy','rl09_cow_source_released'}
    if len(rows) != 1 or any(row.get('event') in forbidden for row in events):
        raise ValueError('B5 v2 fixture requires exactly one reader denial before writes')
    result, = rows
    binding = {'job':5,'predecessor_job':inputs['predecessor']['job'],'slot':'A','boot':boot['boot'],
               'reader_sha256':fixture['elf_sha256'],'denial':'retained_reader_floor','prepared':False,
               'root_reserve_called':False,'protected_state_unchanged':True,'production_admission':False}
    retained = result['retained']
    preview = retained['job5_rollover_preview']
    validate_job5_rollover_preview(preview,signed)
    protected = job5_protected_state(retained['protected_sha256'],preview['previous_sha256'],nor_sha)
    namespace = retained['checkpoint_files']
    if (any(type(result.get(key)) is not type(value) or result.get(key) != value for key,value in binding.items()) or
            not events.index(startup) < events.index(result) < events.index(boot) or
            retained['slots'] != expected_manifests or 'installed_archive_quota' not in retained['new_reservation_blockers'] or
            not {'owner.lock','active.json'} <= namespace.keys() or
            namespace.keys() - {'owner.lock','active.json','active.next','lineage-a.json','lineage-b.json'} or
            not any(namespace[name]['sha256'] == protected['lineage'] for name in ('lineage-a.json','lineage-b.json')
                    if name in namespace)):
        raise ValueError('B5 v2 denial differs from the signed A4/B3 reader or protected state')
    return result


def job5_quota_from_same_parent(source, evidence, inputs):
    if (evidence is None or evidence.parent == source or evidence.parent.parent != source.parent or
            evidence.name != 'successor-quota-report.json' or evidence.resolve() != evidence or
            not evidence.is_file() or not 0 < evidence.stat().st_size <= 128 * 1024):
        raise ValueError('B5 requires the quota report from a separate fork of the same A4')
    raw = evidence.read_bytes()
    report = json.loads(raw)
    if (any(report.get(key) != value for key,value in inputs.items()) or
            report.get('signed_slots_unchanged') is not True or report.get('nor_tail_unchanged') is not True or
            report.get('counter_rearmed') is not False):
        raise ValueError('B5 quota report has a different signed A4 parent')
    quota = report['quota']
    if (quota.get('job') != 5 or quota.get('predecessor_job') != inputs['predecessor']['job'] or
            quota.get('slot') != 'A' or quota.get('target_slot') != 'B' or quota.get('root_reserve_called') is not False or
            quota.get('protected_state_unchanged') is not True or quota.get('production_admission') is not False or
            'installed_archive_quota' not in quota['retained']['new_reservation_blockers']):
        raise ValueError('B5 quota report does not show the required no-reserve result')
    return quota, hashlib.sha256(raw).hexdigest()


def successor_quota_result(events, startup, boot, inputs, expected_manifests, nor_sha, signed):
    rows = [row for row in events if row.get('event') == 'rl09_cow_successor_quota_blocked']
    if len(rows) != 1:
        raise ValueError('one actual successor quota observation required')
    result = rows[0]
    predecessor, candidate = inputs['predecessor'],inputs['candidate']
    binding = {'job':candidate['generation'],'predecessor_job':predecessor['job'],'boot':boot['boot'],
        'slot':predecessor['slot'],'target_slot':candidate['slot'],'production_admission':False,
        'protected_state_unchanged':True,'root_reserve_called':False}
    retained = result['retained']
    blockers = retained['new_reservation_blockers']
    capacity = retained['archive_counts']['slot-'+candidate['slot'].lower()]
    protected = result['protected_sha256']
    forbidden = {'rl09_cow_successor_source','rl09_cow_successor_reserved','rl09_cow_installed',
                 'config_cow_phase_started','config_cow_phase_completed','config_cow_awaiting_reboot',
                 'uboot_generation_installed','uboot_generation_activated','rl09_cow_target_healthy',
                 'rl09_cow_source_released','config_branch_reservations_ready'}
    expected_protected = {'selection','context','registry','head','nor_sector'}
    if candidate['generation'] == 5:
        expected_protected.add('lineage')
    if (any(type(result.get(key)) is not type(value) or result[key] != value for key,value in binding.items()) or
            not events.index(startup) < events.index(result) < events.index(boot) or
            any(row.get('event') in forbidden for row in events) or retained['slots'] != expected_manifests or
            not blockers or set(blockers) - {'installed_archive_quota','metadata_quota','record_quota','journal_quota'} or
            ('installed_archive_quota' in blockers and (type(capacity['entries']) is not int or
                 type(capacity['quota']) is not int or not 0 < capacity['entries'] == capacity['quota'])) or
            set(protected) != expected_protected or protected['nor_sector'] != nor_sha or
            any(type(value) is not str or len(value) != 64 or value == '0'*64 or
                any(ch not in '0123456789abcdef' for ch in value) for value in protected.values())):
        raise ValueError('successor quota evidence or protected state differs')
    if candidate['generation'] == 3:
        validate_factory_reclaim_preview(retained['factory_reclaim_preview'],signed)
    elif 'factory_reclaim_preview' in retained:
        raise ValueError('factory reclaim preview is specific to B3')
    if candidate['generation'] == 5:
        preview = retained['job5_rollover_preview']
        validate_job5_rollover_preview(preview,signed)
        if protected['lineage'] != preview['previous_sha256']:
            raise ValueError('B5 quota fork changed the active v2 predecessor')
    elif 'job5_rollover_preview' in retained:
        raise ValueError('rollover preview is specific to B5')
    return result


def stage_b8_transfer(package, payload):
    if (Path('/var/tmp') not in package.parents or package.resolve() != package or not package.is_dir() or
            any(path.is_symlink() for path in package.rglob('*'))):
        raise ValueError('private B8 transfer package required')
    manifest = package/'transfer-sha256.json'
    if not manifest.is_file() or not 0 < manifest.stat().st_size <= 16384:
        raise ValueError('B8 transfer manifest is missing or oversized')
    hashes = json.loads(manifest.read_text())
    files = {str(path.relative_to(package)):path for path in package.rglob('*') if path.is_file() and path != manifest}
    binaries = {'bin/require-ready','bin/sbk-edge-ota-transfer'}
    if (type(hashes) is not dict or set(files) != set(hashes) or not binaries.issubset(files) or
            not 0 < len(files)-len(binaries) <= 40 or
            any(not child.is_dir() and not child.is_file() for child in package.rglob('*')) or
            any('/' in name[4:] or not name.startswith('lib/') for name in files.keys()-binaries) or
            any(not 0 < path.stat().st_size <= 16*MIB or sha(path) != hashes[name] for name,path in files.items()) or
            any(not os.access(files[name],os.X_OK) for name in binaries)):
        raise ValueError('B8 transfer package differs from its pin')
    target = payload/'rl10-ingress-tools'
    shutil.copytree(package,target)
    if any(sha(target/name) != digest for name,digest in hashes.items()):
        raise ValueError('staged B8 transfer files changed')
    return sha(manifest)


def confirmed_cold_probe(source, output, *, fallback=False, successor_mode=None, staged_successor=None,
                         job5_quota_evidence=None, rl10_wan_cut=False, reporting=None, runtime_stall=False,
                         b8_transfer=None,b8_case='normal'):
    observe_successor = successor_mode is not None
    if runtime_stall and (not fallback or observe_successor or rl10_wan_cut or reporting is not None):
        raise ValueError('Runtime stall requires its own B1 fallback branch')
    if reporting is not None and (observe_successor or rl10_wan_cut):
        raise ValueError('OTA-T15 reporting requires an isolated B1 cold or fallback boot')
    cold_job5 = successor_mode == 'job5-cold'
    reader_v2 = successor_mode == 'job5-reader-v2'
    reserve_successor = successor_mode == 'successor-reserve'
    install_successor = successor_mode == 'successor-install'
    cancel_b8 = successor_mode == 'b8-cancel-successor'
    quota_successor = successor_mode == 'successor-quota'
    postclose_install = cancel_b8 and b8_case=='postclose-install'
    if (Path('/var/tmp') not in source.parents or not source.is_dir() or source.is_symlink()
            or source.resolve()!=source or output is None or output.parent!=source.parent
            or output.parent.resolve()!=output.parent or output.exists() or output.is_symlink()):
        raise ValueError('private source and fresh sibling output required for confirmed cold boot')
    report_name='confirmed-cold-report.json' if fallback else 'target-health-report.json'
    if not (source/report_name).is_file() or not (source/'install-report.json').is_file():
        raise ValueError('verified confirmed cold health required before fallback' if fallback else
                         'verified health and release required before confirmed cold boot')
    prior=json.loads((source/report_name).read_text())
    factory_reference=json.loads((source/'install-report.json').read_text())
    install_name = successor_install_report_name(source) if observe_successor else 'install-report.json'
    installed = (factory_reference if install_name == 'install-report.json' else
                 json.loads(cohort_artifact(source,install_name).read_text()))
    if (prior.get('fully_signed_updated_root_cohort') is not True or
            prior.get('cold_after_confirm_tested' if fallback else 'health_confirmation_tested') is not True or
            installed.get('execution_actor_package') is not None or
            installed.get('signed_install_tested') is not True or installed.get('activation_tested') is not True):
        raise ValueError('fully signed native health cohort required for confirmed cold boot')
    old_health=prior['health']
    old_release=prior['source_release']['root_result']
    inputs = successor_inputs(source,job5_cold=True) if cold_job5 else successor_inputs(source) if observe_successor else None
    confirm_job5 = install_successor and inputs['candidate']['generation'] == 5
    settings=json.loads((source/'settings.json').read_text())
    case_generations={'normal':(2,3),'old-reader':(2,),'crash':(2,),'quota':(4,),'postclose-install':(4,)}
    if cancel_b8 and (b8_transfer is None or inputs['candidate']['generation'] not in case_generations.get(b8_case,()) or
                      bool(settings.get('b8_legacy_fallback_fixture',False))!=(b8_case=='old-reader')):
        raise ValueError('B8 cancellation requires the specified signed predecessor and pinned transfer owner')
    negative_cohort = settings.get('job5_reader_v2_fixture',False)
    if reader_v2 and (negative_cohort is not True or inputs['candidate']['generation'] != 5):
        raise ValueError('B5 reader denial requires a signed A4 v2 test cohort')
    if negative_cohort and (confirm_job5 or cold_job5):
        raise ValueError('A4 reader v2 fixture cannot be used for positive B5')
    reader_fixture = job5_reader_v2_fixture(source) if reader_v2 else None
    if job5_quota_evidence is not None and not confirm_job5:
        raise ValueError('quota evidence is specific to the B5 install probe')
    job5_quota, job5_quota_sha = job5_quota_from_same_parent(source,job5_quota_evidence,inputs) if confirm_job5 else (None,None)
    successor_template = load_successor_policy_template(staged_successor, source, inputs) if staged_successor else None
    if reserve_successor or install_successor or cancel_b8:
        if successor_template is None:
            raise ValueError('successor reserve or install requires a staged candidate and a confirmed source')
        if inputs['candidate']['generation'] == 5 and reserve_successor:
            raise ValueError('job 5 requires the integrated install and rollover path')
    seed=factory_reference.get('pre_ota_services')
    if observe_successor:
        if installed.get('pre_ota_services') != seed:
            raise ValueError('successor must preserve the factory service witness')
        predecessor_data = predecessor_service_readback(prior,seed,inputs['predecessor'])
        if cold_job5:
            if predecessor_data is None:
                raise ValueError('B5 cold readback requires the verified pre-OTA witness')
            job5_service_witness = seed | {key:predecessor_data[key] for key in ('cursor','sequence')}
    elif seed is not None:
        preceding = prior.get('pre_ota_service_readback')
        if preceding is None:
            raise ValueError('earlier post-OTA service readback is required for cold or fallback')
        service_data_result([preceding],'rl09_cow_verified_pre_ota_services',boot=prior['target']['boot'],slot='B',expected=seed)
    if not observe_successor and (old_health['slot']!='B' or old_health['updater_receipt']['reason']!=12 or
            old_release['state']!='observed' or old_release['error']!=0 or old_release['broker_error']!=0 or
            old_release['registry_revision']!=5):
        raise ValueError('confirmed target and released source required for cold boot')
    prepared=json.loads((source/'inputs.json').read_text())
    disks=prepared['disks']
    if (not 4<=len(disks)<=8 or len({row['name'] for row in disks})!=len(disks) or
            not {'A','B','journal','payload'}.issubset({row['name'] for row in disks})):
        raise ValueError('bounded confirmed snapshot disk set required')
    paths=[Path(prepared['envstore'])]+[Path(row['file']) for row in disks]
    if (len({path.name for path in paths})!=len(paths) or
            any(path.parent!=source or path.is_symlink() or not path.is_file() for path in paths)):
        raise ValueError('confirmed snapshot requires regular sibling disk images')
    before={path.name:sha(path) for path in paths}
    if {row['name']:before[Path(row['file']).name] for row in disks if row['name'] in ('A','B')}!=installed['images_sha256']:
        raise ValueError('confirmed signed slot pair changed')
    if observe_successor and inputs['snapshot_sha256'] != {
            'A':before['active-A.ext4'], 'B':before['active-B.ext4'],
            'state':before['state.ext4'], 'nor':before['envstore.img']}:
        raise ValueError('successor snapshot changed after preflight')
    with Path(prepared['envstore']).open('rb') as stream:
        variables=decode_environment(stream.read(ENV_BYTES))
    if not observe_successor and (variables.get('BOOT_ORDER')!='B A' or int(variables.get('BOOT_B_LEFT','0'),16)!=3 or
            variables.get('SBK_HEALTH_BOOT','').replace('-','')!=old_health['boot'] or
            variables.get('SBK_HEALTH_OP')!=old_health['operation']):
        raise ValueError('confirmed native NOR preimage required; never rearm counters')
    payload_source=source/'payload-stage'
    if not payload_source.is_dir() or payload_source.is_symlink() or any(path.is_symlink() for path in payload_source.rglob('*')):
        raise ValueError('regular confirmed payload tree required')
    output.mkdir(mode=0o700)
    try:
        for path in paths:
            target=output/path.name
            subprocess.run(['cp','--reflink=auto','--sparse=always','--',path,target],check=True)
            if sha(target)!=before[path.name]: raise ValueError('confirmed snapshot copy changed')
        prepared['envstore']=str(output/Path(prepared['envstore']).name)
        for row in disks:
            filename=Path(row['file']).name
            row.update(file=str(output/filename),initial_sha256=before[filename])
        ignore = shutil.ignore_patterns('successor-reserve') if observe_successor else None
        shutil.copytree(payload_source,output/'payload-stage',ignore=ignore)
        for name in ('install-report.json','startup-report.json','settings.json','signed.json','cohort-lineage.json'):
            shutil.copyfile(source/name,output/name)
        prior_path = output/('prior-confirmed-cold-report.json' if fallback else 'prior-target-health-report.json')
        write(prior_path,prior,0o600)
        write(output/'snapshot-lineage.json',{'source':str(source),'sha256':before,
            'confirmed_source_boot':old_health['boot'],'restored_vm_snapshot':True,
            'signed_slots_nor_state_byte_identical_before_boot':True,'counter_rearmed':False,
            'power_cut_tested':False,'production_admission':False},0o600)
        payload=output/'payload-stage'
        if reporting is None:
            stage_helpers(payload, trial_fault=runtime_stall, b8_cancel=cancel_b8)
        else:
            stage_helpers(payload, reporting=reporting)
        if cold_job5:
            scenario = {'mode':'job5-cold','job':5,'predecessor':inputs['predecessor'],
                        'protected':{key:value for key,value in inputs['job5_protected_sha256'].items() if key != 'nor_sector'},
                        'pre_ota_services':{key:seed[key] for key in ('source_boot','witness_sha256','profile_sha256')} |
                            {'predecessor_cursor':predecessor_data['cursor'],'predecessor_sequence':predecessor_data['sequence']}}
        elif reader_v2:
            scenario = {'mode':'job5-reader-v2','job':5,'predecessor':inputs['predecessor'],
                        'reader_sha256':reader_fixture['elf_sha256']}
        elif observe_successor:
            scenario = {'mode':'successor-quota' if quota_successor else 'successor-source',
                        'job':inputs['candidate']['generation'],
                        'predecessor':inputs['predecessor']}
            if reserve_successor or install_successor or cancel_b8:
                root_payload = payload/'successor-reserve'
                root_payload.mkdir(mode=0o700)
                candidate = root_payload/'valid.raucb'
                shutil.copyfile(staged_successor/'valid.raucb', candidate)
                if sha(candidate) != inputs['candidate']['bundle_sha256']:
                    raise ValueError('successor payload bundle changed')
                candidate.chmod(0o400)
                write(root_payload/'policy-template.json', successor_template)
                scenario.update(mode=successor_mode, template_sha256=sha(root_payload/'policy-template.json'))
                if cancel_b8:
                    transfer_sha = stage_b8_transfer(b8_transfer,payload)
                    if b8_case!='normal':
                        scenario['b8_case']=b8_case
        else:
            scenario = {'mode':'fallback-health' if fallback else 'confirmed-cold-health','job':1}
            if seed is not None:
                scenario['pre_ota_services'] = {key:seed[key] for key in ('source_boot','witness_sha256','profile_sha256')}
            if runtime_stall:
                scenario['rl10_runtime_stall'] = True
        write(payload/'scenario.json',scenario)
        payload_image=output/'payload.ext4'
        if Path(next(row for row in disks if row['name']=='payload')['file'])!=payload_image:
            raise ValueError('fixed cold payload image name required')
        payload_image.unlink()
        image(output,'payload',payload,512*MIB,log_name='confirmed-cold-mkfs-payload.log')
        next(row for row in disks if row['name']=='payload')['initial_sha256']=sha(payload_image)
        write(output/'inputs.json',prepared,0o600)
        prepared.update(gateway_clock_model=settings.get('gateway_clock_model','wall'),gateway_boot=True,
            gateway_clock_sleep=settings.get('gateway_clock_sleep',False),candidate_reader_gate=True)
        host=Path(prepared['qemu']).parents[2]
        prepared['environment']=dict(os.environ,LD_LIBRARY_PATH=str(host/'usr/lib/x86_64-linux-gnu')+':'+str(host/'lib/x86_64-linux-gnu'))
        spec=importlib.util.spec_from_file_location('signed_runner',REPO/'tools/qemu/run-ota-signed-install-lab.py')
        runner=importlib.util.module_from_spec(spec);spec.loader.exec_module(runner)
        if reporting is not None:
            prepared.update(reporting_lab=reporting, reporting_mode='fallback' if fallback else 'recover')
        if fallback:
            if rl10_wan_cut:
                prepared['rl10_wan_fault'] = 'fallback'
            fallback_sequence(output,prepared,runner,prior,installed,variables,seed=seed,runtime_stall=runtime_stall)
            return
        # These LAB cases run cancellation and a second reserve/prepare in one boot.
        extend_host_watchdog = confirm_job5 or (cancel_b8 and b8_case in ('quota','postclose-install'))
        result=runner.exercise(output,prepared,cold=True,generation=True,job5_install=extend_host_watchdog)
        def unique(name):
            rows=[row for row in result['events'] if row.get('event')==name]
            if len(rows)!=1: raise ValueError('confirmed cold event cardinality '+name)
            return rows[0]
        startup=unique('rl09_cow_startup');boot=unique('rl09_cow_boot_complete')
        if observe_successor:
            predecessor = inputs['predecessor']
            signed = json.loads((output/'signed.json').read_text())
            expected_manifests = {}
            for slot, image_sha in installed['images_sha256'].items():
                matches = [row['manifest_sha256'] for row in signed.values()
                           if row['slot'] == slot and row['image_sha256'] == image_sha]
                if len(matches) != 1:
                    raise ValueError('one signed release per retained slot image required')
                expected_manifests['slot-'+slot.lower()] = matches[0]
            if (startup['boot'] != boot['boot'] or startup['slot'] != predecessor['slot'] or boot['slot'] != predecessor['slot'] or
                    startup['actual_boot_issuer'] is not True or boot['boot'].replace('-', '') == predecessor['boot'] or
                    startup['config_branch'] != predecessor['config_branch'] or
                    any(startup[key] != factory_reference[key] for key in ('identity_sha256','credential_sha256'))):
                raise ValueError('successor startup differs from actual signed source boot')
            images = {slot:sha(output/('active-'+slot+'.ext4')) for slot in ('A','B')}
            with Path(prepared['envstore']).open('rb') as stream:
                sector = stream.read(NOR_ERASE_BYTES)
                if len(sector) != NOR_ERASE_BYTES:
                    raise ValueError('successor NOR sector is incomplete')
                observed_nor = decode_environment(sector[:ENV_BYTES])
                stream.seek(ENV_BYTES)
                with (source/'envstore.img').open('rb') as original:
                    original.seek(ENV_BYTES)
                    while chunk := original.read(MIB):
                        if stream.read(len(chunk)) != chunk:
                            raise ValueError('successor source changed the NOR tail')
                    if stream.read(1):
                        raise ValueError('successor source changed the NOR size')
            counter = 'BOOT_'+predecessor['slot']+'_LEFT'
            expected_nor = variables | {counter:'2'}
            source_slot = predecessor['slot']
            selection = 'SBK_BOOT_SELECTION slot='+source_slot+' A='+expected_nor['BOOT_A_LEFT']+' B='+expected_nor['BOOT_B_LEFT']
            if result['selections'] != [selection]:
                raise ValueError('successor did not boot the confirmed source with a natural counter')
            if cold_job5:
                if images != installed['images_sha256'] or observed_nor != expected_nor:
                    raise ValueError('B5 cold readback changed signed slots or NOR beyond the boot counter')
                readback, preserved = job5_cold_result(result['events'],startup,boot,inputs,expected_manifests,
                    hashlib.sha256(sector).hexdigest(),prior,job5_service_witness)
                report = inputs | {'cold_readback':readback,'pre_ota_service_readback':preserved,
                    'signed_slots_unchanged':True,'nor_tail_unchanged':True,'counter_rearmed':False,
                    'cold_readback_tested':True,'production_admission':False}
                write(output/'job5-cold-report.json',report,0o600)
                print(json.dumps(report),flush=True)
                return
            if reader_v2:
                if images != installed['images_sha256'] or observed_nor != expected_nor:
                    raise ValueError('B5 reader denial changed signed slots or NOR beyond the boot counter')
                denied = job5_reader_v2_result(result['events'],startup,boot,inputs,expected_manifests,
                    hashlib.sha256(sector).hexdigest(),signed,reader_fixture)
                report = inputs | {'reader_fixture':reader_fixture,'reader_denial':denied,
                    'signed_slots_unchanged':True,'nor_tail_unchanged':True,'counter_rearmed':False}
                write(output/'job5-reader-v2-report.json',report,0o600)
                print(json.dumps(report),flush=True)
                return
            target_slot = inputs['candidate']['slot']
            if quota_successor:
                if images != installed['images_sha256'] or observed_nor != expected_nor:
                    raise ValueError('successor quota changed signed slots or NOR beyond the boot counter')
                quota = successor_quota_result(result['events'],startup,boot,inputs,expected_manifests,
                    hashlib.sha256(sector).hexdigest(),signed)
                report = inputs | {'quota':quota,'signed_slots_unchanged':True,'nor_tail_unchanged':True,'counter_rearmed':False}
                write(output/'successor-quota-report.json',report,0o600)
                print(json.dumps(report),flush=True)
                return
            source_report = unique('rl09_cow_successor_source')
            if (source_report['job'] != inputs['candidate']['generation'] or
                    source_report['predecessor_job'] != predecessor['job'] or
                    source_report['live_manager_catalog_verified'] is not True or source_report['install_authority'] is not False or
                    source_report['production_admission'] is not False or source_report['boot'] != boot['boot'] or
                    source_report['slot'] != source_slot or source_report['source']['branch_id'] != startup['config_branch']['branch_id'] or
                    source_report['source']['expected'] != startup['config_branch']['version'] or
                    source_report['retained']['slots'] != expected_manifests or
                    not result['events'].index(startup) < result['events'].index(source_report) < result['events'].index(boot)):
                raise ValueError('successor catalog report differs from actual signed source boot')
            if postclose_install:
                closed=unique('rl09_cow_b8_closed')
                replay=unique('rl09_cow_b8_replay')
                fifth=unique('rl09_cow_b8_fifth_activated')
                ev=result['events']
                if (inputs['candidate']['generation']!=4 or seed is None or closed['boot']!=boot['boot'] or
                        closed['slot']!='B' or closed['prepared_entries']!=4 or closed['remaining_entries']!=3 or
                        closed['effect_dispatches']!=0 or not all(closed[k] is True for k in
                        ('metadata_released','records_released','exact_branch_released','local_replay_denied')) or
                        replay['returncode']==0 or replay['metadata_denied'] is not True or
                        fifth['cancelled_job']!=closed['job'] or fifth['job']==closed['job'] or
                        fifth['exact_old_tombstone'] is not True or fifth['quota_guard_tested'] is not False or
                        fifth['production_admission'] is not False or
                        not ev.index(source_report)<ev.index(replay)<ev.index(closed)<ev.index(fifth)<ev.index(boot)):
                    raise ValueError('B8 postclose lifecycle, identity or evidence order differs')
                suffix=ev[ev.index(closed)+1:]
                if any(row.get('job')!=fifth['job'] for row in suffix if row.get('event') in
                       ('config_cow_phase_started','config_cow_phase_completed','rl09_cow_installed')):
                    raise ValueError('B8 postclose phase belongs to a different job')
                installation=successor_install_result(suffix,boot,inputs,successor_template['image_bytes'],
                    images,expected_nor,observed_nor,hashlib.sha256(sector).hexdigest())
                report=inputs | installation | dict(close=closed,replay=replay,fifth=fifth,
                    live_manager_catalog_verified=True,observed_source=source_report,source_slot_unchanged=True,
                    nor_tail_unchanged=True,counter_rearmed=False,prior_target_health_sha256=sha(prior_path),
                    pre_ota_services=seed,manager_quota_guard_tested=False,rollback_tested=False)
                write(output/'successor-install-report.json',report,0o600)
                print(json.dumps(report),flush=True)
                return
            if cancel_b8:
                if b8_case in ('crash','old-reader'):
                    event='rl09_cow_b8_crash_cut' if b8_case=='crash' else 'rl09_cow_b8_old_reader'
                    observed_case=unique(event)
                    if (images!=installed['images_sha256'] or observed_nor!=expected_nor or
                            observed_case['nor_sha256']!=hashlib.sha256(sector).hexdigest() or
                            observed_case['boot']!=boot['boot'] or observed_case['slot']!=source_slot or
                            observed_case['effect_dispatches']!=0 or any(row.get('event') in
                            ('rl09_cow_b8_closed','rl09_cow_b8_replay') for row in result['events']) or
                            not result['events'].index(source_report)<result['events'].index(observed_case)<result['events'].index(boot)):
                        raise ValueError('B8 negative or crash cut changed a signed slot or ran an effect')
                    report={'case':b8_case,'observation':observed_case,'signed_slots_unchanged':True,
                            'nor_tail_unchanged':True,'counter_rearmed':False,'transfer_manifest_sha256':transfer_sha}
                    if b8_case=='old-reader':
                        origin=successor_signed_origin(source,signed)
                        fixture=json.loads(cohort_artifact(origin,'b8-legacy-reader-fixture.json').read_text())
                        if (fixture['elf_sha256']!=signed['A0']['b8_readers']['root_sha256'] or
                                fixture['capability']!='absent' or observed_case['root_reader_pair_supports_b8'] is not False or
                                observed_case['manager_reader_pair_supports_b8'] is not True or
                                observed_case['quota_unchanged'] is not True):
                            raise ValueError('B8 old-reader refusal lacks the signed fallback fixture')
                        report['fixture']=fixture
                    write(output/('b8-'+b8_case+'-report.json'),report,0o600)
                    print(json.dumps(report),flush=True)
                    return
                closed = unique('rl09_cow_b8_closed')
                replay = unique('rl09_cow_b8_replay')
                if (images != installed['images_sha256'] or observed_nor != expected_nor or
                        closed['nor_sha256'] != hashlib.sha256(sector).hexdigest() or
                        closed['boot'] != boot['boot'] or closed['slot'] != source_slot or
                        closed['prepared_entries'] != closed['remaining_entries'] + 1 or closed['effect_dispatches'] != 0 or
                        any(closed[key] is not True for key in ('metadata_released','records_released','exact_branch_released','local_replay_denied')) or
                        replay['metadata_denied'] is not True or replay['returncode'] == 0 or
                        not result['events'].index(source_report) < result['events'].index(replay) < result['events'].index(closed) < result['events'].index(boot)):
                    raise ValueError('B8 close or replay differs from the signed boot and offline storage')
                report = {'closed':closed,'replay':replay,'source_slot':source_slot,'signed_slots_unchanged':True,
                          'nor_tail_unchanged':True,'counter_rearmed':False,'transfer_manifest_sha256':transfer_sha,
                          'production_admission':False}
                if b8_case=='quota':
                    quota=unique('rl09_cow_b8_quota')
                    if (quota['job']!=closed['job'] or quota['admitted_job']==closed['job'] or quota['boot']!=boot['boot'] or
                            quota['slot']!=source_slot or quota['full_entries']!=4 or quota['remaining_after_close']!=3 or
                            quota['before_admission_blocked'] is not True or quota['new_job_prepared'] is not True or
                            quota['nor_sha256']!=closed['nor_sha256'] or quota['effect_dispatches']!=0 or
                            not result['events'].index(closed)<result['events'].index(quota)<result['events'].index(boot)):
                        raise ValueError('B8 fifth admission differs from the completed cancellation')
                    report['quota']=quota
                write(output/'b8-cancel-report.json',report,0o600)
                print(json.dumps(report),flush=True)
                return
            if install_successor:
                if source_report['retained']['new_reservation_blockers']:
                    raise ValueError('successor install ran with unresolved Root blockers')
                if inputs['candidate']['generation'] == 3:
                    validate_factory_reclaim(source_report['retained'],signed)
                elif 'factory_reclaim' in source_report['retained']:
                    raise ValueError('unexpected factory archive retirement outside B3')
                if inputs['candidate']['generation'] == 5:
                    retained = source_report['retained']
                    validate_job5_rollover(retained,signed)
                    rollover = retained['job5_rollover']
                    negative = job5_quota['retained']
                    if (rollover['proposal'] != negative['job5_rollover_preview'] or
                            rollover['archive_counts_before'] != negative['archive_counts'] or
                            rollover['registry_revision_before'] != negative['registry_revision'] or
                            rollover['protected_before'] != job5_quota['protected_sha256']):
                        raise ValueError('B5 quota and rollover forks do not share the same measured source')
                elif 'job5_rollover' in source_report['retained']:
                    raise ValueError('unexpected rollover outside B5')
                if any(event['event'] == 'config_cow_phase_started' for event in result['events'][:result['events'].index(source_report)]):
                    raise ValueError('successor install preceded the same-boot Manager catalog')
                installation = successor_install_result(result['events'],boot,inputs,successor_template['image_bytes'],
                    images,expected_nor,observed_nor,hashlib.sha256(sector).hexdigest())
                report = inputs | installation | {'live_manager_catalog_verified':True,'observed_source':source_report,
                    'source_slot_unchanged':True,'nor_tail_unchanged':True,'counter_rearmed':False,
                    'prior_target_health_sha256':sha(prior_path)}
                if seed is not None:
                    report['pre_ota_services'] = seed
                if job5_quota_sha is not None:
                    report['job5_quota_report_sha256'] = job5_quota_sha
                write(output/'successor-install-report.json', report, 0o600)
                print(json.dumps(report),flush=True)
                return
            if observed_nor != expected_nor or images != installed['images_sha256']:
                raise ValueError('successor source changed signed slots or NOR beyond the natural boot counter')
            report = inputs | {'live_manager_catalog_verified':True, 'observed_source':source_report,
                               'signed_slots_unchanged':True, 'counter_rearmed':False,
                               'requires_fresh_source_for_install':True}
            if reserve_successor:
                reserved = unique('rl09_cow_successor_reserved')
                root = reserved['result']
                if (reserved['boot'] != boot['boot'] or reserved['slot'] != source_slot or
                        source_report['retained']['new_reservation_blockers'] or
                        reserved['registry_unchanged'] is not True or reserved['production_admission'] is not False or
                        root['job'] != reserved['job'] or root['generation'] != inputs['candidate']['generation'] or
                        root['source_slot'] != 'slot-'+source_slot.lower() or root['target_slot'] != 'slot-'+target_slot.lower() or
                        any(row.get('event') in ('config_cow_awaiting_reboot','rl09_cow_installed',
                                                'uboot_generation_installed','uboot_generation_activated')
                            for row in result['events'])):
                    raise ValueError('successor reservation evidence or effect boundary differs')
                report['reservation'] = reserved
            elif not source_report['retained']['new_reservation_blockers']:
                plan = successor_branch_plan(source_report['source'], predecessor, inputs['candidate'])
                report['branch_plan_preview'] = {'canonical':plan, 'sha256':hashlib.sha256(plan.encode()).hexdigest()}
                if successor_template is not None:
                    report['install_policy_preview'] = bind_successor_install_policy(successor_template, plan)
            write(output/('successor-reserve-report.json' if reserve_successor else 'successor-source-report.json'), report, 0o600)
            print(json.dumps(report),flush=True)
            return
        target=unique('rl09_cow_confirmed_cold_boot');health=unique('rl09_cow_target_healthy')
        release=unique('rl09_cow_source_released');credentials=unique('rl09_cow_cold_credentials')
        probe=unique('uboot_env_tools')
        readonly=unique('uboot_rauc_readonly')
        previous_window=rolling_health_summary(old_health.get('health_window'),slot='B',boot=old_health['boot'])
        current_window=rolling_health_summary(health.get('health_window'),slot='B',boot=boot['boot'].replace('-',''),
            previous=previous_window)
        if (probe.get('wrote') is not False or probe.get('counter_write') is not False or
                readonly['status']['boot_primary']!='rootfs.1' or readonly.get('mark_denied') is not True or
                readonly.get('environment_unchanged') is not True or readonly.get('credentials_verified') is not True or
                boot['slot']!='B' or boot['boot']!=startup['boot'] or boot['boot']!=target['boot'] or
                boot['boot'].replace('-','')!=health['boot'] or health['boot']==old_health['boot'] or
                health['operation']==old_health['operation'] or health['generation']!=1):
            raise ValueError('fresh confirmed cold health binding required')
        if (startup['config_branch']!=prior['target']['config_branch'] or
                any(startup[key]!=installed[key] for key in ('identity_sha256','credential_sha256')) or
                {row['name']:sha(Path(row['file'])) for row in disks if row['name'] in ('A','B')}!=installed['images_sha256']):
            raise ValueError('confirmed cold changed target branch, signed slots or factory identity')
        if (release['root_result']!=old_release or credentials.get('unchanged') is not True or
                credentials.get('values_exported') is not False or not release['identity_preserved'] or not release['credential_preserved']):
            raise ValueError('confirmed cold must preserve source release and service credentials')
        report={'target':target,'health':health,'health_window':current_window,'source_release':release,'credentials':credentials,
            'readonly_primary':'rootfs.1','readonly_mark_denied':True,
            'cold_after_confirm_tested':True,'signed_slots_unchanged':True,'factory_identity_preserved':True,
            'release_record_revision_unchanged':True,'prior_boot':old_health['boot'],'prior_operation':old_health['operation'],
            'fully_signed_updated_root_cohort':True,'counter_rearmed':False,'rollback_tested':False,
            'pre_ota_persistent_stores_preservation_tested':False,'five_jobs_tested':False,
            'physical_timing_verified':False,'board_tested':False,'production_admission':False}
        preserved = service_data_result(result['events'],'rl09_cow_verified_pre_ota_services',boot=boot['boot'],slot='B',
                                        expected=seed if seed is not None else False)
        if preserved is not None:
            report['pre_ota_service_readback'] = preserved
            report['pre_ota_persistent_stores_preservation_tested'] = True
        write(output/'confirmed-cold-report.json',report,0o600)
        print(json.dumps(report),flush=True)
    finally:
        if before!={path.name:sha(path) for path in paths}: raise ValueError('confirmed source snapshot changed')


def nor_tail_sha(path):
    with Path(path).open('rb') as stream:
        stream.seek(ENV_BYTES)
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def validate_runtime_stall(fault, sector, expected):
    if (type(fault.get('runtime_pid')) is not int or fault['runtime_pid'] <= 1 or
            fault.get('runtime_health') != 'unavailable' or fault.get('runtime_stopped') is not True or
            fault.get('trial_candidate') is not False or fault.get('candidate_before_fault') is not True or
            fault.get('production_admission') is not False or
            fault.get('sector_sha256') != hashlib.sha256(sector).hexdigest() or
            (fault.get('a_left'), fault.get('b_left')) != (int(expected['BOOT_A_LEFT'], 16), int(expected['BOOT_B_LEFT'], 16))):
        raise ValueError('stalled Runtime and offline NOR evidence must match')


def fallback_sequence(output, prepared, runner, prior, installed, original, *, seed=None, runtime_stall=False):
    """Four cold VM processes; the bootloader alone consumes the failed attempts."""
    if int(original.get('BOOT_A_LEFT','0'),16)!=2:
        raise ValueError('source counter preimage required for bounded COW fallback')
    boots=[]
    faults=[]
    protected_tail = nor_tail_sha(prepared['envstore']) if runtime_stall else None
    for index in range(4):
        result=runner.exercise(output,prepared,cold=True,cold_index=index+2,generation=True)
        events=result['events']
        def unique(name):
            rows=[row for row in events if row.get('event')==name]
            if len(rows)!=1: raise ValueError('COW fallback event cardinality '+name)
            return rows[0]
        native=unique('uboot_native_source')
        boot=native['boot']
        if boot in boots or boot==prior['health']['boot']:
            raise ValueError('each fallback VM must have a new actual boot')
        boots.append(boot)
        probe=unique('uboot_env_tools')
        readonly=unique('uboot_rauc_readonly')
        slot='B' if index<3 else 'A'
        if (probe.get('wrote') is not False or probe.get('counter_write') is not False or
                readonly['status']['boot_primary']!=('rootfs.1' if index<2 else 'rootfs.0') or
                readonly.get('mark_denied') is not True or readonly.get('environment_unchanged') is not True or
                readonly.get('credentials_verified') is not True):
            raise ValueError('fallback boot smoke must remain readonly')
        with Path(prepared['envstore']).open('rb') as stream:
            sector=stream.read(NOR_ERASE_BYTES)
        environment=decode_environment(sector[:ENV_BYTES])
        if runtime_stall and nor_tail_sha(prepared['envstore']) != protected_tail:
            raise ValueError('Runtime stall fallback changed protected NOR bytes')
        expected=dict(original,BOOT_B_LEFT=str(max(0,2-index)))
        if index<3:
            fault=unique('rl10_cow_runtime_stall' if runtime_stall else 'rl09_cow_fault_boot')
            forbidden={'rl09_cow_target_healthy','rl09_cow_verified_pre_ota_services', 'uboot_scoped_confirmation',
                       'rl09_cow_fallback_healthy','uboot_generation_health_source','update_status','rl09_cow_source_released'}
            if runtime_stall:
                startup=unique('rl09_cow_startup')
                complete=unique('rl09_cow_boot_complete')
                if any(row['slot']!='B' or row['boot'].replace('-','')!=boot for row in (startup,complete)):
                    raise ValueError('Runtime stall needs the actual B startup and shutdown')
                validate_runtime_stall(fault,sector,expected)
            else:
                forbidden.update(('rl09_cow_startup', 'rl09_cow_boot_complete'))
            if (any(row.get('event') in forbidden for row in events) or
                    fault['boot'].replace('-','')!=boot or fault['slot']!='B' or fault['attempt']!=index+1 or
                    fault.get('native_health_started') is not False or fault.get('effect_dispatches')!=0 or
                    result['selections']!=['SBK_BOOT_SELECTION slot=B A=2 B='+str(2-index)] or
                    environment!=expected):
                raise ValueError('fault must precede services and consume only its B boot attempt')
            faults.append(fault)
            write(output/('fallback-fault-'+str(index+1)+'.json'),result,0o600)
        else:
            startup=unique('rl09_cow_startup');selected=unique('rl09_cow_fallback_boot')
            complete=unique('rl09_cow_boot_complete');health=unique('rl09_cow_fallback_healthy')
            release=unique('rl09_cow_source_released');credentials=unique('rl09_cow_fallback_credentials')
            previous_window=rolling_health_summary(prior['health'].get('health_window'),slot='B',boot=prior['health']['boot'])
            current_window=rolling_health_summary(health.get('health_window'),slot='A',
                boot=complete['boot'].replace('-',''),previous=previous_window)
            expected.update(BOOT_ORDER='A B',BOOT_A_LEFT='3',SBK_HEALTH_BOOT=complete['boot'],
                            SBK_HEALTH_OP=health['operation'])
            if (result['selections']!=['SBK_BOOT_SELECTION slot=A A=1 B=0'] or environment!=expected or
                    startup['slot']!='A' or complete['slot']!='A' or selected['slot']!='A' or
                    startup['boot']!=complete['boot'] or selected['boot']!=complete['boot'] or
                    health['boot']!=boot or health['boot']!=complete['boot'].replace('-','') or
                    health['operation']==prior['health']['operation'] or health['generation']!=1 or
                    health['root_result'].get('effect_dispatches')!=1 or
                    health['updater_receipt']['reason']!=12 or
                    health['root_result']['updater_pid']!=health['updater_receipt']['owner_updater_pid'] or
                    release['root_result']!=prior['source_release']['root_result'] or
                    credentials.get('unchanged') is not True or credentials.get('values_exported') is not False or
                    any(startup[key]!=installed[key] for key in ('identity_sha256','credential_sha256'))):
                raise ValueError('source A requires fresh native health and the original release identity')
            if runtime_stall:
                root_result = health['root_result']
                if root_result['deadline_ms'] - root_result['issued_ms'] != 1000:
                    raise ValueError('Runtime stall fallback changed the one-second Root deadline')
            write(output/'fallback-source-boot.json',result,0o600)
            preserved = service_data_result(events,'rl09_cow_verified_pre_ota_services',boot=complete['boot'],slot='A',
                                            expected=seed if seed is not None else False)
        if {row['name']:sha(Path(row['file'])) for row in prepared['disks'] if row['name'] in ('A','B')}!=installed['images_sha256']:
            raise ValueError('fallback changed a signed slot image')
    report={'faults':faults,'target':selected,'health':health,'health_window':current_window,
        'source_release':release,'credentials':credentials,
        'boots':boots,'three_failed_startups_tested':not runtime_stall,'source_fallback_health_tested':True,
        'fully_signed_updated_root_cohort':True,'signed_slots_unchanged':True,'counter_rearmed':False,
        'release_record_revision_unchanged':True,'offline_durable_readback_verified':False,
        'pre_ota_persistent_stores_preservation_tested':False,'five_jobs_tested':False,
        'physical_timing_verified':False,'board_tested':False,'production_admission':False}
    if runtime_stall:
        report.update(three_runtime_stalls_tested=True, protected_nor_tail_sha256=protected_tail, root_deadline_ms=1000)
    if preserved is not None:
        report['pre_ota_service_readback'] = preserved
        report['pre_ota_persistent_stores_preservation_tested'] = True
    write(output/'fallback-report.json',report,0o600)
    print(json.dumps(report),flush=True)


def b8_rollback_observation(result, slot, selection, readers, earlier):
    def unique(name):
        rows=[row for row in result['events'] if row.get('event')==name]
        if len(rows)!=1:
            raise ValueError('B8 rollback observation '+name)
        return rows[0]
    startup=unique('rl09_cow_startup')
    complete=unique('rl09_cow_boot_complete')
    native=unique('uboot_native_source')
    environment=unique('uboot_env_tools')
    index_sha=startup.get('b8_index_sha256')
    if (result['selections'] != [selection] or startup['slot'] != slot or complete['slot'] != slot or
            native['slot'] != slot or startup['boot'] != complete['boot'] or
            native['boot'] != startup['boot'].replace('-','') or
            startup.get('manager_uid') != 21001 or startup.get('manager_capabilities') != 0 or
            startup.get('actual_boot_issuer') is not True or
            environment.get('wrote') is not False or environment.get('counter_write') is not False or
            startup['boot'] in {prior['boot'] for prior in earlier} or startup.get('b8_readers') != readers or
            not isinstance(index_sha,str) or len(index_sha)!=64 or any(ch not in '0123456789abcdef' for ch in index_sha) or
            (earlier and index_sha != earlier[0]['index_sha256']) or
            any(row.get('event') in ('uboot_generation_health_source','uboot_scoped_confirmation',
                'rl09_cow_source_released','update_status') for row in result['events'])):
        raise ValueError('B8 same pinned index and readers through rollback')
    return {'slot':slot,'boot':startup['boot'],'readers':readers,'index_sha256':index_sha,'selection':selection}


def b8_reader_rollback_probe(source, output, *, recover_crash=False):
    if (Path('/var/tmp') not in source.parents or source.resolve(strict=True) != source or not source.is_dir() or
            output.parent != source.parent or output.exists() or output.is_symlink()):
        raise ValueError('B8 rollback requires a fresh sibling of a stopped signed install')
    settings=json.loads(cohort_artifact(source,'settings.json').read_bytes())
    installed=json.loads(cohort_artifact(source,'install-report.json').read_bytes())
    signed=json.loads(cohort_artifact(source,'signed.json').read_bytes())
    close_path=source/'b8-cancel-report.json'
    checkpoint=json.loads(cohort_artifact(source,close_path.name).read_bytes()) if close_path.exists() else None
    closed=checkpoint['closed'] if checkpoint is not None else None
    interrupted=json.loads(cohort_artifact(source,'b8-crash-report.json').read_bytes()) if recover_crash else None
    if interrupted is not None and (closed is not None or interrupted.get('case')!='crash' or
            interrupted.get('signed_slots_unchanged') is not True or interrupted.get('nor_tail_unchanged') is not True or
            interrupted.get('counter_rearmed') is not False):
        raise ValueError('B8 recovery requires an exact stopped crash-cut snapshot')
    if (settings.get('b8_abandonment') is not True or installed.get('job') != 'b'*32 or
            installed.get('signed_install_tested') is not True or installed.get('activation_tested') is not True or
            installed.get('execution_actor_package') is not None):
        raise ValueError('B8 rollback requires native signed B1 activation')
    prepared=json.loads(cohort_artifact(source,'inputs.json').read_bytes())
    disks={row['name']:row for row in prepared['disks']}
    if len(disks) != len(prepared['disks']) or set(disks) != {'boot','A','B','journal','payload'}:
        raise ValueError('B8 rollback disk layout')
    paths=[Path(row['file']) for row in prepared['disks']] + [Path(prepared['envstore'])]
    if len({path.name for path in paths}) != len(paths) or any(path.parent != source or
            cohort_artifact(source,path.name) != path for path in paths):
        raise ValueError('B8 rollback disk identity')
    snapshot={path.name:sha(path) for path in paths}
    releases={'A':signed['A0'],'B':signed['B1']}
    if {slot:snapshot[Path(disks[slot]['file']).name] for slot in releases} != installed['images_sha256'] or any(
            installed['images_sha256'][slot] != release['image_sha256'] for slot,release in releases.items()):
        raise ValueError('B8 rollback signed slot preimage')
    payload_source=source/'payload-stage'
    if payload_source.resolve(strict=True) != payload_source or any(path.is_symlink() for path in payload_source.rglob('*')):
        raise ValueError('B8 rollback payload tree')
    output.mkdir(mode=0o700)
    for path in paths:
        target=output/path.name
        subprocess.run(['cp','--reflink=auto','--sparse=always','--',path,target],check=True,timeout=60)
        if sha(target) != snapshot[path.name]:
            raise ValueError('B8 fork differs from stopped parent')
    for row in prepared['disks']:
        row['file']=str(output/Path(row['file']).name)
    nor=output/Path(prepared['envstore']).name
    prepared['envstore']=str(nor)
    def environment():
        with nor.open('rb') as stream:
            return decode_environment(stream.read(ENV_BYTES))
    original=environment()
    count=int(original.get('BOOT_B_LEFT','0'),16)
    if original.get('BOOT_ORDER') != 'B A' or not 1<=count<=3 or not 2<=int(original.get('BOOT_A_LEFT','0'),16)<=3:
        raise ValueError('B8 rollback requires unrearmed target trials')
    if closed is not None:
        with nor.open('rb') as stream:
            sector=stream.read(NOR_ERASE_BYTES)
        if (checkpoint['source_slot'] != 'B' or checkpoint['signed_slots_unchanged'] is not True or
                checkpoint['nor_tail_unchanged'] is not True or checkpoint['counter_rearmed'] is not False or
                closed['local_replay_denied'] is not True or closed['effect_dispatches'] != 0 or
                len(sector) != NOR_ERASE_BYTES or closed['nor_sha256'] != hashlib.sha256(sector).hexdigest()):
            raise ValueError('B8 rollback requires an exact completed cancellation checkpoint')
    if interrupted is not None:
        with nor.open('rb') as stream:
            crash_sector=stream.read(NOR_ERASE_BYTES)
        cut=interrupted['observation']
        if (count!=2 or cut.get('slot')!='B' or cut.get('effect_dispatches')!=0 or
                len(crash_sector)!=NOR_ERASE_BYTES or cut.get('nor_sha256')!=hashlib.sha256(crash_sector).hexdigest()):
            raise ValueError('B8 recovery does not match the stopped process crash and NOR')
    protected_tail=nor_tail_sha(nor)
    payload=output/'payload-stage'
    shutil.copytree(payload_source,payload)
    stage_helpers(payload,b8_cancel=recover_crash)
    scenario={'mode':'b8-reader-rollback','job':1}
    if closed is not None:
        scenario['cancelled']={key:closed[key] for key in ('tombstone_sha256','registry_sha256')}
    if interrupted is not None:
        scenario={'mode':'b8-crash-recover','crash':{key:cut[key] for key in
            ('job','operation','slot','boot','index_sha256','registry_sha256')}}
    write(payload/'scenario.json',scenario)
    payload_image=Path(disks['payload']['file'])
    if payload_image != output/'payload.ext4':
        raise ValueError('B8 rollback payload name')
    payload_image.unlink()
    image(output,'payload',payload,512*MIB,log_name='b8-rollback-mkfs-payload.log')
    host=Path(prepared['qemu']).parents[2]
    prepared.update(gateway_boot=True,gateway_clock_model=settings.get('gateway_clock_model','wall'),
        gateway_clock_sleep=settings.get('gateway_clock_sleep',False),environment=dict(os.environ,
        LD_LIBRARY_PATH=str(host/'usr/lib/x86_64-linux-gnu')+':'+str(host/'lib/x86_64-linux-gnu')))
    runner=runpy.run_path(str(REPO/'tools/qemu/run-ota-signed-install-lab.py'))
    boots=[]
    expected=dict(original)
    # Stop once the source boots. In this read-only scenario no health owner
    # confirms it, so another cold boot would consume its remaining attempt.
    for index,slot in enumerate(['B'] if recover_crash else ['B']*count+['A'],2):
        result=runner['exercise'](output,prepared,cold=True,cold_index=index,generation=True)
        counter='BOOT_'+slot+'_LEFT'
        expected[counter]=str(int(expected[counter],16)-1)
        selection=f"SBK_BOOT_SELECTION slot={slot} A={expected['BOOT_A_LEFT']} B={expected['BOOT_B_LEFT']}"
        if environment() != expected or nor_tail_sha(nor) != protected_tail:
            raise ValueError('B8 rollback changed more than the selected boot counter')
        observed=b8_rollback_observation(result,slot,selection,releases[slot]['b8_readers'],boots)
        if closed is not None and observed['index_sha256'] != closed['tombstone_sha256']:
            raise ValueError('cancelled B8 job changed across the signed readers')
        if interrupted is not None:
            events=result['events']
            rows=[row for row in events if row.get('event')=='rl09_cow_b8_crash_recovered']
            startup=next(row for row in events if row['event']=='rl09_cow_startup')
            with nor.open('rb') as stream:
                final_sector=stream.read(NOR_ERASE_BYTES)
            if (len(rows)!=1 or observed['index_sha256']!=rows[0]['index_sha256'] or
                    rows[0]['interrupted_index_sha256']!=cut['index_sha256'] or
                    rows[0]['interrupted_registry_sha256']!=cut['registry_sha256'] or
                    rows[0]['operation']!=cut['operation'] or rows[0]['job']!=cut['job'] or
                    rows[0]['slot']!=slot or rows[0]['boot']!=observed['boot'] or events.index(rows[0])>=events.index(startup) or
                    rows[0]['effect_dispatches']!=0 or rows[0]['nor_sha256']!=hashlib.sha256(final_sector).hexdigest()):
                raise ValueError('B8 recovery differs from the original crash-cut scope')
        boots.append(observed)
    if (any(sha(path)!=snapshot[path.name] for path in paths) or
            any(sha(Path(disks[slot]['file']))!=release['image_sha256'] for slot,release in releases.items())):
        raise ValueError('B8 rollback changed a signed raw slot or parent')
    if interrupted is not None:
        report={'cut':cut,'recovery':rows[0],'boots':boots,'parent_sha256':snapshot,
                'protected_nor_tail_sha256':protected_tail,'counter_rearmed':False,
                'signed_slots_unchanged':True,'production_admission':False}
        write(output/'b8-crash-recovery-report.json',report,0o600)
        print(json.dumps(report),flush=True)
        return
    report={'boots':boots,'parent_sha256':snapshot,'protected_nor_tail_sha256':protected_tail,
            'reader_rollback_verified':True,'post_confirmation_cold_reopen_tested':False,'cancelled_job_replay_tested':False,
            'deadline_changed':False,'production_admission':False}
    if closed is not None:
        report.update(cancelled_job_tombstone_preserved=True, cancellation_registry_preserved=True,
                      cancelled_job_replay_before_rollback_verified=True)
    write(output/'b8-reader-rollback-report.json',report,0o600)
    print(json.dumps(report),flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument('--settings', type=Path)
    modes.add_argument('--startup-probe', type=Path)
    modes.add_argument('--install-probe', type=Path)
    modes.add_argument('--b8-reader-rollback', type=Path)
    modes.add_argument('--b8-crash-resume',type=Path)
    parser.add_argument('--b8-rollback-output', type=Path)
    parser.add_argument('--rl10-stage', type=Path)
    parser.add_argument('--rl10-wan-cut', action='store_true')
    modes.add_argument('--target-health-probe', type=Path)
    modes.add_argument('--successor-target-health-probe', type=Path)
    modes.add_argument('--successor-inputs', type=Path)
    modes.add_argument('--successor-source-probe', type=Path)
    modes.add_argument('--successor-reserve-probe', type=Path)
    modes.add_argument('--successor-install-probe', type=Path)
    modes.add_argument('--b8-cancel-probe', type=Path)
    parser.add_argument('--b8-transfer-package', type=Path)
    parser.add_argument('--b8-case',choices=('normal','old-reader','crash','quota','postclose-install'))
    modes.add_argument('--successor-quota-probe', type=Path)
    modes.add_argument('--job5-cold-probe', type=Path)
    modes.add_argument('--job5-reader-v2-probe', type=Path)
    modes.add_argument('--stage-successor-inputs', type=Path)
    parser.add_argument('--successor-output', type=Path)
    parser.add_argument('--successor-staged-inputs', type=Path)
    parser.add_argument('--job5-quota-evidence', type=Path)
    modes.add_argument('--confirmed-cold-probe', type=Path)
    parser.add_argument('--cold-output', type=Path)
    modes.add_argument('--fallback-probe', type=Path)
    parser.add_argument('--fallback-output', type=Path)
    parser.add_argument('--rl10-runtime-stall', action='store_true')
    modes.add_argument('--retry-prewrite-probe', '--retry-reserve-probe', dest='retry_prewrite_probe', type=Path)
    args = parser.parse_args()
    if args.rl10_stage and not args.install_probe:
        parser.error('--rl10-stage requires --install-probe')
    if bool(args.b8_reader_rollback or args.b8_crash_resume) != bool(args.b8_rollback_output):
        parser.error('B8 reader rollback requires a stopped source and fresh output')
    if bool(args.b8_cancel_probe) != bool(args.b8_transfer_package):
        parser.error('B8 cancellation requires a pinned transfer package')
    if args.b8_case and not args.b8_cancel_probe:
        parser.error('B8 case requires a cancellation probe')
    if args.rl10_wan_cut and not (args.target_health_probe or args.fallback_probe):
        parser.error('--rl10-wan-cut requires B1 target health or fallback')
    if args.cold_output and not args.confirmed_cold_probe:
        raise ValueError('cold output requires confirmed cold probe')
    if args.fallback_output and not args.fallback_probe:
        raise ValueError('fallback output requires fallback probe')
    if args.rl10_runtime_stall and (not args.fallback_probe or args.rl10_wan_cut):
        parser.error('--rl10-runtime-stall requires an isolated B1 fallback probe')
    successor_probes = {'successor-source':args.successor_source_probe, 'successor-reserve':args.successor_reserve_probe,
                        'successor-install':args.successor_install_probe, 'successor-quota':args.successor_quota_probe,
                        'b8-cancel-successor':args.b8_cancel_probe,
                        'job5-cold':args.job5_cold_probe, 'job5-reader-v2':args.job5_reader_v2_probe}
    if args.successor_output and not (any(successor_probes.values()) or args.stage_successor_inputs):
        raise ValueError('successor output requires a successor probe or staging')
    if args.successor_staged_inputs and not (args.successor_source_probe or args.successor_reserve_probe or args.successor_install_probe or args.b8_cancel_probe):
        raise ValueError('staged inputs require a source, reserve, install or B8 cancellation probe')
    if args.job5_quota_evidence and not args.successor_install_probe:
        raise ValueError('job 5 quota evidence requires a successor install probe')
    os.umask(0o077)
    if args.settings:
        build(json.loads(args.settings.read_text()))
        return
    if args.install_probe:
        install_probe(args.install_probe.resolve(), rl10_stage=args.rl10_stage)
        return
    if args.b8_reader_rollback or args.b8_crash_resume:
        b8_reader_rollback_probe((args.b8_reader_rollback or args.b8_crash_resume).absolute(),
                                 args.b8_rollback_output.absolute(),recover_crash=args.b8_crash_resume is not None)
        return
    if args.target_health_probe or args.successor_target_health_probe:
        target_health_probe((args.target_health_probe or args.successor_target_health_probe).resolve(),
                            successor=args.successor_target_health_probe is not None, rl10_wan_cut=args.rl10_wan_cut)
        return
    if args.successor_inputs:
        print(json.dumps(successor_inputs(args.successor_inputs.absolute()), sort_keys=True), flush=True)
        return
    if args.stage_successor_inputs:
        report = stage_successor_inputs(args.stage_successor_inputs.absolute(),
                                       args.successor_output.absolute() if args.successor_output else None)
        print(json.dumps(report, sort_keys=True), flush=True)
        return
    for mode, source in successor_probes.items():
        if source:
            confirmed_cold_probe(source.absolute(),args.successor_output.absolute() if args.successor_output else None,
                successor_mode=mode,staged_successor=args.successor_staged_inputs.absolute() if args.successor_staged_inputs else None,
                job5_quota_evidence=args.job5_quota_evidence.absolute() if args.job5_quota_evidence else None,
                b8_transfer=args.b8_transfer_package.absolute() if args.b8_transfer_package else None,
                b8_case=args.b8_case or 'normal')
            return
    if args.confirmed_cold_probe:
        confirmed_cold_probe(args.confirmed_cold_probe.absolute(),args.cold_output.absolute() if args.cold_output else None)
        return
    if args.fallback_probe:
        confirmed_cold_probe(args.fallback_probe.absolute(),
            args.fallback_output.absolute() if args.fallback_output else None,fallback=True,
            rl10_wan_cut=args.rl10_wan_cut,runtime_stall=args.rl10_runtime_stall)
        return
    if args.retry_prewrite_probe:
        install_probe(args.retry_prewrite_probe.resolve(), retry_reserve=True)
        return
    output = args.startup_probe.resolve()
    if Path('/var/tmp') not in output.parents or not output.is_dir():
        raise ValueError('existing private RL09 output required')
    prepared = json.loads((output/'inputs.json').read_text())
    settings = json.loads((output/'settings.json').read_text())
    clock_model = settings.get('gateway_clock_model', 'wall')
    if clock_model not in ('wall', 'instruction'):
        raise ValueError('RL09 QEMU clock model')
    prepared['gateway_clock_model'] = clock_model
    prepared['gateway_clock_sleep'] = settings.get('gateway_clock_sleep', False)
    host = Path(prepared['qemu']).parents[2]
    prepared['environment'] = dict(os.environ, LD_LIBRARY_PATH=str(host/'usr/lib/x86_64-linux-gnu')+':'+str(host/'lib/x86_64-linux-gnu'))
    first = exercise(output, prepared, True)
    marker = first[0]['env_tools']['marker']
    verify_environment(Path(prepared['envstore']), 2, marker, None)
    cold = exercise(output, prepared, False)
    verify_environment(Path(prepared['envstore']), 1, marker, None)
    observations = []
    for name in ('trial-serial.log', 'restart-serial.log'):
        for line in (output/name).read_text().splitlines():
            if line.startswith('{"event":"rl09_cow_startup"'):
                observations.append(json.loads(line))
    boots = first+cold
    if len(observations) != 3 or [row['slot'] for row in observations] != ['B','A','A']:
        raise ValueError('three COW Manager startups required')
    if [row['boot'] for row in observations] != [row['boot'] for row in boots]:
        raise ValueError('COW startup boot binding')
    for row in observations:
        if not row['actual_boot_issuer'] or row['manager_uid'] != 21001 or row['manager_capabilities'] != 0 or row['revision'] != 1:
            raise ValueError('COW Manager handoff')
    if len({row['identity_sha256'] for row in observations}) != 1 or len({row['credential_sha256'] for row in observations}) != 1:
        raise ValueError('COW factory identity changed')
    abandonment = settings.get('b8_abandonment', False)
    if abandonment:
        signed = json.loads((output/'signed.json').read_bytes())
        for row in observations:
            if (row.get('b8_readers') != signed[row['slot']+'0']['b8_readers'] or
                    row.get('b8_index_sha256') is not None or 'b8_index_sha256' not in row):
                raise ValueError('B8 startup escaped the signed reader pair or initial fence')
    for row in prepared['disks']:
        if row['name'] != 'journal' and sha(Path(row['file'])) != row['initial_sha256']:
            raise ValueError('COW startup changed a signed slot or payload')
    report = {'memory_mib':256, 'ethernet_count':2, 'gateway_clock_model':clock_model,
        'gateway_clock_sleep':prepared['gateway_clock_sleep'],
        'physical_timing_verified':False, 'boots':observations,
        'signed_manager_bootstrap_verified':True, 'role_neutral_reference_bootstrap_verified':True,
        'factory_identity_preserved':True, 'trial_fallback_verified':True, 'cold_reopen_verified':True,
        'signed_slots_unchanged':True, 'signed_install_tested':False, 'health_confirmation_tested':False,
        'board_tested':False, 'production_admission':False}
    if abandonment:
        report['signed_b8_reader_startup_verified'] = True
    write(output/'startup-report.json', report, 0o600)
    print(json.dumps(report), flush=True)


if __name__ == '__main__':
    main()
