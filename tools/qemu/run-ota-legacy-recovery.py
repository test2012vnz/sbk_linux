#!/usr/bin/env python3
"""Execute frozen v5 Owner on two independent file-only recovery scenarios."""
import argparse
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import subprocess
import sys
import time
import uuid
import zipfile

from ota_legacy_recovery import build_initramfs, legacy_boot_script, integration_closure, require, INITRD_LEAF
from ota_probe_package import arm64
from ota_uboot_lab import create_erased_flash, sha, uimage_script
from ota_generation_fallback import DiskAudit, actual_sector, stamp

ROOT = Path(__file__).resolve().parents[2]
OWNER_SHA = 'cf6d6530e9149e8c54d661ba21a5e809560dce11621cd9c8e41f3c2c074a0901'
A0_SHA = '9d334a988203bd85fc7c5d9c1a30f71c03b4d6f83d692fbce788a0a1ca21b57f'
ROWS = {'pre-confirm': (('A', 2, 0), ('B', 2, 0), ('A', 1, 0)),
        'post-confirm': (('A', 2, 0), ('B', 2, 0), ('B', 2, 2), ('B', 2, 1), ('B', 2, 0), ('A', 1, 0))}


def write_json(path, value):
    with path.open('x') as stream: stream.write(json.dumps(value, indent=2)+'\n')


def load_driver():
    spec = importlib.util.spec_from_file_location('legacy_signed_driver', ROOT/'tools/qemu/run-ota-signed-install-lab.py')
    driver = importlib.util.module_from_spec(spec); spec.loader.exec_module(driver)
    return driver


def rtc_fixture(baseline):
    certificate = baseline.with_name(baseline.name+'-keys')/'trusted-leaf.pem'
    raw = subprocess.check_output(['openssl', 'x509', '-in', str(certificate), '-noout', '-startdate', '-enddate'], text=True)
    values = dict(line.split('=', 1) for line in raw.splitlines())
    parse = lambda value: datetime.strptime(value, '%b %d %H:%M:%S %Y %Z').replace(tzinfo=timezone.utc)
    start, end = parse(values['notBefore']), parse(values['notAfter'])
    require((end-start).total_seconds() > 120, 'original lab certificate validity')
    instant = datetime.fromtimestamp(start.timestamp()+min(3600, (end-start).total_seconds()/2), timezone.utc)
    return instant.strftime('%Y-%m-%dT%H:%M:%S'), dict(certificate_sha256=sha(certificate),
        not_before=values['notBefore'], not_after=values['notAfter'], fixture_utc=instant.isoformat(), verification_disabled=False)


