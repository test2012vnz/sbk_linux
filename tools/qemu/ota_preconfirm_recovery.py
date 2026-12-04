"""File-only five-boot source recovery before candidate confirmation."""
import hashlib
import json
import os
from pathlib import Path
import sys
import time
import uuid
import zipfile

from ota_generation_lab import prepare_generation, write_json
from ota_generation_fallback import DiskAudit, actual_sector, audit_good, audit_install, digest, event, need
from ota_uboot_lab import REPO, MACS, ENV_BYTES, decode_environment, sha

ROWS = (('A', 2, 0), ('B', 2, 0), ('A', 1, 0), ('A', 2, 0), ('B', 3, 0))


def verify_startup(observed, index, seen):
    need(type(index) is int and 0 <= index < len(ROWS), 'preconfirm physical boot step')
    slot, a, b = ROWS[index]
    startup = event(observed, 'uboot_preconfirm_startup'); boot = startup['boot']
    need(str(uuid.UUID(boot)) == boot and uuid.UUID(boot).int != 0 and boot not in seen, 'fresh preconfirm boot UUID')
    need(observed['selections'] == [f'SBK_BOOT_SELECTION slot={slot} A={a} B={b}']
         and observed['kernels'] == [f"SBK_BOOT_KERNEL slot={slot} device={'1:0' if slot == 'A' else '2:0'}"]
         and type(startup['step']) is int and startup['step'] == index and startup['slot'] == slot
         and type(startup['a_left']) is int and type(startup['b_left']) is int
         and startup['a_left'] == a and startup['b_left'] == b,
         'preconfirm actual selection/kernel/counters')
    need(196608 <= startup['memtotal_kib'] <= 262144 and sorted(startup['macs']) == sorted(MACS)
         and startup['production_admission'] is False, 'preconfirm 256MiB/two NICs')
    native = event(observed, 'uboot_native_source')
    need(native['boot'] == uuid.UUID(boot).hex and native['slot'] == slot and native['root_serial'] == 'SBKLAB-'+slot
         and native['install_authority'] is False, 'actual native preconfirm source')
    need(startup['phase'] == ('bootstrap', 'fault', 'source', 'cold-source', 'candidate')[index], 'preconfirm phase')
    return boot, slot


