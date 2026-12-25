"""Real target health and source release for the isolated RL09 QEMU fixture."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import socket
import stat
import subprocess
import sys
import tempfile
import time

import gateway_cow_rl09 as cow
from gateway_boot_test import Gateway, launch, prepare_services
from manager_polling_test import exercise


SERVICE_ROOT = Path('/state/cow-services')
POLLING_BINDING = 'polling-v1'
TIME_POLICY_BINDING = 'time-policy-v1'
DATA_WITNESS = cow.ROOT/'pre-ota-service-witness.json'


def size_cow_service_archive(connector_settings):
    settings = json.loads(connector_settings.read_text())
    archive = settings['iec104']['archive']
    # The same archive serves the seed, confirmation and later boots. At the
    # fixture's 200 ms cadence, 16,384 rows cover over 54 minutes of capture.
    archive.update(max_records=16_384, max_db_pages=1_024)
    connector_settings.write_text(json.dumps(settings))


def service_simulators(bootstrap, *, wan_address='192.0.2.2/24'):
    SERVICE_ROOT.mkdir(mode=0o755, exist_ok=True)
    cow.require(not SERVICE_ROOT.is_symlink() and SERVICE_ROOT.stat().st_uid == 0, 'private health composition root')
    SERVICE_ROOT.chmod(0o755)
    run = Path('/run')
    stamp = run.lstat()
    mode = stat.S_IMODE(stamp.st_mode)
    cow.require(stat.S_ISDIR(stamp.st_mode) and stamp.st_uid == 0 and stamp.st_gid == 0 and mode in (0o711, 0o755),
                'trusted LAB runtime ancestor')
    if mode != 0o755:
        run.chmod(0o755)
    pts = Path('/dev/pts')
    pts.mkdir(mode=0o755, exist_ok=True)
    cow.require(pts.is_dir() and not pts.is_symlink(), 'LAB devpts mountpoint')
    mounted = any(len(fields) > 2 and fields[1:3] == ['/dev/pts', 'devpts']
                  for fields in (line.split() for line in Path('/proc/mounts').read_text().splitlines()))
    if not mounted:
        subprocess.run(['/bin/busybox','mount','-t','devpts','-o','mode=0600,ptmxmode=0666','devpts',pts],check=True,timeout=3)
    cow.require((pts/'ptmx').is_char_device(), 'LAB PTY multiplexor')
    cow.emit('rl09_cow_health_environment',devpts_ready=True,devpts_created=not mounted,
             run_mode=oct(stat.S_IMODE(run.stat().st_mode)),run_mode_adjusted=mode!=0o755,production_admission=False)
    names = {path.joinpath('address').read_text().strip(): path.name for path in Path('/sys/class/net').iterdir()}
    wan, lan = (names[mac] for mac in ('52:54:00:ab:00:01', '52:54:00:ab:00:02'))
    for interface, address in ((wan, wan_address), (lan, '198.51.100.2/24')):
        subprocess.run(['/bin/busybox','ip','link','set',interface,'up'],check=True,timeout=3)
        subprocess.run(['/bin/busybox','ip','addr','add',address,'dev',interface],check=True,timeout=3)
    profiles = [Path('/lab/configs/device-profiles')/name for name in
                ('schneider-pm5300-v1.json','sungrow-sg33cx-v1.json','eh12-emu-v1.json')]

    def with_cow_archive(info, start):
        size_cow_service_archive(info['connector_settings'])
        return bootstrap(info, start)

    return exercise(cow.MANAGER,'/bin/sbk-edge-runtime-service','/bin/gateway-key-tool','/bin/sbk-edge-connector',
        '/bin/gateway-rtu-simulator','/bin/gateway-tcp-simulator',Path(cow.FIXTURES)/'lab-2eth.hardware.json',
        SERVICE_ROOT,bootstrap=with_cow_archive,profiles_override=profiles,site_fixture=Path(cow.FIXTURES)/'site.json',
        tcp_port=15020,interface=lan,address='198.51.100.2',simulator_hardware=Path('/lab/hardware.json'))


def observe_runtime_stall(observed):
    from gateway_ota_trial_faults import finish_runtime_stall, runtime_stall_preimage, stopped_runtime
    from gateway_persistence_test import stop

    cow.require(observed['slot'] == 'B' and observed['config_branch'] is not None,
                'Runtime stall must exercise the actual B1 configuration')
    raw, history = runtime_stall_preimage(observed['boot'])
    before = successor_quota_state(1)
    startup = json.loads((cow.ROOT/'manager-startup.json').read_text())

    def observe(info, start):
        gateway, _ = launch(info, start, Path('/payload/sbk-edge-supervisor.py'), reset=True,
            provision_script=Path('/lab/packaging/service/sbk-edge-provision.py'),
            health_reporting=True, time_service=True, update_lab='/bin/sbk-edge-update-lab', cow_startup=startup)
        try:
            return stopped_runtime(gateway)
        finally:
            stop(gateway)

    witness = service_simulators(observe)
    cow.require(successor_quota_state(1) == before, 'Runtime stall changed protected B1 state')
    finish_runtime_stall(raw, history, witness)


def primary_store(branch):
    name = branch['branch_id']
    cow.require(len(name) == 32 and all(ch in '0123456789abcdef' for ch in name), 'actual Manager branch ID')
    return cow.ROOT/'manager/legacy' if name == '4'*32 else cow.ROOT/'manager/branches'/name


def successor_catalog_source(observed, predecessor, catalog, now_ns):
    branch = observed['config_branch']
    boot = observed['boot'].replace('-', '')
    cow.require(observed['actual_boot_issuer'] is True and observed['slot'] == predecessor['slot'] and
                boot != predecessor['boot'] and branch == predecessor['config_branch'],
                'successor requires the confirmed branch on a fresh source boot')
    cow.require(catalog['event'] == 'update_manager_catalog' and catalog['host_boot'] == boot and
                catalog['ready'] is True and catalog['failure'] == 'none' and
                catalog['requires_storage_inventory'] is True and catalog['install_authority'] is False and
                catalog['captured_ns'] <= now_ns < catalog['valid_until_ns'],
                'live successor catalog boot, freshness or authority')
    owners = [owner for owner in catalog['owners'] if owner['owner'] == 'primary']
    cow.require(len(owners) == 1, 'one Manager primary owner required')
    owner = owners[0]
    version = branch['version']
    expected = {'store':version['store_id'], 'binding':version['binding_id'], 'epoch':version['config_epoch'],
                'generation':version['generation_id'], 'revision':int(version['revision'])}
    inventory = owner['inventory']
    cow.require(owner['version'] == expected and type(owner['version']['revision']) is int and
                observed['revision'] == expected['revision'] and
                inventory['began_ns'] <= owner['sampled_ns'] <= catalog['captured_ns'] < inventory['valid_until_ns'] and
                now_ns < inventory['valid_until_ns'] and type(owner['store_metadata_format']) is int and
                owner['store_metadata_format'] > 0,
                'live successor catalog version or inventory differs')
    digests = (inventory['sha256'], owner['hardware_sha256'], owner['content_sha256'])
    cow.require(all(type(value) is str and len(value) == 64 and value != '0'*64 and
                    all(ch in '0123456789abcdef' for ch in value) for value in digests),
                'live successor catalog digest format')
    formats = {row['id']:row for row in inventory['formats']}
    cow.require(len(formats) == len(inventory['formats']) and 'sbk.config.reset' in formats and
                'sbk.config.reset-protocol' in formats,
                'live successor catalog reset inventory')
    return {'branch_id':branch['branch_id'], 'expected':version, 'inventory_sha256':inventory['sha256'],
            'store_format':owner['store_metadata_format'], 'hardware_sha256':owner['hardware_sha256'],
            'content_sha256':owner['content_sha256'], 'binding_count':inventory['binding_count'],
            'reset_present':formats['sbk.config.reset']['present'],
            'reset_protocol_present':formats['sbk.config.reset-protocol']['present']}


def successor_root_inventory(report, predecessor):
    slot = 'slot-' + predecessor['slot'].lower()
    cow.require(report['event'] == 'config_retention_inventory' and report['reclamation_authority'] is False and
                report['production_admission'] is False and report['journal_history_complete'] is True and
                report['journal_latest_generation'] == predecessor['generation'],
                'Root retained history does not match the successor predecessor')
    slots = {row['slot']:row['release_sha256'] for row in report['slots'] if row['selection_bound'] is True}
    cow.require(len(report['slots']) == 2 and set(slots) == {'slot-a','slot-b'},
                'Root retained inventory requires both selected signed slots')
    archive_inventory = report['installed_archive_inventory']
    archive_slots = archive_inventory['slots']
    cow.require(len(archive_slots) == 2 and {row['slot'] for row in archive_slots} == set(slots),
                 'Root archive inventory requires both selected signed slots')
    archive_counts = {}
    for row in archive_slots:
        name, count, limit = (row[key] for key in ('slot','archive_entries','archive_quota'))
        selected = [archive for archive in row['archives'] if archive['selected_verified'] is True]
        cow.require(type(count) is int and type(limit) is int and 1 <= count <= limit and
                    len(selected) == 1 and selected[0]['manifest_sha256'] == slots[name] and
                    selected[0]['archive_status'] == 'verified' and selected[0]['record_status'] == 'published',
                    'Root archive counts or selected archive binding differs')
        archive_counts[name] = {'entries':count,'quota':limit}
    blockers = list(report['new_reservation_blockers'])
    target_slot = 'slot-b' if slot == 'slot-a' else 'slot-a'
    for entry in archive_inventory['blockers']:
        if entry['reason'] != 'archive_quota' or entry.get('slot') != slot:
            blockers.append('installed_'+entry['reason'])
    target_capacity = archive_counts[target_slot]
    if target_capacity['entries'] >= target_capacity['quota'] and 'installed_archive_quota' not in blockers:
        blockers.append('installed_archive_quota')
    ledgers = [row for row in report['metadata_jobs'] if row['job'] == predecessor['job']]
    records = [row for row in report['record_jobs'] if row['job'] == predecessor['job']]
    cow.require(len(ledgers) == len(records) == 1 and ledgers[0]['pending_manifest'] is False and
                ledgers[0]['observed_phase'] == 'committed' and ledgers[0]['boot_slot'] == slot and
                records[0]['metadata_reservation_id'] == ledgers[0]['reservation_id'] and
                records[0]['generation'] == predecessor['generation'] and
                records[0]['boot_slot'] == slot and records[0]['journal_lineage'] is True,
                'Root retained predecessor reservation binding differs')
    registry = report['manager_registry']
    hold = registry['source_hold']
    cow.require(report['manager_registry_checked'] is True and registry['status'] == 'verified' and
                report['registry_id'] == registry['registry_id'] and registry['reset_barrier'] is None and
                hold is not None and hold['job'] == predecessor['job'] and hold['active'] is False and
                bool(hold['release_operation']) and not report['manager_reclamation_blockers'],
                'Root retained inventory requires released Manager source')
    digest = report['journal_sha256']
    cow.require(type(digest) is str and len(digest) == 64 and digest != '0'*64 and
                all(char in '0123456789abcdef' for char in digest), 'Root retained journal digest')
    return {'journal_sha256':digest, 'slots':slots, 'registry_revision':registry['revision'],
            'metadata_reservation_id':ledgers[0]['reservation_id'], 'record_reservation_id':records[0]['reservation_id'],
             'archive_counts':archive_counts, 'new_reservation_blockers':blockers}


def factory_reclaim_preview(report, selected):
    checkpoint = report['lineage_checkpoint']
    cow.require(report['version'] == 4 and checkpoint['status'] == 'unpublished',
                'factory preview requires an unpublished Root checkpoint')
    preview = checkpoint['next']
    if preview['status'] != 'verified':
        cow.require(preview['status'] in ('retention_unresolved','no_new_prefix','predecessor_unverified'),
                    'unknown Root factory preview result')
        return {'status':preview['status']}

    def digest(value):
        return (type(value) is str and len(value) == 64 and value != '0'*64 and
                all(char in '0123456789abcdef' for char in value))

    retirement = preview['retirement']
    proposed = retirement['archives']
    cow.require(type(preview['generation']) is int and preview['generation'] == 0 and preview['revision'] == 1 and
                preview['witness_count'] == 0 and preview['last_good_sha256'] == '' and digest(preview['sha256']) and
                type(preview['bytes']) is int and 0 < preview['bytes'] <= 512*1024 and
                retirement['previous_boundary'] == 0 and retirement['reservations'] == [] and
                len(proposed) == 2 and {row['slot'] for row in proposed} == set(selected),
                'factory preview may retire only generation-zero archives')
    archives = {}
    inventory = {item['slot']:item['archives'] for item in report['installed_archive_inventory']['slots']}
    for row in proposed:
        name, manifest = row['slot'], row['manifest_sha256']
        matches = [entry for entry in inventory[name] if entry['manifest_sha256'] == manifest]
        cow.require(row['generation'] == 0 and row['job'] == row['operation'] == '' and digest(manifest) and
                    manifest != selected[name] and len(matches) == 1 and digest(row['bundle_sha256']) and
                    type(row['bundle_bytes']) is int and 0 < row['bundle_bytes'] <= 64*1024*1024,
                    'factory preview cannot retire a selected or unbound archive')
        entry = matches[0]
        cow.require(entry['generation'] == 0 and entry['selected_verified'] is False and
                    entry['archive_status'] == 'verified' and entry['record_status'] == 'published' and
                    entry['job'] is None and entry['install_operation'] is None and
                    digest(row['reference_sha256']) and entry['record_sha256'] == row['reference_sha256'] and
                    entry['bundle'] == {'job':row['bundle_job'],'sha256':row['bundle_sha256'],'bytes':row['bundle_bytes']},
                    'factory preview bundle differs from authenticated archive inventory')
        archives[name] = {key:row[key] for key in ('manifest_sha256','bundle_sha256','bundle_bytes')}
    return {'status':'verified','generation':0,'proposal_sha256':preview['sha256'],'archives':archives}


def job5_rollover_preview(report, releases):
    checkpoint = report['lineage_checkpoint']
    preview = checkpoint['next']
    cow.require(report['version'] == 4 and checkpoint['status'] == 'verified' and
                checkpoint['revision'] == 1 and checkpoint['format_version'] == 2 and checkpoint['generation'] == 0 and
                checkpoint['journal_replay_verified'] is True and preview['status'] == 'verified' and
                preview['revision'] == preview['generation'] == 2 and preview['witness_count'] > 0 and
                preview['retirement']['previous_boundary'] == 0, 'B5 requires a verified v2 to v3 retirement proposal')
    cow.require(preview['sha256'] != checkpoint['sha256'] and
                all(type(value) is str and len(value) == 64 and value != '0'*64 and
                    all(ch in '0123456789abcdef' for ch in value)
                    for value in (preview['sha256'], checkpoint['sha256'], preview['last_good_sha256'],
                                  report['job5_rolling']['last_good_sha256'])),
                'B5 checkpoint and last-good digests')
    plan = preview['retirement']
    cow.require([row['generation'] for row in plan['reservations']] == [1, 2] and len(plan['archives']) == 2,
                'B5 may retire exactly B1 and A2')
    evidence = {}
    for slot, job, release in (('slot-a', 2, 'A2'), ('slot-b', 1, 'B1')):
        record = plan['reservations'][job-1]
        archive, = [row for row in plan['archives'] if row['slot'] == slot and row['generation'] == job]
        namespace, = [row for row in report['installed_archive_inventory']['slots'] if row['slot'] == slot]
        binding, = [row for row in namespace['archives'] if row['manifest_sha256'] == archive['manifest_sha256']]
        cow.require(archive['job'] == archive['operation'] == record['job'] and
                    binding['job'] == binding['install_operation'] == record['job'] and
                    binding['selected_verified'] is False and binding['archive_status'] == 'verified' and
                    binding['record_status'] == 'published' and binding['record_sha256'] == archive['reference_sha256'] and
                    binding['bundle'] == {'job':archive['bundle_job'],'sha256':archive['bundle_sha256'],'bytes':archive['bundle_bytes']} and
                    any(row['reservation_id'] == record['records']['id'] and row['generation'] == job and
                        row['job'] == record['job'] and row['metadata_reservation_id'] == record['metadata']['id']
                        for row in report['record_jobs']), 'B5 retired archive is not bound to the exact Root reservation')
        evidence[slot] = {key:archive[key] for key in ('manifest_sha256','bundle_sha256','bundle_bytes')}
        cow.require(evidence[slot] == {key:releases[release][key] for key in evidence[slot]},
                    'B5 retired archive differs from signed cohort')
    return {'status':'verified','previous_sha256':checkpoint['sha256'],'proposal_sha256':preview['sha256'],
            'boundary_last_good_sha256':preview['last_good_sha256'],
            'active_last_good_sha256':report['job5_rolling']['last_good_sha256'],'archives':evidence}


def inspect_successor_root(predecessor, *, preview_factory=False, reclaim_factory=False,
                           preview_job5=False, reclaim_job5=False, job5_cold=False, deny_job5_reader=False):
    reserve = []
    for generation in range(1, predecessor['generation'] + 1):
        path = cow.ROOT/f'job-{generation}'/'reserve.json'
        cow.require(path.resolve() == path and path.is_file() and path.stat().st_size <= 8192,
                    'regular retained Root reserve policy required')
        reserve.append(json.loads(path.read_text()))
    current = reserve[-1]
    plan_path = cow.ROOT/f"job-{predecessor['generation']}"/'plan.json'
    cow.require(current['plan_path'] == str(plan_path) and plan_path.resolve() == plan_path and
                plan_path.stat().st_size <= 128 * 1024 and
                json.loads(plan_path.read_text())['job_id'] == predecessor['job'], 'retained Root policy predecessor')
    records = dict(current['records'])
    earlier = {policy['records']['reservation_id']:policy['records']['health_window_root'] for policy in reserve[:-1]}
    cow.require(len(earlier) == len(reserve)-1 and records['reservation_id'] not in earlier and
                len(set(earlier.values())) == len(earlier) and records['health_window_root'] not in earlier.values(),
                'distinct retained Root health window resources')
    cow.require(records.get('retained_health_windows',{}) == earlier,
                'retained Root policies disagree on the earlier health windows')
    policy = {'format':'sbk.edge.rauc-config-retention', 'version':1,
              'installed_trust':str(cow.ROOT/'manager-trust.json'), 'metadata':current['metadata'],
              'records':records, 'manager_startup':str(cow.ROOT/'manager-startup.json')}
    if preview_factory or reclaim_factory:
        checkpoint = cow.ROOT/'lineage'
        cow.require(predecessor['generation'] == 2 and checkpoint.resolve() == checkpoint and
                    {item.name for item in checkpoint.iterdir()} == {'owner.lock'},
                    'first factory preview requires virgin checkpoint storage after A2')
        policy['lineage_checkpoint'] = str(checkpoint)
    if preview_job5 or reclaim_job5 or deny_job5_reader:
        checkpoint = cow.ROOT/'lineage'
        cow.require(predecessor['generation'] == 4 and checkpoint.resolve() == checkpoint and
                    records.get('lineage_checkpoint') == str(checkpoint), 'B5 requires the inherited A4 checkpoint')
        policy['lineage_checkpoint'] = str(checkpoint)
    with tempfile.TemporaryDirectory(prefix='sbk-successor-retention-', dir='/run') as transient:
        path = Path(transient)/'retention.json'
        def root(command, settings, name='retention.json'):
            policy_path = path.with_name(name)
            cow.write(policy_path, settings)
            result = subprocess.run(['/bin/rauc-trial-lab', command, policy_path],
                                    check=True, stdout=subprocess.PIPE, timeout=35)
            cow.require(0 < len(result.stdout) <= 128 * 1024, 'bounded Root retained inventory output')
            return json.loads(result.stdout)

        report = root('--inspect-config-retention', policy)
        retained = successor_root_inventory(report,predecessor)
        if job5_cold:
            checkpoint, registry = report['lineage_checkpoint'], report['manager_registry']
            cow.require(predecessor['generation'] == 5 and checkpoint['status'] == 'verified' and
                        checkpoint['format_version'] == 3 and checkpoint['generation'] == checkpoint['revision'] == 2 and
                        checkpoint['journal_replay_verified'] is True and registry['format_version'] == 3 and
                        registry['rollover_pending'] == registry['staged_entries'] == 0 and
                        {row['generation'] for row in report['record_jobs']} == {3,4,5},
                        'cold B5 must reopen the committed v3 checkpoint and retained journal')
            return retained | {'lineage_sha256':checkpoint['sha256'],'registry_sha256':registry['sha256'],
                               'release_operation':registry['source_hold']['release_operation']}
        if preview_factory:
            retained['factory_reclaim_preview'] = factory_reclaim_preview(report,retained['slots'])
        if reclaim_factory:
            preview = factory_reclaim_preview(report,retained['slots'])
            cow.require(preview['status'] == 'verified' and
                        'installed_archive_quota' in retained['new_reservation_blockers'],
                        'explicit B3 factory retirement requires measured archive pressure')
            releases = json.loads(Path('/payload/releases.json').read_text())['releases']
            cow.require(preview['archives'] == {'slot-'+slot.lower():
                        {key:releases[slot+'0'][key] for key in ('manifest_sha256','bundle_sha256','bundle_bytes')}
                        for slot in ('A','B')}, 'factory retirement differs from signed factory inputs')
            publication = {'root':str(checkpoint),'proposal_sha256':preview['proposal_sha256'],
                'boot_policies':[{'slot':slot,'policy':str(cow.ROOT/f'job-{generation}'/'target-health.json')}
                                 for slot,generation in (('slot-a',2),('slot-b',1))]}
            policy['records'] = records | {'lineage_checkpoint':str(checkpoint)}
            write_policy = policy | {'lineage_checkpoint':publication}
            digest = preview['proposal_sha256']
            for command, event, expected in (
                    ('prepare','prepared',{'generation':0}),
                    ('publish','published',{'revision':1,'changed':True}),
                    ('reclaim','reclaimed',{'revision':1,'reservations':0,'archives':2,'manager_registry_rollover':False})):
                response = root(f'--{command}-config-checkpoint',write_policy,'publication.json')
                cow.require(response == expected | {'event':f'config_lineage_checkpoint_{event}',
                            'sha256':digest,'production_admission':False}, 'exact Root factory retirement response')
            report = root('--inspect-config-retention',policy,'readback.json')
            after = successor_root_inventory(report,predecessor)
            selected = report['lineage_checkpoint']
            cow.require(selected['status'] == 'verified' and selected['sha256'] == digest and
                        selected['revision'] == 1 and selected['generation'] == 0 and selected['format_version'] == 2 and
                        selected['journal_replay_verified'] is True and not after['new_reservation_blockers'] and
                        all(after[key] == retained[key] for key in ('slots','registry_revision',
                            'metadata_reservation_id','record_reservation_id')) and
                        all(after['archive_counts'][slot] == {'entries':count['entries']-1,'quota':count['quota']}
                            for slot,count in retained['archive_counts'].items()), 'factory retirement Root readback differs')
            after['factory_reclaim'] = {'proposal':preview,'archive_counts_before':retained['archive_counts'],
                                       'checkpoint':str(checkpoint)}
            return after
        if preview_job5 or reclaim_job5 or deny_job5_reader:
            releases = json.loads(Path('/payload/releases.json').read_text())['releases']
            preview = job5_rollover_preview(report,releases)
            cow.require('installed_archive_quota' in retained['new_reservation_blockers'],
                        'B5 retirement requires measured archive pressure')
            if not reclaim_job5 and not deny_job5_reader:
                return retained | {'job5_rollover_preview':preview}
            before = successor_quota_state(4)
            cow.require(before['lineage'] == preview['previous_sha256'], 'B5 active predecessor changed')
            publication = {'root':str(checkpoint),'proposal_sha256':preview['proposal_sha256'],
                'boot_policies':[{'slot':slot,'policy':str(cow.ROOT/f'job-{generation}'/'target-health.json')}
                                 for slot,generation in (('slot-a',4),('slot-b',3))]}
            write_policy = policy | {'lineage_checkpoint':publication}
            digest = preview['proposal_sha256']
            if deny_job5_reader:
                namespace = job5_checkpoint_namespace(checkpoint)
                guard_path = path.with_name('reader-denial.json')
                cow.write(guard_path,write_policy)
                result = subprocess.run(['/bin/rauc-trial-lab','--prepare-config-checkpoint',guard_path],
                    check=False,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=35)
                cow.require(result.returncode == 1 and not result.stdout and len(result.stderr) <= 4096 and result.stderr.endswith(
                    b'RAUC installed trial LAB: COW checkpoint reader floor on both retained slots\n'),
                    'B5 fixture must fail at the retained slot reader floor')
                cow.require(job5_checkpoint_namespace(checkpoint) == namespace and successor_quota_state(4) == before and
                            root('--inspect-config-retention',policy,'readback.json') == report,
                            'B5 reader denial changed protected state')
                return retained | {'job5_rollover_preview':preview,'protected_sha256':before,
                                   'checkpoint_files':namespace}
            for command, event, expected in (
                    ('prepare','prepared',{'generation':2}),
                    ('publish','published',{'revision':2,'changed':True}),
                    ('reclaim','reclaimed',{'revision':2,'reservations':2,'archives':2,'manager_registry_rollover':True})):
                response = root(f'--{command}-config-checkpoint',write_policy,'publication.json')
                cow.require(response == expected | {'event':f'config_lineage_checkpoint_{event}',
                            'sha256':digest,'production_admission':False}, 'exact Root B5 rollover response')
            report = root('--inspect-config-retention',policy,'readback.json')
            after = successor_root_inventory(report,predecessor)
            selected, manager = report['lineage_checkpoint'], report['manager_registry']
            protected = successor_quota_state(4)
            cow.require(selected['status'] == 'verified' and selected['sha256'] == digest and
                        selected['revision'] == selected['generation'] == 2 and selected['format_version'] == 3 and
                        selected['journal_replay_verified'] is True and selected['last_good_sha256'] == preview['boundary_last_good_sha256'] and
                        report['job5_rolling'] == {'last_good_sha256':preview['active_last_good_sha256'],
                                                   'rollover_checkpoint_sha256':digest} and
                        manager['format_version'] == 3 and manager['rollover_pending'] == manager['staged_entries'] == 0 and
                        after['registry_revision'] > retained['registry_revision'] and not after['new_reservation_blockers'] and
                        all(after[key] == retained[key] for key in ('slots','metadata_reservation_id','record_reservation_id')) and
                        all(after['archive_counts'][slot] == {'entries':count['entries']-1,'quota':count['quota']}
                            for slot,count in retained['archive_counts'].items()) and
                        {row['generation'] for row in report['record_jobs']} == {3,4} and
                        protected['lineage'] == digest and protected['registry'] != before['registry'] and
                        all(protected[name] == before[name] for name in ('selection','context','head','nor_sector')),
                        'B5 Root readback must preserve the live suffix, slots and NOR')
            return after | {'job5_rollover':{'proposal':preview,'checkpoint':str(checkpoint),
                'archive_counts_before':retained['archive_counts'],'registry_revision_before':retained['registry_revision'],
                'retired_generations':[1,2], 'retained_generations':[3,4], 'protected_before':before}}
        return retained


def job5_checkpoint_namespace(checkpoint):
    from gateway_persistence_test import witness_file

    files = {}
    limits = {'active.json':1024,'active.next':1024,'lineage-a.json':512*1024,'lineage-b.json':512*1024}
    for path in sorted(checkpoint.iterdir()):
        info = path.lstat()
        cow.require(stat.S_ISREG(info.st_mode) and info.st_uid == 0 and info.st_nlink == 1 and
                    not info.st_mode & 0o022, 'B5 checkpoint file identity')
        if path.name == 'owner.lock':
            cow.require(info.st_size == 0, 'B5 checkpoint owner lock must be empty')
            data = b''
        else:
            cow.require(path.name in limits, 'unexpected file in B5 checkpoint namespace')
            data = witness_file(path,limits[path.name])
        files[path.name] = {'device':info.st_dev,'inode':info.st_ino,
                            'bytes':info.st_size,'sha256':hashlib.sha256(data).hexdigest()}
    cow.require({'owner.lock','active.json'} <= files.keys(),'B5 requires the committed v2 checkpoint namespace')
    return files


def successor_quota_state(generation):
    from gateway_persistence_test import witness_file

    root = cow.ROOT
    reserve = json.loads(witness_file(root/f'job-{generation}'/'reserve.json',8192))
    health_root = Path(reserve['records']['health_window_root'])
    cow.require(health_root.parent == root/'health-windows' and health_root.resolve() == health_root,
                'protected predecessor health root')
    files = {'selection':(root/'selection/selection.json',128*1024,0),
             'context':(root/'context/install-context.json',128*1024,0),
             'registry':(root/'manager/registry/registry.json',256*1024,21001),
             'head':(health_root/'head.bin',4096,0)}
    state = {key:hashlib.sha256(witness_file(path,maximum,uid)).hexdigest()
             for key,(path,maximum,uid) in files.items()}
    if generation in (4, 5):
        checkpoint = json.loads(witness_file(root/'lineage/active.json',1024,0))
        bank = checkpoint['bank']
        cow.require(type(bank) is int and bank in (0,1), 'B5 lineage active bank')
        selected = root/'lineage'/('lineage-a.json' if bank == 0 else 'lineage-b.json')
        state['lineage'] = hashlib.sha256(witness_file(selected,512*1024,0)).hexdigest()
        cow.require(state['lineage'] == checkpoint['sha256'],'B5 lineage active bank digest')
    config = Path('/etc/fw_env.config')
    cow.require(config.read_text() == '/dev/mtd0 0x4000000 0x4000 0x40000\n', 'signed quota NOR layout')
    fd = os.open('/dev/mtd0',os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        cow.require(stat.S_ISCHR(os.fstat(fd).st_mode), 'quota NOR character device')
        sector = bytearray()
        while len(sector) < 0x40000:
            part = os.pread(fd,0x40000-len(sector),0x4000000+len(sector))
            cow.require(part, 'complete quota NOR erase sector')
            sector.extend(part)
    finally:
        os.close(fd)
    return state | {'nor_sector':hashlib.sha256(sector).hexdigest()}


def inspect_successor_quota(scenario, observed):
    cow.require(set(scenario) == {'mode','job','predecessor'} and scenario['mode'] == 'successor-quota' and
                type(scenario['job']) is int and 2 <= scenario['job'] <= 5, 'explicit successor quota scenario')
    generation = scenario['job']
    predecessor = scenario['predecessor']
    source, target = ('A','B') if generation % 2 else ('B','A')
    cow.require(predecessor['generation'] == generation-1 and
                observed['actual_boot_issuer'] is True and observed['slot'] == source == predecessor['slot'] and
                observed['boot'].replace('-','') != predecessor['boot'] and
                observed['config_branch'] == predecessor['config_branch'], 'fresh verified source for quota probe')
    workspace = cow.ROOT/f'job-{generation}'
    cow.require(not workspace.exists() and not workspace.is_symlink(), 'quota probe requires an unused job namespace')
    before = successor_quota_state(generation-1)
    preview = {'preview_job5':True} if generation == 5 else {'preview_factory':generation == 3}
    retained = inspect_successor_root(predecessor,**preview)
    blockers = retained['new_reservation_blockers']
    cow.require(blockers and set(blockers) <= {'installed_archive_quota','metadata_quota','record_quota','journal_quota'},
                'quota probe requires actual Root quota blockers')
    cow.require(inspect_successor_root(predecessor,**preview) == retained and
                successor_quota_state(generation-1) == before and
                not workspace.exists() and not workspace.is_symlink(), 'quota probe changed protected state')
    cow.emit('rl09_cow_successor_quota_blocked',job=generation,predecessor_job=predecessor['job'],
        boot=observed['boot'],slot=source,target_slot=target,retained=retained,protected_sha256=before,
        protected_state_unchanged=True,root_reserve_called=False,production_admission=False)


def inspect_job5_reader_v2(scenario, observed):
    from gateway_persistence_test import witness_file

    cow.require(set(scenario) == {'mode','job','predecessor','reader_sha256'} and
                scenario['mode'] == 'job5-reader-v2' and scenario['job'] == 5,'explicit B5 reader denial scenario')
    prior = scenario['predecessor']
    cow.require(prior['generation'] == 4 and observed['slot'] == prior['slot'] == 'A' and
                observed['actual_boot_issuer'] is True and observed['boot'].replace('-','') != prior['boot'] and
                observed['config_branch'] == prior['config_branch'],'B5 reader denial needs the fresh retained A4 boot')
    reader = hashlib.sha256(witness_file(Path('/bin/rauc-health-owner-lab'),32*1024*1024)).hexdigest()
    cow.require(reader == scenario['reader_sha256'],'B5 reader denial must run on the signed A4 v2 fixture')
    workspace = cow.ROOT/'job-5'
    cow.require(not workspace.exists() and not workspace.is_symlink(),'B5 job namespace must be unused')
    retained = inspect_successor_root(prior,deny_job5_reader=True)
    cow.require(not workspace.exists() and not workspace.is_symlink(),'B5 reader denial created a job')
    cow.emit('rl09_cow_job5_reader_v2_denied',job=5,predecessor_job=prior['job'],slot='A',boot=observed['boot'],
             reader_sha256=reader,denial='retained_reader_floor',prepared=False,root_reserve_called=False,
             protected_state_unchanged=True,retained=retained,production_admission=False)


def inspect_successor_source(request, observed, *, reclaim_factory=False, reclaim_job5=False):
    from gateway_persistence_test import stop
    from gateway_update import UpdateClient, admission, verify_config_inventory

    cow.require(set(request) == {'mode', 'job', 'predecessor'} and request['mode'] == 'successor-source' and
                type(request['job']) is int and 2 <= request['job'] <= 5 and
                request['predecessor']['generation'] == request['job'] - 1,
                'explicit successor source probe')
    previous = request['predecessor']
    cow.require(observed['slot'] == previous['slot'] and observed['config_branch'] == previous['config_branch'],
                'successor source selection changed before service startup')
    retained = inspect_successor_root(previous, reclaim_factory=reclaim_factory, reclaim_job5=reclaim_job5)
    startup = json.loads((cow.ROOT/'manager-startup.json').read_text())
    supervisor = Path('/payload/sbk-edge-supervisor.py')
    updater = '/bin/sbk-edge-update-lab'

    def inspect(info, start):
        gateway, _ = launch(info, start, supervisor, reset=True,
            provision_script=Path('/lab/packaging/service/sbk-edge-provision.py'),
            health_reporting=True, time_service=True, update_lab=updater, cow_startup=startup)
        try:
            state = gateway.wait(lambda rows: rows.get('connector', {}).get('ready') and
                                 gateway.health().get('trial_candidate') is True, timeout=90)
            settings = {'schema_version':1, 'hardware':str(info['catalog_hardware']),
                        'endpoint':str(info['catalog_endpoint']), 'keys':str(info['catalog_keys'])}
            with tempfile.TemporaryDirectory(prefix='sbk-successor-catalog-', dir='/run') as transient:
                client = UpdateClient(updater, transient, admission(state, cow.sha(updater)), supervisor,
                                      settings, info['catalog_credentials'])
                try:
                    ready = client.start(enroll=True)
                    cow.require(ready['storage_catalog_enabled'] is True, 'live Manager catalog enabled')
                    deadline = time.monotonic() + 8
                    while True:
                        remaining = deadline - time.monotonic()
                        cow.require(remaining > 0, 'live successor catalog deadline')
                        catalog = client.send('manager-catalog', event='update_manager_catalog', timeout=remaining)
                        now_ns = time.monotonic_ns()
                        if catalog['ready'] and catalog['valid_until_ns'] > now_ns and time.monotonic() < deadline:
                            source = successor_catalog_source(observed, previous, catalog, now_ns)
                            break
                        gateway.drain(min(0.05, max(0, deadline-time.monotonic())))
                    primary = next(owner for owner in catalog['owners'] if owner['owner'] == 'primary')
                    verify_config_inventory(primary_store(observed['config_branch']), primary)
                finally:
                    client.stop()
        finally:
            stop(gateway)
        return source

    source = service_simulators(inspect)
    cow.emit('rl09_cow_successor_source', job=request['job'], slot=observed['slot'], boot=observed['boot'],
             predecessor_job=previous['job'], source=source, retained=retained, live_manager_catalog_verified=True,
             install_authority=False, production_admission=False)
    return source, retained


def inspect_job5_cold(request, observed):
    from gateway_persistence_test import read_cow_witness, service_credential_proof, stop

    cow.require(set(request) == {'mode','job','predecessor','protected','pre_ota_services'} and
                request['mode'] == 'job5-cold' and type(request['job']) is int and request['job'] == 5,
                'explicit B5 cold readback scenario')
    previous = request['predecessor']
    cow.require(previous['generation'] == 5 and observed['actual_boot_issuer'] is True and
                observed['slot'] == previous['slot'] == 'B' and
                observed['config_branch'] == previous['config_branch'] and
                observed['boot'].replace('-','') != previous['boot'], 'fresh selected B5 boot')
    before = successor_quota_state(5)
    cow.require({key:value for key,value in before.items() if key != 'nor_sector'} == request['protected'],
                'cold B5 changed the persisted confirmation or release')
    retained = inspect_successor_root(previous,job5_cold=True)
    cow.require(retained['lineage_sha256'] == before['lineage'] and retained['registry_sha256'] == before['registry'] and
                retained['release_operation'] == hashlib.sha256(('rl09-release-source:'+previous['job']).encode()).hexdigest()[:32],
                'cold B5 Root readback differs from the protected state')

    scope = request['pre_ota_services']
    cow.require(set(scope) == {'witness_sha256','source_boot','profile_sha256','predecessor_cursor','predecessor_sequence'} and
                scope['profile_sha256'] == cow.sha(Path(cow.FIXTURES)/'lab-2eth.hardware.json') and
                scope['source_boot'] != observed['boot'], 'cold B5 pre-OTA witness scope')
    witness = read_cow_witness(DATA_WITNESS,scope['witness_sha256'],job=1,source_boot=scope['source_boot'],
                               profile_sha256=scope['profile_sha256'])
    cow.require(service_credential_proof(SERVICE_ROOT/'deployment') == witness['credentials'],
                'cold B5 credentials must exist before starting services')
    startup = json.loads((cow.ROOT/'manager-startup.json').read_text())

    def readback(info, start):
        gateway, _ = launch(info,start,Path('/payload/sbk-edge-supervisor.py'),reset=True,
            provision_script=Path('/lab/packaging/service/sbk-edge-provision.py'),health_reporting=True,
            time_service=True,update_lab='/bin/sbk-edge-update-lab',cow_startup=startup)
        try:
            gateway.wait(lambda rows: rows.get('connector', {}).get('ready') and
                         gateway.health().get('trial_candidate') is True,timeout=90)
            runtime_status = json.loads(gateway.state.read_text())
        finally:
            stop(gateway)
        # Read the durable archive after its writer has exited and been reaped.
        data = verify_pre_ota_services(observed,witness,runtime_status)
        verify_successor_archive_progress(data,scope['predecessor_cursor'],scope['predecessor_sequence'])
        return data

    data = service_simulators(readback)
    cow.require(successor_quota_state(5) == before,'cold B5 service readback changed control state')
    cow.emit('rl09_cow_verified_pre_ota_services',job=5,boot=observed['boot'],slot='B',
             witness_sha256=scope['witness_sha256'],profile_sha256=scope['profile_sha256'],
             **data,production_admission=False)
    cow.emit('rl09_cow_job5_cold_readback',generation=5,job=previous['job'],boot=observed['boot'],slot='B',
             retained=retained,protected_sha256=before,effect_dispatches=0,production_admission=False)


def seed_pre_ota_services(observed):
    from gateway_persistence_test import (archive_lineage_proof, archive_sample_proof, archive_state, await_iec104_live_telemetry,
                                          committed_service_config, publish_cow_witness, save_time,
                                          service_credential_proof, stop)
    from nb03_iec104_master import Peer

    cow.require(observed['slot'] == 'A' and not DATA_WITNESS.exists() and not SERVICE_ROOT.exists(),
                'fresh pre-OTA service seed on the signed source')
    startup = json.loads((cow.ROOT/'manager-startup.json').read_text())
    supervisor = Path('/payload/sbk-edge-supervisor.py')

    def seed(info, start):
        gateway, _ = launch(info,start,supervisor,reset=True,provision_script=Path('/lab/packaging/service/sbk-edge-provision.py'),
            health_reporting=True,time_service=True,update_lab='/bin/sbk-edge-update-lab',cow_startup=startup)
        try:
            gateway.wait(lambda state: state.get('connector', {}).get('ready'), timeout=90)
            before = gateway.command('manager', 'polling-status', 'polling_status', timeout=20)
            cow.require(before['revision'] == 1, 'fresh pre-OTA polling owner')
            candidate = SERVICE_ROOT/'pre-ota-polling.json'
            polling = json.loads(Path(startup['polling_factory']).read_text())
            cow.write(candidate,polling | {'poll_interval_ms': 350},0o644)
            saved = gateway.command('manager','save-polling '+json.dumps({'path':str(candidate),'expected_revision':1}), 'polling_saved',timeout=20)
            cow.require(saved['saved'] and saved['revision']==2, 'durable pre-OTA polling save')
            gateway.wait(lambda state: state.get('runtime', {}).get('status', {}).get('active_revision') == 2, timeout=90)
            time_policy = gateway.command('manager','time-policy-status','time_policy_status',timeout=20)
            applied = save_time(gateway,info,time_policy,600,'1'*32)
            connector = json.loads(info['connector_settings'].read_text())['iec104']
            endpoint = (connector['address'], info['port'])
            cow.require(connector['profile']=='evn.2026-v1' and connector['common_address']==4660,
                        'pre-OTA IEC104 profile binding')
            await_iec104_live_telemetry(gateway, endpoint, connector['common_address'])
            deadline = time.monotonic() + 75
            while True:
                archive = gateway.command('connector','{"mode":"iec104_archive_stats"}','iec104_archive_stats',timeout=20)
                cow.require(archive['faults'] == 0 and time.monotonic() < deadline, 'pre-OTA Connector archive readback')
                if archive['records'] >= 4:
                    break
            replay = connector['archive']['replay_address']
            with socket.create_connection(endpoint,timeout=8,source_address=(replay,0)) as client:
                peer = Peer(client)
                peer.set_started(True)
                peer.asdu(1,36)
                peer.set_started(False)
            while True:
                archive = gateway.command('connector','{"mode":"iec104_archive_stats"}','iec104_archive_stats',timeout=20)
                cow.require(archive['faults'] == 0 and time.monotonic() < deadline, 'pre-OTA Connector ACK readback')
                if archive['cursor'] > 0:
                    break
        finally:
            stop(gateway)
        deployment = info['deployment_root']
        station, rows = archive_state(deployment/'archive/evn.db',through_sequence=archive['last_sequence'])
        durable_time = committed_service_config(info['time_policy_store'], binding=TIME_POLICY_BINDING)
        durable_polling = committed_service_config(Path(startup['polling_store']), binding=POLLING_BINDING)
        primary = committed_service_config(primary_store(observed['config_branch']), binding='local')
        cow.require(durable_time['revision']==applied['revision'] and durable_time['generation']==applied['generation_id'] and
                    durable_polling['revision']==saved['revision'] and station[6]>=archive['cursor']>0 and
                    station[7]>=archive['last_sequence'] and rows[0][0]==archive['last_sequence'],
                    'service preimage agrees with actual owner ACKs')
        witness = {'format':'sbk.edge.qemu.pre-ota-service-witness-v1','job':1,'source_boot':observed['boot'],'source_slot':'A',
            'profile_sha256':cow.sha(Path(cow.FIXTURES)/'lab-2eth.hardware.json'), 'primary':primary,
            'polling':durable_polling,'time':durable_time,'credentials':service_credential_proof(deployment),
            'archive':{'lineage':archive_lineage_proof(station),'cursor':station[6],'sequence':archive['last_sequence'],
                       'rows':[archive_sample_proof(row) for row in rows]},
            'owner_save':{'polling':True,'time':True,'iec104_cursor':True}}
        witness_sha256=publish_cow_witness(DATA_WITNESS,witness)
        cow.emit('rl09_cow_pre_ota_services',job=1,boot=observed['boot'],slot='A',profile_sha256=witness['profile_sha256'],
                 witness_sha256=witness_sha256,rows=len(rows),cursor=station[6],sequence=archive['last_sequence'],
                 polling_revision=durable_polling['revision'],time_revision=durable_time['revision'],production_admission=False)

    service_simulators(seed)


def verify_pre_ota_services(observed, witness, runtime_status, *, fallback=False):
    from gateway_persistence_test import committed_service_config, service_credential_proof, verify_cow_archive

    startup = json.loads((cow.ROOT/'manager-startup.json').read_text())
    deployment = SERVICE_ROOT/'deployment'
    branch = observed['config_branch']
    primary = committed_service_config(primary_store(branch), binding='local')
    expected_version = branch['version']
    expected_format = witness['primary']['store_format'] if fallback else 2
    cow.require(primary['store_format'] == expected_format and primary['documents'] == witness['primary']['documents'] and
                primary['revision'] == int(expected_version['revision']) and
                primary['epoch'] == expected_version['config_epoch'] and primary['generation'] == expected_version['generation_id'],
                'selected Manager branch preserves pre-OTA config/profile documents')
    polling = committed_service_config(Path(startup['polling_store']), binding=POLLING_BINDING)
    time_policy = committed_service_config(deployment/'time-store', binding=TIME_POLICY_BINDING)
    cow.require(polling == witness['polling'] and time_policy == witness['time'] and
                runtime_status['services']['runtime']['status']['active_revision'] == polling['revision'],
                'reopened service stores and applied polling revision')
    archive = verify_cow_archive(deployment/'archive/evn.db',witness['archive'])
    cow.require(service_credential_proof(deployment) == witness['credentials'], 'pre-OTA credential and identity preserved')
    return {'primary_revision':primary['revision'],'primary_store_format':primary['store_format'],
             'polling_revision':polling['revision'],'time_revision':time_policy['revision'],
            'rows':archive['rows'],'cursor':archive['cursor'],'sequence':archive['sequence'],
            'credentials_preserved':True,'credential_values_exported':False}


def verify_successor_archive_progress(data, cursor, sequence):
    current_cursor, current_sequence = (data[key] for key in ('cursor','sequence'))
    cow.require(all(type(value) is int for value in (current_cursor,current_sequence,cursor,sequence)) and
                0 < cursor <= sequence and cursor <= current_cursor <= current_sequence and
                sequence <= current_sequence,
                'successor archive cursor or sequence regressed')


def health_window_policy(catalog, identity, reserve, installed_trust):
    records = reserve.get('records')
    cow.require(isinstance(records, dict), 'reserved health window records')
    root = records.get('health_window_root')
    root_path = Path(root) if isinstance(root, str) else Path()
    cow.require(isinstance(root, str) and root_path.is_absolute() and '..' not in root_path.parts and
                str(root_path) == root, 'absolute reserved health window')
    cow.require(set(reserve) >= {'plan_path', 'metadata', 'records', 'installed_trust'},
                'complete rolling health reservation')
    trust_path = Path(installed_trust) if isinstance(installed_trust, str) else Path()
    cow.require(isinstance(installed_trust, str) and trust_path.is_absolute() and
                '..' not in trust_path.parts and str(trust_path) == installed_trust,
                'absolute postboot installed trust')
    return {'format': 'sbk.edge.qemu.health-window-owner', 'version': 2, 'catalog': catalog,
        'identity': identity, 'plan_path': reserve['plan_path'], 'metadata': reserve['metadata'],
        'records': records, 'installed_trust': installed_trust, 'health_window_root': root,
        'mount_namespace': 'inherited-private-lab'}


def validate_health_window_inspection(value, slot, generation):
    fields = {'event', 'version', 'generation', 'boot', 'slot', 'storage_revision', 'health_revision',
              'pending', 'recovery_only', 'effect_dispatches', 'production_admission'}
    cow.require(isinstance(value, dict) and set(value) == fields, 'exact rolling health inspection fields')
    boot = value['boot']
    cow.require(value['event'] == 'uboot_health_window_inspected' and type(value['version']) is int and
        value['version'] == 1 and type(value['generation']) is int and value['generation'] == generation and
        isinstance(boot, str) and len(boot) == 32 and all(character in '0123456789abcdef' for character in boot) and
        value['slot'] == slot and type(value['storage_revision']) is int and value['storage_revision'] > 0 and
        type(value['health_revision']) is int and value['health_revision'] > 0 and value['pending'] is False and
        value['recovery_only'] is False and type(value['effect_dispatches']) is int and
        value['effect_dispatches'] == 0 and
        value['production_admission'] is False, 'committed rolling health inspection')
    return value


def inspect_health_window(work, health, confirmed, deadline):
    fields = ('format', 'version', 'catalog', 'plan_path', 'metadata', 'records',
              'installed_trust', 'health_window_root', 'mount_namespace')
    cow.require(set(health) == set(fields) | {'identity'} and
                health['format'] == 'sbk.edge.qemu.health-window-owner' and
                type(health['version']) is int and health['version'] == 2 and
                health['mount_namespace'] == 'inherited-private-lab', 'foreground rolling health policy')
    # The read-only actor has its own v1 contract and receives no requester identity.
    policy = {key: health[key] for key in fields}
    policy['version'] = 1
    path = Path(work) / 'health-window-inspect.json'
    cow.write(path, policy)
    remaining = deadline - time.monotonic()
    cow.require(remaining > 0, 'rolling health inspection deadline')
    result = subprocess.run(['/bin/rauc-health-owner-lab', '--inspect-config-window', str(path)],
        check=True, timeout=min(60, remaining), stdout=subprocess.PIPE, text=True)
    cow.require(len(result.stdout) <= 4096, 'bounded rolling health inspection output')
    rows = [json.loads(line) for line in result.stdout.splitlines() if line]
    cow.require(len(rows) == 1, 'single rolling health inspection result')
    value = validate_health_window_inspection(rows[0], confirmed['slot'], confirmed['generation'])
    cow.require(value['boot'] == confirmed['boot'], 'rolling health inspection current boot')
    return {**confirmed, 'storage_revision': value['storage_revision'], 'health_revision': value['health_revision']}


def confirm_target(scenario, observed):
    base = {name: value for name,value in scenario.items()
            if name not in ('pre_ota_services','rl10_cloud_outage','rl10_t08_dependency')}
    cloud = scenario.get('rl10_cloud_outage', False)
    dependency = scenario.get('rl10_t08_dependency')
    cow.require(type(cloud) is bool and (not cloud or base == {'mode':'target-health','job':1}),
                'Cloud outage must be a separate B1 target-health fixture')
    if dependency is not None:
        cow.require(dependency in ('vpn','modbus') and not cloud and base == {'mode':'target-health','job':1} and
                    observed['slot']=='B' and 'rl10_polling_profile_sha256' in observed and
                    Path('/etc/sbk-rl10-t08-artifacts.json').is_file(), 'signed B1 dependency fixture required')
    data_scope = scenario.get('pre_ota_services')
    successor_fallback = base.get('mode') == 'successor-fallback-health'
    successor = successor_fallback or base.get('mode') == 'successor-target-health'
    plan = cow.successor_target_plan(base, fallback=successor_fallback) if successor else None
    generation, job = (base['job'], plan['job_id']) if successor else (1, 'b'*32)
    cold=base=={'mode':'confirmed-cold-health','job':1}
    fallback=successor_fallback or base=={'mode':'fallback-health','job':1}
    existing=cold or (fallback and not successor)
    cow.require(successor or existing or base=={'mode':'target-health','job':1}, 'explicit COW health scenario')
    cow.require(os.geteuid()==0 and os.uname().machine=='aarch64', 'QEMU ARM64 health fixture')
    reserved_source, reserved_target = cow.successor_slots(generation) if successor else ('A','B')
    expected_slot = reserved_source if fallback else reserved_target
    cow.require(observed['slot']==expected_slot and observed['config_branch'] is not None,
                'actual selected COW Manager')
    root=cow.ROOT
    work=root/f'job-{generation}'
    factory=json.loads((root/'factory.json').read_text())
    startup=json.loads((root/'manager-startup.json').read_text())
    reserve=json.loads((work/'reserve.json').read_text())
    postboot_trust_path=work/'postboot-root-trust.json'
    installed_trust=json.loads(Path(reserve['installed_trust']).read_text())
    slot_rows=installed_trust.get('slots')
    source_name, target_name = ('slot-'+slot.lower() for slot in (reserved_source,reserved_target))
    reservation_roots={source_name:'/',target_name:'/run/sbk/slots/'+target_name}
    cow.require(installed_trust.get('format')=='sbk.edge.installed-trust' and
        installed_trust.get('format_version')==2 and isinstance(slot_rows,list) and
        {row.get('slot'):row.get('component_root') for row in slot_rows}==reservation_roots,
        'source reservation keeps its installed v2 slot roots')
    active_slot='slot-'+observed['slot'].lower()
    cow.require(active_slot in ('slot-a','slot-b'), 'active health slot')
    inactive_slot='slot-b' if active_slot=='slot-a' else 'slot-a'
    runtime_root=Path('/run/sbk')
    mount_root=runtime_root/'slots'
    for path in (runtime_root,mount_root):
        stamp=path.lstat()
        cow.require(stat.S_ISDIR(stamp.st_mode) and stamp.st_uid==0 and stamp.st_gid==0 and
            stat.S_IMODE(stamp.st_mode)==0o755 and path.stat().st_dev==Path('/run').stat().st_dev,
            'root-owned runtime slot mount parent')
    cow.require({path.name for path in mount_root.iterdir()}=={inactive_slot},
        'only the inactive slot mountpoint is provisioned')
    inactive_mount=mount_root/inactive_slot
    stamp=inactive_mount.lstat()
    cow.require(stat.S_ISDIR(stamp.st_mode) and stamp.st_uid==0 and stamp.st_gid==0 and
        stat.S_IMODE(stamp.st_mode)==0o755 and inactive_mount.stat().st_dev==Path('/run').stat().st_dev and
        not any(inactive_mount.iterdir()),'empty trusted inactive slot mountpoint')
    registry=json.loads((root/'manager/registry/registry.json').read_text())
    registry_bytes=(root/'manager/registry/registry.json').read_bytes()
    registry_revision = base['registry_revision'] if successor else 5 if existing else 4
    cow.require(registry['revision']==str(registry_revision) and
                (registry['maintenance']['release'] is not None)==existing, 'health source hold/release preimage')
    if successor:
        hold = registry['maintenance']
        health_root = root/'health-windows'
        health_roots = {str(health_root/f'job-{generation}')}
        if successor_fallback:
            health_roots.add(str(health_root/('b8-fifth-'+job)))
        cow.require(reserve['plan_path'] == str(work/'plan.json') and
                    reserve['records']['health_window_root'] in health_roots and
                    all(hold.get(key) == value for key,value in {'job_id':job,'operation_id':plan['operation_id'],
                        'plan_sha256':base['plan_sha256'],'branch_id':plan['source']['branch_id'],
                        'expected':plan['source']['expected'],'reset_epoch':registry['reset_epoch'],
                        'reset_generation':registry['reset_generation']}.items()), 'successor health requires its own Root hold')
    releases=json.loads(Path('/payload/releases.json').read_text())['releases']
    release=releases[reserved_target+str(generation)]
    supervisor=runpy.run_path('/payload/sbk-edge-supervisor.py')
    supervisor_file=Path('/payload/sbk-edge-supervisor.py')
    service_root=SERVICE_ROOT
    witness=None
    if data_scope is not None:
        from gateway_persistence_test import read_cow_witness, service_credential_proof
        fields = {'witness_sha256','source_boot','profile_sha256'}
        if successor:
            fields.update(('predecessor_cursor','predecessor_sequence'))
        cow.require(isinstance(data_scope,dict) and set(data_scope)==fields,
                    'explicit pre-OTA witness scope')
        profile_sha256=cow.sha(Path(cow.FIXTURES)/'lab-2eth.hardware.json')
        cow.require(data_scope['profile_sha256']==profile_sha256 and data_scope['source_boot']!=observed['boot'],
                    'post-OTA boot and hardware fixture binding')
        witness=read_cow_witness(DATA_WITNESS,data_scope['witness_sha256'],job=1,
            source_boot=data_scope['source_boot'],profile_sha256=profile_sha256)
        if successor:
            verify_successor_archive_progress({'cursor':data_scope['predecessor_cursor'],
                'sequence':data_scope['predecessor_sequence']},witness['archive']['cursor'],witness['archive']['sequence'])
        cow.require(service_credential_proof(service_root/'deployment')==witness['credentials'],
                    'service provisioning cannot recreate a missing pre-OTA credential')
    credentials={}
    if existing:
        cow.require(service_root.is_dir() and not service_root.is_symlink(), 'existing cold health services')
        for directory in (service_root,root/'manager/keys'):
            for path in directory.rglob('*.secret'):
                cow.require(path.is_file() and not path.is_symlink() and path.stat().st_size<=4096,
                            'bounded existing service credential')
                credentials[path]=cow.sha(path)
                cow.require(len(credentials)<=64,'service credential count')
        cow.require(len(credentials)>=8,'persistent service credential set')
    def report_outage(witness):
        cow.emit('rl10_t08_dependency_down', boot=observed['boot'].replace('-',''), slot='B', job=job,
                 dependency=dependency, polling_profile_sha256=observed['rl10_polling_profile_sha256'], **witness)

    def compose(info,start):
        if cloud:
            from gateway_ota_trial_faults import cloud_outage
            cloud_outage(observed)
        deployment,status=prepare_services(info,supervisor_file,reset=True,
            provision_script=Path('/lab/packaging/service/sbk-edge-provision.py'),
            health_reporting=True,time_service=True,update_lab='/bin/sbk-edge-update-lab',cow_startup=startup)
        if dependency == 'modbus':
            from gateway_ota_trial_faults import optional_field_outage
            from gateway_persistence_test import stop
            gateway = Gateway(start(sys.executable,'-B',supervisor_file,'--cow-run-services',deployment),status)
            try:
                modbus_observation = optional_field_outage(gateway,info,'/bin/gateway-tcp-simulator',simulator_port=15020)
            finally:
                stop(gateway)
            status.unlink()
            report_outage(modbus_observation)
        current_trust=json.loads((root/'manager-trust.json').read_text())
        current_slot='slot-'+observed['slot'].lower()
        cow.require(current_slot in ('slot-a','slot-b'), 'postboot active slot')
        inactive='slot-b' if current_slot=='slot-a' else 'slot-a'
        cow.require(current_trust.get('format')=='sbk.edge.installed-trust' and
            current_trust.get('format_version')==2 and isinstance(current_trust.get('slots'),list) and
            {row.get('slot'):row.get('component_root') for row in current_trust['slots']}==
                {current_slot:'/',inactive:'/run/sbk/slots/'+inactive},
            'postboot installed trust matches the current boot')
        current_trust['candidate_stage']=str((work if successor else root)/'candidate')
        cow.write(postboot_trust_path,current_trust)
        catalog={'schema_version':3,'hardware':str(info['catalog_hardware']),
            'endpoint':str(info['catalog_endpoint']),'keys':str(info['catalog_keys']),
            'startup':{'root':str(service_root),'files':{'manager':'manager.json','runtime':'runtime.json','connector':'connector.json'},
                'supervisor':{'root':str(service_root),'path':status.name}}}
        health=health_window_policy(catalog,
            {key:info['catalog_credentials'][key] for key in ('uid','gid')}, reserve, str(postboot_trust_path))
        cow.write(work/'target-health.json',health)
        with tempfile.TemporaryDirectory(prefix='sbk-cow-health-',dir='/run') as transient:
            def inspect_trial(binding, deadline):
                verified = inspect_health_window(transient,health,binding,deadline)
                if dependency is not None:
                    from gateway_ota_trial_faults import field_readings
                    remaining = deadline-time.monotonic()
                    cow.require(remaining > 0, 'T08 LAN readback deadline')
                    pcc, production = field_readings(info, timeout=min(remaining,2))
                    cow.require(time.monotonic() < deadline and pcc == (2.5,0) and
                                production[1] == (0x80 if dependency == 'modbus' else 0),
                                'T08 local IEC104 health must survive the dependency outage')
                    cow.emit('rl10_t08_lan_readback', **binding, dependency=dependency,
                             pcc_kw=pcc[0], pcc_quality=pcc[1], production_quality=production[1])
                return verified

            try:
                confirmed=supervisor['confirm_cow_boot'](deployment,status,'/bin/rauc-health-owner-lab',health,
                    job,Path(transient),lambda:False,fallback=fallback,inspect_confirmed=inspect_trial)
            except supervisor['COW_ERRORS']:
                runtime=Path('/run/sbk-root-confirmation')/observed['boot'].replace('-','')
                error_file=runtime/'main.err'
                allowed={'boot_id','clock','update_lab_root','confirmation_channel_unavailable',
                    'confirmation_channel_frame','confirmation_options','ota_trial_health_policy_or_binding',
                    'trial_journal_limits','trial_record_fields','trial_record_integrity','trial_revision',
                    'trial_hex_type','trial_hex_size','trial_hex_digit','trial_integer','trial_json_depth',
                    'trial_duplicate_key','trial_time_policy'}
                reason='missing'
                if error_file.is_file() and not error_file.is_symlink():
                    with error_file.open('rb') as error_stream: raw=error_stream.read(4097)
                    prefix=b'boot confirmation startup failed: '
                    if len(raw)<=4096 and raw.startswith(prefix):
                        code=raw[len(prefix):].strip().decode('ascii',errors='replace')
                        reason=code if code in allowed else 'unclassified'
                    else: reason='unclassified'
                paths=[]
                for path in (Path('/run'),runtime.parent,runtime,runtime/'journal',runtime/'journal/owner.lock'):
                    if path.exists() and not path.is_symlink():
                        stamp=path.stat()
                        paths.append({'name':str(path),'uid':stamp.st_uid,'gid':stamp.st_gid,'mode':oct(stamp.st_mode&0o7777)})
                cow.emit('rl09_cow_main_failure',reason_code=reason,paths=paths,production_admission=False)
                raise
        cow.require(confirmed['slot']==observed['slot'] and confirmed['generation']==generation and
                    confirmed['boot']==observed['boot'].replace('-',''), 'native confirmed target identity')
        if witness is not None:
            data = verify_pre_ota_services(observed,witness,json.loads(status.read_text()),
                                           fallback=fallback and not successor)
            if successor:
                verify_successor_archive_progress(data,data_scope['predecessor_cursor'],data_scope['predecessor_sequence'])
            cow.emit('rl09_cow_verified_pre_ota_services',job=generation,boot=observed['boot'],slot=observed['slot'],
                     witness_sha256=data_scope['witness_sha256'],profile_sha256=data_scope['profile_sha256'],
                     **data,production_admission=False)
        cow.emit('rl09_cow_fallback_healthy' if fallback else 'rl09_cow_target_healthy',
                 **confirmed,production_admission=False)
        # The health owner and all three services have exited before the
        # separate Root writer acquires the one install/journal owner lease.
        os.setgroups([21001])
        version=dict(observed['config_branch']['version'])
        version['revision']=int(version['revision'])
        release_operation = hashlib.sha256(('rl09-release-source:'+job).encode()).hexdigest()[:32] if successor else '3'*32
        scope={'plan_path':reserve['plan_path'],'actor_id':'7'*32,'trace_id':'9'*32,
            'operation':'release_source','operation_id':release_operation,'registry_id':registry['registry_id'],
            'registry_revision':registry_revision,'reset_epoch':registry['reset_epoch'],
            'reset_generation':int(registry['reset_generation']),
            'active_branch_id':observed['config_branch']['branch_id'],'active_version':version}
        activation=json.loads((work/'activate.json').read_text())
        readers={key:value for key,value in activation['manager'].items() if key not in
            ('prepared_secret_key','prepared_public_key','manager_prepared_peer_key')}
        policy={'format':'sbk.edge.rauc-config-fallback-release' if fallback else 'sbk.edge.rauc-config-branch-writer',
            'version':1,'scope':scope,
            'installed_trust':str(work/'postboot-root-trust.json'),
            'candidate':'installed-catalog '+job+' '+release['bundle_sha256']+' '+str(release['bundle_bytes']),
            'metadata':reserve['metadata'],'records':reserve['records'],'manager':readers}
        if fallback:
            policy['confirmation']={key:confirmed[key] for key in ('boot','generation','operation')}
        cow.write(work/'release.json',policy)
        with tempfile.TemporaryDirectory(prefix='sbk-cow-release-',dir='/run') as transient:
            released=supervisor['run_cow_phase']('release-fallback' if fallback else 'release',
                policy,startup,'/bin/rauc-trial-lab',cow.MANAGER,
                Path(transient),lambda:False)
        cow.require(released['state']=='observed' and released['registry_revision']>4 and
                    released.get('production_admission') is False,'native confirmed source release')
        if successor:
            release_record = {'operation_id':release_operation,
                'context':{'actor_id':scope['actor_id'],'trace_id':scope['trace_id'],'source':'service'}}
            released_registry = json.loads((root/'manager/registry/registry.json').read_text())
            cow.require(released['error'] == released['broker_error'] == 0 and
                        released['registry_revision'] == registry_revision + 1 and
                        released_registry == registry | {'revision':str(registry_revision+1),
                            'maintenance':registry['maintenance'] | {'release':release_record}},
                        'successor release only commits its own held source')
        if existing:
            cow.require(released['registry_revision']==5 and
                        (root/'manager/registry/registry.json').read_bytes()==registry_bytes,
                        'reboot observes the original release without a registry write')
            cow.require(all(path.is_file() and not path.is_symlink() and cow.sha(path)==digest
                            for path,digest in credentials.items()), 'cold health service credentials preserved')
            cow.emit('rl09_cow_fallback_credentials' if fallback else 'rl09_cow_cold_credentials',
                     unchanged=True,files=len(credentials),
                     values_exported=False,production_admission=False)
        cow.require(cow.sha(root/'identity.bin')==factory['identity_sha256'] and
                    cow.sha(root/'credential.bin')==factory['credential_sha256'],'target health preserves factory identity')
        cow.emit('rl09_cow_source_released',root_result=released,confirmation=confirmed,
                 identity_preserved=True,credential_preserved=True,production_admission=False)
        if generation == 5:
            cow.emit('rl09_cow_job5_protected_state',job=job,boot=observed['boot'],
                     protected_sha256=successor_quota_state(5),production_admission=False)
        return confirmed

    def with_vpn_outage(info,start):
        from gateway_ota_ipsec_lab import outage
        def wan_check():
            return subprocess.run(['/bin/busybox','ping','-n','-I','192.0.2.15','-c','1','-W','1','192.0.2.2'],
                capture_output=True, timeout=4).returncode == 0

        with outage('/bin/sbk-t08-ip', ['/bin/busybox','ping'], wan_check) as witness:
            report_outage(witness)
            return compose(info,start)

    return service_simulators(with_vpn_outage if dependency == 'vpn' else compose,
        wan_address='192.0.2.15/24' if cloud or dependency == 'vpn' else '192.0.2.2/24')