def prepare(args, driver):
    baseline, output = args.baseline, args.output
    require(baseline.is_absolute() and baseline.resolve(strict=True) == baseline, 'resolved legacy baseline')
    require(output.is_absolute() and output.parent == Path('/var/tmp') and output.resolve() == output
            and not output.exists(), 'fresh exact /var/tmp legacy output')
    require(os.geteuid() == 0, 'root-owned LAB files required')
    volume = os.statvfs('/mnt/c')
    require(volume.f_bavail*volume.f_frsize >= 6*1024**3, 'Windows C free-space floor 6GiB')
    metadata = baseline/'inputs.json'; original_metadata_sha = sha(metadata)
    old = json.loads(metadata.read_text())
    original = {}
    for release in ('A0', 'B1', 'A2'):
        row = old['generation_images'][release]; source = Path(row['path'])
        require(source.parent == baseline and source.is_file() and not source.is_symlink()
                and source.stat().st_size == 256*1024**2 and sha(source) == row['sha256'], 'actual old release '+release)
        original[str(source)] = row['sha256']
    require(old['generation_images']['A0']['sha256'] == A0_SHA, 'pinned A0 image')
    stage = baseline/'stages/B'
    require(sha(stage/'bin/rauc-health-owner-lab') == OWNER_SHA, 'frozen old Owner in inactive staging')
    require((stage/'etc/sbk-release').read_text() == 'old-inactive-B\n', 'old factory inactive staging')
    overlays = {Path(row['path']).name: row['sha256'] for row in old['harness']
                if Path(row['path']).parent.name == 'integration'}
    for row in old['install_files'] + old['gateway_package']['boot']['files']:
        name = PurePosixPath(row['destination'])
        require(not name.is_absolute() and '..' not in name.parts, 'bounded legacy closure destination')
        file = stage/str(name)
        overlaid = str(name.parent) == 'lab/tests/integration' and name.name in overlays
        expected = overlays[name.name] if overlaid else row['sha256']
        require(file.is_file() and (overlaid or file.stat().st_size == row['bytes']) and sha(file) == expected,
                'old staged closure '+str(name))
    busybox = stage/'bin/busybox'
    require(arm64(busybox) and 'INTERP' not in subprocess.check_output(['readelf', '-l', str(busybox)], text=True),
            'actual static ARM64 busybox')
    require(sha(Path(old['firmware'])) == old['firmware_sha256'], 'firmware hash')
    payload = next(row for row in old['disks'] if row['name'] == 'payload')
    require(sha(Path(payload['file'])) == payload['initial_sha256'], 'original signed payload')
    original[payload['file']] = payload['initial_sha256']
    old_kernel = baseline/'Image'
    require(sha(old_kernel) == old['kernel_image_sha256'], 'old paired kernel')
    original[str(old_kernel)] = old['kernel_image_sha256']
    rtc, certificate = rtc_fixture(baseline)

    output.mkdir(mode=0o700)
    prepared = json.loads(json.dumps(old))
    qemu_root = Path(old['qemu']).parents[2]
    prepared['environment'] = dict(os.environ, LD_LIBRARY_PATH=str(qemu_root/'usr/lib/x86_64-linux-gnu')+':'+str(qemu_root/'lib/x86_64-linux-gnu'))
    scope = {'format': 'sbk.edge.qemu.legacy-recovery', 'version': 1, 'case': args.case,
             'owner_sha256': OWNER_SHA, 'production_admission': False}
    leaves = {Path(row['destination']).name for row in old['gateway_package']['boot']['files']
              if str(PurePosixPath(row['destination']).parent) == 'lab/tests/integration' and row['destination'].endswith('.py')}
    leaves |= {'gateway_image_boot.py', 'gateway_rauc_health.py', 'gateway_generation.py',
               'gateway_generation_fallback.py', 'gateway_action_health.py', 'gateway_legacy_recovery.py'}
    members = {'init': (ROOT/'tests/qemu/legacy-recovery-initramfs.sh').read_bytes(),
               'bin/busybox': busybox.read_bytes(), 'probe/scope.json': (json.dumps(scope)+'\n').encode(),
               'probe/legacy-recovery-init.sh': (ROOT/'tests/qemu/legacy-recovery-init.sh').read_bytes()}
    for directory in ('configs', 'packaging', 'tests/fixtures'): members['probe/'+directory+'/.keep'] = b''
    sources = integration_closure({ROOT/'tests/integration'/leaf for leaf in leaves}, ROOT)
    for file in sources: members['probe/'+str(file.relative_to(ROOT))] = file.read_bytes()
    boot_stage = output/'boot-stage'; boot_stage.mkdir(mode=0o700)
    initrd = build_initramfs(boot_stage/INITRD_LEAF, members, executable={'probe/legacy-recovery-init.sh'})
    (boot_stage/'boot.scr').write_bytes(uimage_script(legacy_boot_script()))
    boot = driver.rebuild(output, 'boot', boot_stage, 16*1024**2)
    active = output/'A.ext4'
    subprocess.run(['cp', '--sparse=always', '--reflink=auto', '--', old['generation_images']['A0']['path'], str(active)], check=True)
    inactive = driver.rebuild(output, 'initial-B', stage, 256*1024**2)
    require(sha(inactive) != old['generation_images']['B1']['sha256'], 'inactive differs before actual signed install')
    empty = output/'empty-state'; empty.mkdir(mode=0o755)
    journal = driver.rebuild(output, 'journal', empty, 64*1024**2)
    envstore = output/'envstore.img'; create_erased_flash(envstore)
    replacement = {'boot': boot, 'A': active, 'B': inactive, 'journal': journal}
    for row in prepared['disks']:
        if row['name'] in replacement:
            row['file'] = str(replacement[row['name']]); row['initial_sha256'] = sha(replacement[row['name']])
        row['readonly'] = row['name'] in ('boot', 'payload')
    prepared.update(envstore=str(envstore), legacy_recovery=True, legacy_rtc=rtc, gateway_clock_model='instruction')
    sources |= {Path(__file__).resolve(), ROOT/'tools/qemu/ota_legacy_recovery.py',
                ROOT/'tools/qemu/run-ota-signed-install-lab.py',
                ROOT/'tests/qemu/legacy-recovery-initramfs.sh', ROOT/'tests/qemu/legacy-recovery-init.sh'}
    for module in tuple(sys.modules.values()):
        file = getattr(module, '__file__', None)
        if file is not None and Path(file).parent == ROOT/'tools/qemu': sources.add(Path(file))
    hashes = {str(file.relative_to(ROOT)): sha(file) for file in sorted(sources)}
    manifest = ''.join(digest+'  '+name+'\n' for name, digest in hashes.items())
    (output/'sources.sha256').write_text(manifest)
    with zipfile.ZipFile(output/'source-overlay.zip', 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        for name in hashes: archive.write(ROOT/name, name)
        archive.writestr('SOURCES.sha256', manifest)
    write_json(output/'inputs.json', {**{key: value for key, value in prepared.items() if key != 'environment'},
        'scope': scope, 'original_inputs': original, 'original_metadata_sha256': original_metadata_sha,
        'baseline': str(baseline), 'initrd': initrd, 'fixture_certificate_time': certificate, 'harness': hashes})
    return prepared, original, hashes, original_metadata_sha


def event(events, name):
    matches = [value for value in events if value.get('event') == name]
    require(len(matches) == 1, 'one event '+name)
    return matches[0]


def audit_confirmation(audit, observed, boot, slot, revision, sector, attempt):
    proof = event(observed['events'], 'uboot_scoped_confirmation')
    operation = proof['operation']
    require(type(operation) is str and re.fullmatch('[0-9a-f]{32}', operation) is not None, 'native operation')
    raw, good = audit.record(f'last-good-1-{revision}.json')
    intent_raw, intent = audit.record('healthy-'+operation+'-intent.json')
    receipt_raw, receipt = audit.record('healthy-'+operation+'-receipt.json')
    _, plan = audit.record('health-plan-'+operation+'.json')
    install_raw, installed = audit.record('install-1-intent.json')
    activation_raw, _ = audit.record('activation-1-intent.json')
    digest = lambda data: hashlib.sha256(data).hexdigest()
    previous = '' if revision == 1 else digest(audit.record(f'last-good-1-{revision-1}.json')[0])
    require(good['format'] == 'sbk.edge.qemu.last-good' and good['version'] == 1
            and good['generation'] == 1 and good['revision'] == revision and good['boot'] == boot
            and good['running_slot'] == slot and good['operation'] == operation and good['previous_sha256'] == previous
            and good['install_sha256'] == digest(install_raw) and good['activation_sha256'] == digest(activation_raw)
            and good['health_intent_sha256'] == digest(intent_raw) and good['health_receipt_sha256'] == digest(receipt_raw)
            and good['nor'] == stamp(sector, slot), 'raw legacy last-good bindings')
    candidate = slot == installed['target_slot']
    require(good['source_sha256'] == installed['candidate_sha256' if candidate else 'source_sha256']
            and good['other_sha256'] == installed['source_sha256' if candidate else 'candidate_sha256'], 'raw actual image pair')
    require(intent['format'] == 'sbk.edge.nor-guard-lab-intent' and receipt['format'] == 'sbk.edge.nor-guard-lab-receipt'
            and intent['version'] == receipt['version'] == 5 and intent['boot'] == receipt['boot'] == boot
            and intent['operation'] == receipt['operation'] == operation and intent['context'] == receipt['context']
            and intent['action'] == receipt['action'] == 'rauc-healthy-'+slot
            and intent['before'] == attempt['before_sector_sha256'] and intent['after'] == receipt['after'] == digest(sector)
            and receipt['effect_dispatches'] == 1 and receipt['resolved_by_readback'] is True
            and receipt['child_quiesced'] is True and receipt['completion_ack_used'] is False
            and receipt['install_authority'] is False, 'raw native effect receipt')
    request = json.loads(intent['context']['request']); admission = json.loads(intent['context']['admission'])
    binding = admission['observation']['binding']
    _, stored_admission = audit.record('health-admission-'+uuid.UUID(boot).hex+'.json')
    require(proof['boot'] == uuid.UUID(boot).hex and proof['slot'] == slot and proof['job'] == installed['job']
            and proof['readback_sha256'] == digest(sector) and proof['effect_dispatches'] == 1
            and proof['journal_version'] == 5 and proof['production_admission'] is False
            and proof['native_admission_sha256'] == intent['context']['native_admission_sha256']
            and stored_admission['format'] == 'sbk.edge.native-health-admission' and stored_admission['version'] == 1
            and stored_admission['admission'] == intent['context']['admission']
            and stored_admission['native_sha256'] == proof['native_admission_sha256']
            and binding['boot'] == proof['boot'] and binding['slot'] == slot and binding['job'] == installed['job']
            and binding['release'] == good['source_sha256'] and request['binding'] == binding
            and request['boot'] == proof['boot'] and request['operation'] == operation and request['method'] == 'confirm'
            and request['deadline_ms'] == intent['deadline_ms'] == proof['deadline_ms']
            and request['issued']['monotonic_ms'] == intent['issued_monotonic_ms'] == proof['issued_ms']
            and 0 < request['deadline_ms']-request['issued']['monotonic_ms'] <= 1000, 'native proof/admission/window binding')
    compared = dict(good); compared['health_receipt_sha256'] = plan['expected_last_good']['health_receipt_sha256']
    require(plan['format'] == 'sbk.edge.qemu.health-plan' and plan['version'] == 1
            and compared == plan['expected_last_good'], 'raw prepared confirmation plan')


def audit_rejection(audit, before, after, result, attempt, boot, slot, sector, *, native_sha256):
    require(all(after.get(name) == digest for name, digest in before.items()), 'rejection changed/removed an existing Root record')
    added = sorted(set(after)-set(before))
    require(result['NOR_unchanged'] is True and hashlib.sha256(sector).hexdigest() == attempt['before_sector_sha256']
            and result['root_journal_unchanged'] is (not added) and result['added_root_records'] == added, 'raw rejection delta')
    operation = result['pending_operation']
    admission_leaf = 'health-admission-'+uuid.UUID(boot).hex+'.json'
    expected = [] if not added else [admission_leaf]
    if operation is not None:
        require(type(operation) is str and re.fullmatch('[0-9a-f]{32}', operation) is not None, 'pending operation syntax')
        expected.append('healthy-'+operation+'-intent.json')
    require(added == sorted(expected) and (operation is None or added), 'closed raw pending transaction')
    if not added: return
    _, admission = audit.record(admission_leaf)
    encoded = admission['admission'].encode()
    require(admission['format'] == 'sbk.edge.native-health-admission' and admission['version'] == 1
            and type(native_sha256) is str and re.fullmatch('[0-9a-f]{64}', native_sha256) is not None
            and admission['native_sha256'] == native_sha256, 'raw native pending admission')
    observation = json.loads(encoded)['observation']; binding = observation['binding']
    _, installed = audit.record('install-1-intent.json')
    require(observation['admitted'] is True and observation['current_boot'] == uuid.UUID(boot).hex
            and binding['boot'] == observation['current_boot'] and binding['slot'] == slot == installed['source_slot']
            and binding['job'] == installed['job'] and binding['release'] == installed['source_sha256'], 'raw pending boot/image binding')
    if operation is None: return
    _, intent = audit.record('healthy-'+operation+'-intent.json')
    request = json.loads(intent['context']['request'])
    require(intent['format'] == 'sbk.edge.nor-guard-lab-intent' and intent['version'] == 5
            and intent['operation'] == operation and intent['boot'] == boot and intent['action'] == 'rauc-healthy-'+slot
            and intent['before'] == attempt['before_sector_sha256'] and intent['production_admission'] is False
            and intent['context']['admission'] == admission['admission']
            and intent['context']['native_admission_sha256'] == admission['native_sha256']
            and request['operation'] == operation and request['boot'] == uuid.UUID(boot).hex
            and request['binding'] == binding and request['method'] == 'confirm'
            and request['deadline_ms'] == intent['deadline_ms'] and request['issued']['monotonic_ms'] == intent['issued_monotonic_ms']
            and 0 < intent['deadline_ms']-intent['issued_monotonic_ms'] <= 1000, 'raw pending intent without a commit')


def execute(args, prepared, original, hashes, metadata_sha, driver):
    seen = set(); previous_namespace = None; proof_seen = False; result = None
    _, outside = actual_sector(prepared, erased_initial=True)
    for index, (slot, a_left, b_left) in enumerate(ROWS[args.case]):
        for name, digest in hashes.items(): require(sha(ROOT/name) == digest, 'frozen source changed')
        observed = driver.exercise(args.output, prepared, cold=index != 0, cold_index=index if index >= 2 else None, generation=True)
        write_json(args.output/('boot-'+str(index)+'.json'), observed)
        require(observed['selections'] == [f'SBK_BOOT_SELECTION slot={slot} A={a_left} B={b_left}'], 'actual legacy counters')
        startup = event(observed['events'], 'uboot_legacy_startup')
        boot = str(uuid.UUID(startup['boot']))
        require(boot == startup['boot'] and boot not in seen and uuid.UUID(boot).int != 0, 'unique actual boot')
        seen.add(boot)
        native = event(observed['events'], 'uboot_native_source')
        require(native['slot'] == slot and native['boot'] == boot.replace('-', '') and startup['slot'] == slot
                and startup['a_left'] == a_left and startup['b_left'] == b_left, 'native boot/counter identity')
        sector, remainder = actual_sector(prepared); require(remainder == outside, 'NOR outside erase sector changed')
        audit = DiskAudit(args.output, prepared, index); namespace = audit.namespace()
        for name, release in (('A', 'A0'), ('B', 'B1')):
            image = Path(next(row['file'] for row in prepared['disks'] if row['name'] == name))
            require(sha(image) == prepared['generation_images'][release]['sha256'], 'actual old slot image '+name)
        if startup['phase'] == 'fault':
            require(namespace == previous_namespace, 'fault changed native Root journal')
            require(not any(row['event'] in ('uboot_health_owner_started', 'uboot_legacy_owner_attempt', 'uboot_scoped_confirmation')
                            for row in observed['events']), 'fault must precede actual Owner')
        elif index == 0:
            _, receipt = audit.record('install-1-receipt.json')
            raw, intent = audit.record('install-1-intent.json')
            require(receipt['outcome'] == 'installed' and receipt['intent_sha256'] == hashlib.sha256(raw).hexdigest()
                    and intent['source_slot'] == 'A' and intent['target_slot'] == 'B', 'raw signed install binding')
            _, activated = audit.record('activation-1-receipt.json')
            require(activated['outcome'] == 'activated', 'actual trial activation')
        else:
            attempt = event(observed['events'], 'uboot_legacy_owner_attempt')
            require(attempt['owner_sha256'] == OWNER_SHA and attempt['slot'] == slot, 'actual O invocation scope')
            if startup['phase'] == 'candidate':
                audit_confirmation(audit, observed, boot, slot, 1, sector, attempt)
                proof_seen = True
            elif startup['phase'] == 'source':
                result = event(observed['events'], 'uboot_legacy_result')
                require(result['native_owner_executed'] is True and type(result['recovery_supported']) is bool,
                        'explicit old recovery outcome')
                if not result['recovery_supported']:
                    starts = [row for row in observed['events'] if row['event'] == 'uboot_health_owner_started']
                    require(len(starts) <= 1 and all(row['boot'] == uuid.UUID(boot).hex and row['slot'] == slot for row in starts),
                            'native rejected start cardinality/binding')
                    audit_rejection(audit, previous_namespace, namespace, result, attempt, boot, slot, sector,
                                    native_sha256=starts[0]['native_admission_sha256'] if starts else None)
                    require(result['reason'] in ('install NOR primary scope', 'generation health activation contradicted'),
                            'specific native rejection, never generic transport/clock error')
                else:
                    audit_confirmation(audit, observed, boot, slot, 2 if proof_seen else 1, sector, attempt)
                require(proof_seen == (args.case == 'post-confirm'), 'pre/post native proof distinction')
        write_json(audit.root/'audit.json', dict(index=index, boot=boot, slot=slot, native_namespace=namespace,
            sector_sha256=hashlib.sha256(sector).hexdigest(), observed_phase=startup['phase']))
        previous_namespace = namespace
        print(json.dumps({'event': 'legacy_boot_audited', 'case': args.case, 'index': index, 'slot': slot, 'phase': startup['phase']}), flush=True)
    require(result is not None, 'source outcome missing')
    for name, digest in original.items(): require(sha(Path(name)) == digest, 'baseline artifact mutated')
    require(sha(args.baseline/'inputs.json') == metadata_sha, 'baseline metadata mutated')
    for row in prepared['disks']:
        if row['readonly']: require(sha(Path(row['file'])) == row['initial_sha256'], 'readonly lab volume changed')
    report = dict(probe_completed=True, case=args.case, actual_boots=len(seen), actual_old_owner_sha256=OWNER_SHA,
        recovery_supported=result['recovery_supported'], source_outcome=result, post_confirm_proof_verified=proof_seen,
        memory_mib=256, ethernet_count=2, original_artifacts_unchanged=True,
        reader_first_rollout_verified=False, board_or_HIL_verified=False, production_admission=False)
    write_json(args.output/'report.json', report)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--case', choices=tuple(ROWS), required=True)
    args = parser.parse_args(); os.umask(0o077)
    driver = load_driver(); started = time.monotonic()
    prepared, original, hashes, metadata_sha = prepare(args, driver)
    print(json.dumps({'event': 'legacy_probe_prepared', 'case': args.case, 'output': str(args.output),
        'owner_sha256': OWNER_SHA, 'initrd_bytes': (args.output/'boot-stage'/INITRD_LEAF).stat().st_size}), flush=True)
    report = execute(args, prepared, original, hashes, metadata_sha, driver)
    print(json.dumps({**report, 'elapsed_seconds': time.monotonic()-started}), flush=True)
    return 0


if __name__ == '__main__': sys.exit(main())