def freeze_sources(output):
    metadata = json.loads((output/'inputs.json').read_text())
    files = {Path(row['path']) for row in metadata['harness']}
    files |= {REPO/'dependencies.lock.json', REPO/'CMakeLists.txt', REPO/'CMakePresets.json'}
    # Capture the Root implementation and linked update/platform code as well
    # as the Python composition. Frozen app/package binaries keep their own pin.
    for root in ('tests/lab', 'libs/update', 'platform/linux', 'apps/update-agent'):
        files |= {p for p in (REPO/root).rglob('*') if p.is_file() and p.suffix in ('.hpp', '.cpp', '.c', '.h', '.txt')}
    for module in tuple(sys.modules.values()):
        name = getattr(module, '__file__', None)
        if name and Path(name).parent == REPO/'tools/qemu': files.add(Path(name))
    need(len(files) <= 512 and all(p.resolve().is_relative_to(REPO) and not p.is_symlink() for p in files), 'bounded source closure')
    need(sum(p.stat().st_size for p in files) <= 16*1024**2, 'source overlay byte cap')
    hashes = {str(p.relative_to(REPO)): sha(p) for p in sorted(files)}
    manifest = ''.join(value+'  '+name+'\n' for name, value in hashes.items())
    (output/'sources.sha256').write_text(manifest)
    with zipfile.ZipFile(output/'source-overlay.zip', 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        for name in hashes: archive.write(REPO/name, name)
        archive.writestr('SOURCES.sha256', manifest)
    return hashes


def run(args, *, trust, rebuild, exercise):
    started = time.monotonic(); output = args.output.resolve()
    volume = os.statvfs('/mnt/c'); ext4 = os.statvfs('/var/tmp')
    need(volume.f_bavail*volume.f_frsize >= 6*1024**3 and ext4.f_bavail*ext4.f_frsize >= 4*1024**3,
         'preconfirm C6GiB/ext4 4GiB headroom before prepare')
    prepared = prepare_generation(args, trust=trust, rebuild=rebuild)
    volume = os.statvfs('/mnt/c')
    need(volume.f_bavail*volume.f_frsize >= 6*1024**3, 'preconfirm C6GiB floor before guest boot')
    need(prepared['generation_preconfirm'] is True, 'explicit prepared preconfirm cohort')
    hashes = freeze_sources(output)
    print(json.dumps(dict(event='preconfirm_prepared', output=str(output), source_inputs=len(hashes))), flush=True)
    if args.prepare_only: return
    seen = set(); previous_namespace = None; pair = None; proofs = []
    _, outside = actual_sector(prepared, erased_initial=True)
    for index in range(len(ROWS)):
        need(all(sha(REPO/name) == value for name, value in hashes.items()), 'frozen preconfirm source changed')
        observed = exercise(output, prepared, cold=index != 0, cold_index=index if index >= 2 else None, generation=True)
        write_json(output/f'preconfirm-boot-{index}.json', observed, 0o600)
        boot, slot = verify_startup(observed, index, seen); seen.add(boot)
        sector, remainder = actual_sector(prepared); need(remainder == outside, 'unrelated NOR region changed')
        audit = DiskAudit(output, prepared, index); namespace = audit.namespace()
        startup = audit.snapshot(observed, 'startup')
        if index == 1:
            need(namespace == previous_namespace and sector == startup, 'preconfirm fault mutated Root state')
            need(not any(row['event'] in ('uboot_health_owner_started', 'uboot_scoped_confirmation', 'uboot_gateway_health')
                         for row in observed['events']), 'declared fault must precede Owner/services')
        else:
            health = event(observed, 'uboot_gateway_health'); completed = event(observed, 'uboot_generation_boot_complete')
            need(health['boot'] == completed['boot'] == boot and health['slot'] == completed['slot'] == slot
                 and health['catalog_ready'] and health['lan_gate_closed'] and health['telemetry_kw'] == 2.5
                 and health['production_admission'] is False, 'preconfirm actual gateway health')
            need(pair is None or pair == health['persistent_pair'], 'preconfirm persistent pair changed')
            pair = health['persistent_pair']
            if index >= 2:
                generation, revision = (2, 1) if index == 4 else (1, 2 if index == 3 else 1)
                after = audit.snapshot(observed, 'pre-action') if index == 3 else sector
                good, value = audit_good(audit, prepared, observed, generation, revision, startup, after,
                                        install_source='A', install_release='A0')
                need(health['native_updater_confirmed'] is True and health['file_backend_only'] is False,
                     'preconfirm current native proof')
                proofs.append(dict(generation=generation, revision=revision, boot=good['boot'], sha256=value))
            if index in (0, 3):
                generation = 1 if index == 0 else 2
                audit_install(audit, prepared, generation, source='A', source_release='A0')
                _, activated = audit.record(f'activation-{generation}-receipt.json')
                need(activated['observed']['sector_sha256'] == digest(sector), 'preconfirm actual activation sector')
                gate = event(observed, 'uboot_generation_candidate_gate'); policy = prepared['generation_policies'][generation-1]
                need(gate['proof']['decision'] == 'compatible' and gate['proof']['signature_verified'] is True
                     and gate['proof']['actual_writers_declared'] is True and gate['proof']['candidate_executed'] is False
                     and gate['proof']['image_sha256'] == policy['image_sha256']
                     and gate['request']['transaction']['generation'] == generation and gate['request']['transaction']['job'] == policy['job'],
                     'preconfirm signed native reader gate')
        for name, release in (('A', 'A0'), ('B', 'B2' if index >= 3 else 'B1')):
            image = Path(next(row['file'] for row in prepared['disks'] if row['name'] == name))
            need(sha(image) == prepared['generation_images'][release]['sha256'], 'actual preconfirm slot image')
        write_json(audit.root/'audit.json', dict(boot=boot, index=index, slot=slot, native_namespace=namespace,
            startup_sha256=digest(startup), final_sector_sha256=digest(sector)), 0o600)
        previous_namespace = namespace
        print(json.dumps(dict(event='preconfirm_boot_verified', index=index, slot=slot, fault=index == 1)), flush=True)
    for row in prepared['disks']:
        if row.get('readonly', True): need(sha(Path(row['file'])) == row['initial_sha256'], 'readonly preconfirm disk changed')
    need(all(sha(REPO/name) == value for name, value in hashes.items()), 'final preconfirm source closure')
    state = decode_environment(sector[:ENV_BYTES])
    need(all(state[key] == value for key, value in {'BOOT_ORDER': 'B A', 'BOOT_A_LEFT': '3', 'BOOT_B_LEFT': '3',
         'SBK_TRIAL_GENERATION': '2'}.items()), 'preconfirm final NOR lineage')
    report = dict(preconfirm_source_recovery_verified=True, source_cold_boot_verified=True, next_signed_install_verified=True,
        actual_uboot_boots=5, intentional_failed_startups=1, native_health_confirmations=3, signed_installs=2,
        health_proofs=proofs, persistent_pair=pair, source_inputs=len(hashes), memory_mib=256, ethernet_count=2,
        elapsed_seconds=time.monotonic()-started, reader_first_rollout_verified=False, COW_migration_verified=False,
        board_verified=False, production_admission=False)
    write_json(output/'report.json', report, 0o600); print(json.dumps(report), flush=True)
