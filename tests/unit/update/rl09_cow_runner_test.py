"""Reject unsafe QEMU job replay before touching its images or payload."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import signal
import sqlite3
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import nullcontext
from unittest.mock import Mock, patch
import zlib

RUNNER = Path(__file__).resolve().parents[3]/'tools/qemu/run-rl09-cow-lab.py'


class SignedInstallWatchdog(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(RUNNER.parent))
        try:
            cls.runner = runpy.run_path(str(RUNNER.with_name('run-ota-signed-install-lab.py')))
        finally:
            sys.path.pop(0)

    def test_only_job5_install_waits_past_the_ordinary_host_deadline(self):
        exercise = self.runner['exercise']
        module = exercise.__globals__
        inputs = {'qemu':'qemu', 'firmware':'firmware', 'envstore':'env', 'disks':[],
                  'environment':{}, 'gateway_boot':True}
        for job5, waits in ((False,0),(True,1)):
            with self.subTest(job5=job5), tempfile.TemporaryDirectory() as directory:
                child = Mock(pid=52)
                child.poll.return_value = None
                selector = Mock()
                selector.select.return_value = []
                with patch.object(module['subprocess'],'Popen',return_value=child), \
                     patch.object(module['selectors'],'DefaultSelector',return_value=selector), \
                     patch.object(module['time'],'monotonic',side_effect=[0,901,1501]), \
                     patch.object(module['os'],'killpg') as kill:
                    with self.assertRaisesRegex(TimeoutError,'signed install guest deadline'):
                        exercise(Path(directory),inputs,cold=True,generation=True,job5_install=job5)
                self.assertEqual(selector.select.call_count,waits)
                kill.assert_called_once_with(52,signal.SIGKILL)
                child.wait.assert_called_once_with(timeout=3)
                selector.close.assert_called_once()

    def test_job5_install_override_rejects_a_different_boot_shape(self):
        exercise = self.runner['exercise']
        for options in ({'generation':True},{'cold':True},
                        {'generation':True,'cold':True,'cold_index':2}):
            with self.subTest(options=options), self.assertRaisesRegex(ValueError,'B5 host watchdog'):
                exercise(None,{},job5_install=True,**options)


class B8TransferProvenance(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(RUNNER.parent))
        try:
            runner = runpy.run_path(str(RUNNER))
            cls.stage = staticmethod(runner['stage_b8_transfer'])
            cls.signed_releases = staticmethod(runner['signed_release_set'])
        finally:
            sys.path.pop(0)

    def test_legacy_b8_reader_is_only_allowed_in_the_separate_signed_cohort(self):
        enabled = {'b8_abandonment': True, 'b8_legacy_fallback_fixture': True}
        self.assertEqual(self.signed_releases(enabled), (('A0','A'),('B0','B'),('B1','B'),('A2','A')))
        for settings in (enabled | {'five_job_releases': True}, enabled | {'factory_only': True},
                         enabled | {'b8_abandonment': False}, enabled | {'b8_legacy_fallback_fixture': 1}):
            with self.subTest(settings=settings), self.assertRaisesRegex(ValueError, 'exclusive RL09 signed release set'):
                self.signed_releases(settings)

    def test_requires_exact_hashes_and_regular_files_before_copying(self):
        with tempfile.TemporaryDirectory(dir='/var/tmp') as directory:
            root = Path(directory)
            package = root/'package'
            payload = root/'payload'
            payload.mkdir()
            manifest = package/'transfer-sha256.json'
            hashes = {}
            for name in ('bin/require-ready','bin/sbk-edge-ota-transfer','lib/test.so'):
                path = package/name
                path.parent.mkdir(parents=True,exist_ok=True)
                path.write_text(name)
                path.chmod(0o755)
                hashes[name] = hashlib.sha256(path.read_bytes()).hexdigest()
            manifest.write_text(json.dumps(hashes))
            library = package/'lib/test.so'
            library.write_text('changed')
            with self.assertRaisesRegex(ValueError,'differs from its pin'):
                self.stage(package,payload)
            self.assertFalse((payload/'rl10-ingress-tools').exists())
            library.unlink()
            outside = root/'outside.so'
            outside.write_text('lib/test.so')
            library.symlink_to(outside)
            with self.assertRaisesRegex(ValueError,'private B8 transfer package'):
                self.stage(package,payload)
            library.unlink()
            library.write_bytes(outside.read_bytes())
            self.assertEqual(self.stage(package,payload),hashlib.sha256(manifest.read_bytes()).hexdigest())
            self.assertEqual((payload/'rl10-ingress-tools/lib/test.so').read_bytes(),library.read_bytes())


class ReplayGuard(unittest.TestCase):
    def denied(self, option, events, reason, *, serial=True):
        with tempfile.TemporaryDirectory(prefix='sbk-rl09-replay-', dir='/var/tmp') as directory:
            root = Path(directory)
            (root/'startup-report.json').write_text('{}\n')
            (root/'install-command.json').write_text('[]\n')
            if serial:
                (root/'install-serial.log').write_text(''.join(json.dumps(event)+'\n' for event in events))
            snapshot = {path.name:hashlib.sha256(path.read_bytes()).hexdigest() for path in root.iterdir()}
            result = subprocess.run([sys.executable,'-B',RUNNER,option,root], capture_output=True, text=True, timeout=5)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(reason, result.stderr)
            self.assertEqual(snapshot, {path.name:hashlib.sha256(path.read_bytes()).hexdigest() for path in root.iterdir()})

    def test_ordinary_install_does_not_replay_an_existing_boot(self):
        self.denied('--install-probe', [], 'an install boot was already started')

    def test_target_health_requires_verified_native_install_before_touching_images(self):
        self.denied('--target-health-probe', [], 'verified install and activation required before target health')

    def test_successor_quota_probe_rejects_staging_and_unconfirmed_sources(self):
        with tempfile.TemporaryDirectory(dir='/var/tmp') as directory:
            root = Path(directory)
            source,output = root/'source',root/'quota-fork'
            source.mkdir()
            args = [sys.executable,'-B',RUNNER,'--successor-quota-probe',source,'--successor-output',output]
            for extra, error in (([], 'verified health and release required'),
                                 (['--successor-staged-inputs',source], 'staged inputs require a source, reserve, install or B8 cancellation probe')):
                with self.subTest(extra=extra):
                    result = subprocess.run(args+extra,capture_output=True,text=True,timeout=5)
                    self.assertNotEqual(result.returncode,0)
                    self.assertIn(error,result.stderr)
                    self.assertFalse(output.exists())

    def test_job5_cold_rejects_unconfirmed_sources_before_creating_its_fork(self):
        with tempfile.TemporaryDirectory(dir='/var/tmp') as directory:
            root = Path(directory)
            source,output = root/'source',root/'cold'
            source.mkdir()
            result = subprocess.run([sys.executable,'-B',RUNNER,'--job5-cold-probe',source,'--successor-output',output],
                                    capture_output=True,text=True,timeout=5)
            self.assertNotEqual(result.returncode,0)
            self.assertIn('verified health and release required',result.stderr)
            self.assertFalse(output.exists())

    def test_successor_health_requires_its_install_report_and_never_replays_target_boot(self):
        self.denied('--successor-target-health-probe', [], 'verified install and activation required before target health')
        with tempfile.TemporaryDirectory(dir='/var/tmp') as directory:
            root = Path(directory)
            report = root/'successor-install-report.json'
            report.write_text(json.dumps({'signed_install_tested':True,'activation_tested':True,
                                          'execution_actor_package':None}))
            marker = root/'cold-2-serial.log'
            marker.write_text('preserve failed target boot\n')
            result = subprocess.run([sys.executable,'-B',RUNNER,'--successor-target-health-probe',root],
                                    capture_output=True,text=True,timeout=5)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('target boot already started', result.stderr)
            self.assertEqual(marker.read_text(), 'preserve failed target boot\n')
            self.assertEqual(set(root.iterdir()), {report,marker})

    def test_confirmed_cold_requires_verified_health_and_release_before_copy(self):
        self.confirmed_cold_denied(existing=False)

    def test_confirmed_cold_never_reuses_an_existing_output(self):
        self.confirmed_cold_denied(existing=True)

    def test_fallback_requires_a_verified_confirmed_cold_source(self):
        self.confirmed_cold_denied(existing=False, fallback=True)

    def test_fallback_does_not_replay_or_replace_its_previous_output(self):
        self.confirmed_cold_denied(existing=True, fallback=True)

    def confirmed_cold_denied(self, *, existing, fallback=False):
        with tempfile.TemporaryDirectory(prefix='sbk-rl09-confirmed-cold-',dir='/var/tmp') as directory:
            parent=Path(directory)
            source,output=parent/'confirmed',parent/'cold'
            source.mkdir()
            (source/'state.ext4').write_bytes(b'preserve confirmed source')
            if existing:
                output.mkdir()
                (output/'cold-serial.log').write_text('preserve previous attempt\n')
            def snapshot():
                return {str(path.relative_to(parent)):hashlib.sha256(path.read_bytes()).hexdigest()
                        for path in parent.rglob('*') if path.is_file()}
            before=snapshot()
            result=subprocess.run([sys.executable,'-B',RUNNER,
                                   '--fallback-probe' if fallback else '--confirmed-cold-probe',source,
                                   '--fallback-output' if fallback else '--cold-output',output],
                                  capture_output=True,text=True,timeout=5)
            self.assertNotEqual(result.returncode,0)
            self.assertIn('fresh sibling output required' if existing else
                          'verified confirmed cold health required' if fallback else
                          'verified health and release required',result.stderr)
            self.assertEqual(before,snapshot())
            self.assertEqual(output.exists(),existing)

    def test_retry_requires_complete_prewrite_evidence(self):
        self.denied('--retry-prewrite-probe', [], 'existing bounded preflight evidence required', serial=False)

    def test_retry_refuses_completed_hold_and_later_phases(self):
        for phases in (['reserve','hold'], ['reserve','hold','prepare'], ['reserve','hold','prepare','install']):
            with self.subTest(phases=phases):
                events = [{'event':'config_cow_phase_started','phase':phase} for phase in phases]
                events += [{'event':'config_cow_phase_completed','phase':phase} for phase in phases[:-1]]
                if phases==['reserve','hold']:
                    events.append({'event':'config_cow_phase_completed','phase':'hold'})
                self.denied('--retry-prewrite-probe', events, 'retry is limited to reserve or an uncompleted first hold')


class FaultHistoryGuard(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fixture=runpy.run_path(str(RUNNER.parents[2]/'tests/integration/gateway_cow_fallback.py'))

    def history(self):
        return {'version':1,'boots':[{'boot':'10000000-0000-0000-0000-'+str(index+1).zfill(12),
                'a_left':2,'b_left':2-index,'sector_sha256':'a'*64} for index in range(3)]}

    def test_complete_history_requires_distinct_boots_and_natural_counters(self):
        self.fixture['validate_history'](self.history())
        for change in ('duplicate','skipped','source','boolean','extra'):
            value=self.history()
            if change=='duplicate': value['boots'][1]['boot']=value['boots'][0]['boot']
            elif change=='skipped': value['boots'][1]['b_left']=0
            elif change=='source': value['boots'][2]['a_left']=1
            elif change=='boolean': value['boots'][0]['a_left']=True
            else: value['boots'][0]['healthy']=True
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.fixture['validate_history'](value)

    def test_history_is_bounded_and_rejects_duplicate_json_keys(self):
        value=self.history()
        value['boots'].append(dict(value['boots'][-1]))
        with self.assertRaises(ValueError): self.fixture['validate_history'](value)
        with self.assertRaises(ValueError):
            json.loads('{"version":1,"version":1,"boots":[]}',object_pairs_hook=self.fixture['pairs'])


class FallbackPrimaryGuard(unittest.TestCase):
    def test_exhausted_booted_B_may_have_A_as_next_primary(self):
        for data_enabled in (False, True):
            with self.subTest(data_enabled=data_enabled):
                self.complete_fallback(data_enabled)

    def complete_fallback(self, data_enabled):
        sys.path.insert(0,str(RUNNER.parent))
        try:
            module=runpy.run_path(str(RUNNER))
        finally:
            sys.path.pop(0)
        with tempfile.TemporaryDirectory(prefix='sbk-rl09-primary-',dir='/var/tmp') as directory:
            output=Path(directory)
            images=[{'name':slot,'file':str(output/(slot+'.ext4'))} for slot in ('A','B')]
            for row in images: Path(row['file']).write_bytes(row['name'].encode())
            installed={'images_sha256':{row['name']:hashlib.sha256(Path(row['file']).read_bytes()).hexdigest()
                                        for row in images}}
            installed.update(identity_sha256='1'*64,credential_sha256='2'*64)
            digest = {key:digit*64 for key,digit in (('witness_sha256','3'),('profile_sha256','4'))}
            data = {**digest,'polling_revision':2,'time_revision':2,'cursor':2,'sequence':4}
            seed = {**data,'source_boot':'20000000-0000-0000-0000-000000000000'} if data_enabled else None
            envstore=output/'envstore.img'
            original={'BOOT_ORDER':'B A','BOOT_A_LEFT':'2','BOOT_B_LEFT':'3'}
            prepared={'envstore':str(envstore),'disks':images}
            release={'root_result':{'registry_revision':5}}
            prior={'health':{'boot':'f'*32,'operation':'e'*32,'health_window':{
                'generation':1,'boot':'f'*32,'slot':'B','storage_revision':9,'health_revision':2}},
                'source_release':release}

            class RecordedFaults:
                def exercise(self, *_args, **options):
                    position=options['cold_index']-2
                    boot='20000000-0000-0000-0000-'+str(position+1).zfill(12)
                    compact=boot.replace('-','')
                    values=dict(original,BOOT_B_LEFT=str(max(0,2-position)))
                    operation='d'*32
                    if position==3:
                        values.update(BOOT_ORDER='A B',BOOT_A_LEFT='3',SBK_HEALTH_BOOT=boot,SBK_HEALTH_OP=operation)
                    raw=('\0'.join(key+'='+value for key,value in values.items())+'\0\0').encode().ljust(16380,b'\0')
                    envstore.write_bytes(struct.pack('<I',zlib.crc32(raw))+raw)
                    events=[{'event':'uboot_native_source','boot':compact},
                        {'event':'uboot_env_tools','wrote':False,'counter_write':False},
                        {'event':'uboot_rauc_readonly','status':{'boot_primary':
                            'rootfs.1' if position<2 else 'rootfs.0'},'mark_denied':True,
                         'environment_unchanged':True,'credentials_verified':True}]
                    if position<3:
                        events.append({'event':'rl09_cow_fault_boot','boot':boot,'slot':'B','attempt':position+1,
                                       'native_health_started':False,'effect_dispatches':0})
                        return {'selections':['SBK_BOOT_SELECTION slot=B A=2 B='+str(2-position)],'events':events}
                    selected={'boot':boot,'slot':'A'}
                    events.append(dict(selected,event='rl09_cow_startup',identity_sha256=installed['identity_sha256'],
                                       credential_sha256=installed['credential_sha256']))
                    events.extend(dict(selected,event=event) for event in ('rl09_cow_fallback_boot','rl09_cow_boot_complete'))
                    events.extend([
                        {'event':'rl09_cow_fallback_healthy','boot':compact,'generation':1,'operation':operation,
                         'root_result':{'effect_dispatches':1,'updater_pid':20},'updater_receipt':{'reason':12,'owner_updater_pid':20},
                         'health_window':{'boot':compact,'slot':'A','generation':1,'storage_revision':13,'health_revision':3}},
                        dict(release,event='rl09_cow_source_released'),
                        {'event':'rl09_cow_fallback_credentials','unchanged':True,'values_exported':False}])
                    if seed is not None:
                        events.append({**data,'event':'rl09_cow_verified_pre_ota_services','boot':boot,'slot':'A','job':1,
                                       'primary_revision':1,'rows':4,'credentials_preserved':True,
                                       'credential_values_exported':False,'production_admission':False})
                    return {'selections':['SBK_BOOT_SELECTION slot=A A=1 B=0'],'events':events}

            module['fallback_sequence'](output,prepared,RecordedFaults(),prior,installed,original,seed=seed)
            self.assertTrue((output/'fallback-fault-3.json').is_file())
            report=json.loads((output/'fallback-report.json').read_text())
            self.assertTrue(report['source_fallback_health_tested'])
            self.assertEqual(report['pre_ota_persistent_stores_preservation_tested'],data_enabled)


class RollingHealthFixtureContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        integration = RUNNER.parents[2]/'tests/integration'
        sys.path[:0] = [str(integration), str(RUNNER.parent)]
        try:
            cls.health = runpy.run_path(str(integration/'gateway_cow_health.py'))
            cls.runner = runpy.run_path(str(RUNNER))
        finally:
            del sys.path[:2]

    def reserve(self, root='/state/cow/health-windows/job-b'):
        return {'plan_path':'/state/cow/job-1/plan.json', 'metadata':{'reservation_id':'1'*32},
            'records':{'root':'/state/cow/record-jobs','reservation_id':'2'*32,
                       'generic_count':32,'health_window_root':root},
            'installed_trust':'/state/cow/root-trust.json'}

    def test_b8_rollback_binds_signed_reader_index_boot_and_no_effect(self):
        read = self.runner['b8_rollback_observation']
        boot='20000000-0000-0000-0000-000000000001'
        readers={'root_sha256':'a'*64,'manager_sha256':'b'*64}
        selection='SBK_BOOT_SELECTION slot=B A=2 B=0'
        startup={'event':'rl09_cow_startup','slot':'B','boot':boot,'b8_readers':readers,
                 'b8_index_sha256':'c'*64,'manager_uid':21001,'manager_capabilities':0,'actual_boot_issuer':True}
        complete={'event':'rl09_cow_boot_complete','slot':'B','boot':boot}
        native={'event':'uboot_native_source','slot':'B','boot':boot.replace('-','')}
        environment={'event':'uboot_env_tools','wrote':False,'counter_write':False}
        samples={'events':[native,environment,startup,complete],'selections':[selection]}
        positive=read(samples,'B',selection,readers,[])
        self.assertEqual(positive['index_sha256'],'c'*64)
        for invalid in (native | {'boot':'3'*32}, environment | {'wrote':True},
                        startup | {'b8_readers':dict(readers,manager_sha256='d'*64)},
                        startup | {'b8_index_sha256':None}):
            corrupted=dict(samples,events=[invalid if row['event']==invalid['event'] else row for row in samples['events']])
            with self.assertRaises(ValueError):
                read(corrupted,'B',selection,readers,[])
        with self.assertRaises(ValueError):
            read(samples,'B',selection,readers,[positive])
        with self.assertRaises(ValueError):
            read(samples,'B',selection,readers,[positive | {'boot':'other','index_sha256':'e'*64}])
        with self.assertRaises(ValueError):
            read(dict(samples,events=samples['events']+[{'event':'uboot_scoped_confirmation'}]),'B',selection,readers,[])

    def test_five_job_bundle_set_is_opt_in_and_preserves_slot_order(self):
        releases = self.runner['signed_release_set']
        self.assertEqual(releases({'factory_only':True}), (('A0','A'),('B0','B')))
        self.assertEqual(releases({}), (('A0','A'),('B0','B'),('B1','B'),('A2','A')))
        self.assertEqual(releases({'five_job_releases':True}),
                         (('A0','A'),('B0','B'),('B1','B'),('A2','A'),('B3','B'),('A4','A'),('B5','B')))
        for invalid in ({'factory_only':True,'five_job_releases':True}, {'five_job_releases':1}):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                releases(invalid)

    def test_successor_inputs_follow_confirmed_slot_and_exact_signed_candidate(self):
        prepare = self.runner['successor_inputs']
        for generation in (1, 2, 3, 4, 5):
            with self.subTest(generation=generation), tempfile.TemporaryDirectory(dir='/var/tmp') as directory:
                active, inactive = ('B', 'A') if generation % 2 else ('A', 'B')
                origin = Path(directory)/'signed-cohort'
                origin.mkdir()
                source = origin if generation == 1 else Path(directory)/'confirmed-fork'
                source.mkdir(exist_ok=True)

                def put(name, value, root=source):
                    path = root/name
                    path.write_text(json.dumps(value))
                    return hashlib.sha256(path.read_bytes()).hexdigest()

                settings = {'five_job_releases':generation != 1}
                platform = {'abi':'aarch64-linux-gnu'}
                signed = {}
                for patch_level,(name,slot) in enumerate(self.runner['signed_release_set'](settings)):
                    content = 'content-'+name
                    (origin/content).mkdir()
                    manifest = {'release_id':'rl09-'+name,'release_version':{'patch':patch_level},'platform':platform}
                    signed[name] = {'slot':slot,'release_id':manifest['release_id'],'platform':platform,
                        'bundle':str(origin/(name+'.raucb')),'bundle_sha256':put(name+'.raucb',name,origin),
                        'bundle_bytes':(origin/(name+'.raucb')).stat().st_size,'image':str(origin/content/'rootfs.ext4'),
                        'image_sha256':put(content+'/rootfs.ext4',name,origin),
                        'manifest_sha256':put(content+'/sbk-release.json',manifest,origin)}
                index_sha = put('signed.json',signed,origin)
                lineage = {'cohort':'fixture','signed_index_sha256':index_sha}
                for root in (source,origin):
                    put('signed.json',signed,root)
                    put('cohort-lineage.json',lineage,root)
                    put('settings.json',settings,root)
                installed = {'generation': generation, 'signed_install_tested': True,
                             'activation_tested': True, 'execution_actor_package': None, 'job': 'a'*32}
                active_release = active+str(generation)
                previous_release = inactive+str(generation-1)
                installed['images_sha256'] = {slot:put('active-'+slot+'.ext4',release) for slot,release in
                    ((active,active_release),(inactive,previous_release))}
                put('install-report.json', installed if generation==1 else {'generation':1,'job':'0'*32})
                put('state.ext4', {'verified': 'fixture'})
                boot = 'c'*32
                install_boot = '3'*32
                operation = 'd'*32
                plan_sha = '4'*64
                job = {'job':installed['job'],'generation':generation}
                binding = {'boot': boot, 'slot': active, 'generation': generation, 'operation': operation}
                report = {'fully_signed_updated_root_cohort': True, 'health_confirmation_tested': True,
                          'target':{'boot':boot,'slot':active,'config_branch':{'branch_id':'e'*32},'plan_sha256':plan_sha,**job},
                          'health': binding | {'root_result': {'job': installed['job'], 'operation': operation,
                                                               'boot': boot, 'slot': active},
                                               'updater_receipt': {'reason': 12, 'operation': operation,
                                                                   'phase': 3, 'journal_phase': 3}},
                          'source_release': {'confirmation': binding, 'root_result': {
                               'state':'observed','error':0,'broker_error':0,'registry_revision':9}}}
                env = ('BOOT_ORDER='+active+' '+inactive+'\0BOOT_'+active+'_LEFT=3\0SBK_HEALTH_BOOT='+boot+
                       '\0SBK_HEALTH_OP='+operation+'\0SBK_TRIAL_GENERATION='+str(generation)+
                       '\0SBK_TRIAL_BOOT='+install_boot+'\0\0').encode().ljust(self.runner['ENV_BYTES']-4,b'\0')
                sector = (struct.pack('<I',zlib.crc32(env))+env).ljust(self.runner['NOR_ERASE_BYTES'],b'\xff')
                (source/'envstore.img').write_bytes(sector)
                if generation != 1:
                    installed.update(signed_index_sha256=index_sha,boot={'boot':install_boot},
                        candidate=dict(signed[active_release],release=active_release,generation=generation),
                        phases=[{'root_result':dict(job,plan_sha256=plan_sha)},dict(job,registry_revision=8)])
                    put('successor-install-report.json',installed)
                    report.update(job,target_boot_tested=True,nor_tail_unchanged=True,
                                  confirmed_nor_sha256=hashlib.sha256(sector).hexdigest())
                    report['health']['root_result']['readback_sha256'] = hashlib.sha256(sector).hexdigest()
                    report['health']['health_window'] = {key:binding[key] for key in ('boot','slot','generation')} | {
                        'storage_revision':6,'health_revision':1}
                if generation == 5:
                    slots = {'slot-a','slot-b'}
                    preview = {'status':'verified','previous_sha256':'0f'*32,'proposal_sha256':'1f'*32,
                               'boundary_last_good_sha256':'2f'*32,'active_last_good_sha256':'3f'*32,
                               'archives':{slot:{key:signed[release][key] for key in
                                                  ('manifest_sha256','bundle_sha256','bundle_bytes')}
                                           for slot,release in (('slot-a','A2'),('slot-b','B1'))}}
                    installed.update(job5_quota_report_sha256='5f'*32,observed_source={'retained':{
                        'registry_revision':7,'new_reservation_blockers':[],
                        'archive_counts':{slot:{'entries':1,'quota':2} for slot in slots},
                        'job5_rollover':{'proposal':preview,'checkpoint':'/state/cow/lineage','retired_generations':[1,2],
                            'retained_generations':[3,4],'registry_revision_before':6,'protected_before':{},
                            'archive_counts_before':{slot:{'entries':2,'quota':2} for slot in slots}}}})
                    put('successor-install-report.json',installed)
                    protection = {key:'6f'*32 for key in ('selection','context','registry','head')}
                    protection.update(lineage=preview['proposal_sha256'],nor_sector=hashlib.sha256(sector).hexdigest())
                    put('target-health-report.json',report | {'job5_protected_sha256':protection})
                    with self.assertRaisesRegex(ValueError,'signed confirmed predecessor required'):
                        prepare(source)
                    pinned = prepare(source,job5_cold=True)
                    self.assertNotIn('candidate',pinned)
                    self.assertEqual(pinned['predecessor']['generation'],5)
                    self.assertEqual(pinned['job5_protected_sha256'],protection)
                    put('target-health-report.json',report | {'job5_protected_sha256':protection | {'lineage':'7f'*32}})
                    with self.assertRaisesRegex(ValueError,'protected state'):
                        prepare(source,job5_cold=True)
                    continue
                put('target-health-report.json', report)
                name = inactive+str(generation+1)
                self.assertEqual(prepare(source)['candidate'], {'release':name,'generation':generation+1,**signed[name]})
                report['source_release']['confirmation'] = binding | {'operation': 'f'*32}
                put('target-health-report.json', report)
                with self.assertRaisesRegex(ValueError, 'confirmation or source release binding'):
                    prepare(source)
                report['source_release']['confirmation'] = binding
                put('target-health-report.json', report)
                if generation == 2:
                    report['source_release']['root_result']['registry_revision'] = 8
                    put('target-health-report.json',report)
                    with self.assertRaisesRegex(ValueError, 'installed job and confirmed sector'):
                        prepare(source)
                    report['source_release']['root_result']['registry_revision'] = 9
                    put('target-health-report.json',report)
                    (source/'envstore.img').write_bytes(sector[:-1]+b'\0')
                    with self.assertRaisesRegex(ValueError, 'installed job and confirmed sector'):
                        prepare(source)
                    (source/'envstore.img').write_bytes(sector+b'foreign tail')
                    with self.assertRaisesRegex(ValueError, 'installed job and confirmed sector'):
                        prepare(source)
                    (source/'envstore.img').write_bytes(sector)
                    put('cohort-lineage.json',lineage | {'cohort':'foreign'},origin)
                    with self.assertRaisesRegex(ValueError, 'signed origin metadata differs'):
                        prepare(source)
                    put('cohort-lineage.json',lineage,origin)
                    short_settings = {'five_job_releases':False}
                    short_index = {key:signed[key] for key in ('A0','B0','B1','A2')}
                    short_sha = put('signed.json',short_index,origin)
                    for root in (source,origin):
                        put('signed.json',short_index,root)
                        put('settings.json',short_settings,root)
                        put('cohort-lineage.json',lineage | {'signed_index_sha256':short_sha},root)
                    put('successor-install-report.json',installed | {'signed_index_sha256':short_sha})
                    with self.assertRaisesRegex(ValueError, 'next release missing from this signed cohort: B3'):
                        prepare(source)
                    for root in (source,origin):
                        put('signed.json',signed,root)
                        put('settings.json',settings,root)
                        put('cohort-lineage.json',lineage,root)
                    put('successor-install-report.json',installed)
                put(name+'.raucb', 'different bytes',origin)
                with self.assertRaisesRegex(ValueError, 'candidate bytes or manifest'):
                    prepare(source)

    def test_successor_catalog_requires_fresh_full_live_branch_binding(self):
        source = self.health['successor_catalog_source']
        version = {'store_id':'1'*32, 'binding_id':'local', 'config_epoch':'2'*32,
                   'generation_id':'3'*32, 'revision':'1'}
        boot = '12345678-1234-1234-1234-123456789abc'
        branch = {'branch_id':'b'*32, 'version':version}
        observed = {'actual_boot_issuer':True, 'slot':'B', 'boot':boot,
                    'config_branch':branch, 'revision':1}
        predecessor = {'slot':'B', 'boot':'4'*32, 'config_branch':branch}
        owner = {'owner':'primary', 'version':{'store':'1'*32, 'binding':'local', 'epoch':'2'*32,
                  'generation':'3'*32, 'revision':1}, 'sampled_ns':20, 'store_metadata_format':3,
                 'hardware_sha256':'a'*64, 'content_sha256':'b'*64,
                 'inventory':{'began_ns':10, 'valid_until_ns':80, 'sha256':'c'*64, 'binding_count':1,
                              'formats':[{'id':'sbk.config.reset', 'present':False},
                                         {'id':'sbk.config.reset-protocol', 'present':False}]}}
        catalog = {'event':'update_manager_catalog', 'host_boot':boot.replace('-',''), 'ready':True,
                   'failure':'none', 'requires_storage_inventory':True, 'install_authority':False,
                   'captured_ns':30, 'valid_until_ns':70, 'owners':[owner, {'owner':'polling'}]}
        self.assertEqual(source(observed, predecessor, catalog, 40),
                         {'branch_id':branch['branch_id'], 'expected':version, 'inventory_sha256':'c'*64,
                          'store_format':3, 'hardware_sha256':'a'*64, 'content_sha256':'b'*64,
                          'binding_count':1, 'reset_present':False, 'reset_protocol_present':False})
        for changed, rejected in ((catalog | {'host_boot':'9'*32}, 'boot, freshness or authority'),
                                  (catalog | {'valid_until_ns':40}, 'boot, freshness or authority'),
                                  (catalog | {'install_authority':True}, 'boot, freshness or authority'),
                                  (catalog | {'owners':[owner, owner]}, 'one Manager primary owner'),
                                  (catalog | {'owners':[owner | {'version':owner['version'] | {'revision':2}}]},
                                   'version or inventory differs'),
                                  (catalog | {'owners':[owner | {'inventory':owner['inventory'] | {'valid_until_ns':40}}]},
                                   'version or inventory differs')):
            with self.subTest(rejected=rejected), self.assertRaisesRegex(RuntimeError, rejected):
                source(observed, predecessor, changed, 40)
        with self.assertRaisesRegex(RuntimeError, 'fresh source boot'):
            source(observed, predecessor | {'boot':boot.replace('-','')}, catalog, 40)

    def test_successor_branch_plan_uses_live_inventory_and_signed_manifest(self):
        build_plan = self.runner['successor_branch_plan']
        version = {'store_id':'1'*32, 'binding_id':'local', 'config_epoch':'2'*32,
                   'generation_id':'3'*32, 'revision':'9'}
        source = {'branch_id':'4'*32, 'expected':version, 'inventory_sha256':'5'*64, 'store_format':2,
                  'hardware_sha256':'6'*64, 'content_sha256':'7'*64, 'binding_count':1,
                  'reset_present':False, 'reset_protocol_present':False}
        predecessor = {'slot':'B', 'generation':1, 'config_branch':{'branch_id':'4'*32, 'version':version}}
        candidate = {'slot':'A', 'generation':2, 'release':'A2', 'manifest_sha256':'8'*64}
        raw = build_plan(source, predecessor, candidate)
        plan = json.loads(raw)
        self.assertEqual(raw, json.dumps(plan, sort_keys=True, separators=(',', ':'))+'\n')
        self.assertEqual(plan['source'], {'branch_id':'4'*32, 'expected':version, 'inventory_sha256':'5'*64,
                                         'store_format':2, 'completed_reset':None})
        self.assertEqual(plan['target_release_sha256'], '8'*64)
        self.assertEqual(plan['bindings'][0] | {'target_generation_id':None},
                         {'binding_id':'local', 'source_generation_id':'3'*32, 'source_revision':'9',
                          'target_generation_id':None, 'hardware_sha256':'6'*64, 'content_sha256':'7'*64})
        identifiers = {plan['job_id'], plan['operation_id'], plan['bindings'][0]['target_generation_id'],
                       *plan['target'].values()}
        self.assertEqual(len(identifiers), 6)
        self.assertTrue(all(len(value) == 32 and int(value, 16) for value in identifiers))
        self.assertNotEqual(plan['job_id'], json.loads(build_plan(source, predecessor, candidate))['job_id'])
        for changed in ({'store_format':3}, {'reset_present':True}, {'reset_protocol_present':True},
                        {'binding_count':2}):
            with self.subTest(changed=changed), self.assertRaisesRegex(ValueError, 'without reset'):
                build_plan(source | changed, predecessor, candidate)
        with self.assertRaisesRegex(ValueError, 'candidate differs'):
            build_plan(source, predecessor, candidate | {'slot':'B'})
        with self.assertRaisesRegex(ValueError, 'digest differs'):
            build_plan(source, predecessor, candidate | {'manifest_sha256':'0'*64})

    def test_successor_root_inventory_binds_committed_predecessor_and_both_slots(self):
        retain = self.health['successor_root_inventory']
        job = 'a'*32
        predecessor = {'job':job, 'slot':'B', 'generation':1}
        ledger = {'job':job, 'boot_slot':'slot-b', 'reservation_id':'b'*32,
                  'observed_phase':'committed', 'pending_manifest':False}
        row = {'job':job, 'boot_slot':'slot-b', 'generation':1, 'reservation_id':'c'*32,
               'metadata_reservation_id':'b'*32, 'journal_lineage':True}
        hold = {'job':job, 'active':False, 'release_operation':'d'*32}
        registry = {'status':'verified', 'registry_id':'e'*32, 'revision':5,
                    'reset_barrier':None, 'source_hold':hold}
        slots = [{'slot':'slot-a','release_sha256':'1'*64,'selection_bound':True},
                 {'slot':'slot-b','release_sha256':'2'*64,'selection_bound':True}]
        archive_slots = [{'slot':slot['slot'],'archive_entries':count,'archive_quota':2,
            'archives':[{'selected_verified':True,'manifest_sha256':slot['release_sha256'],
                         'archive_status':'verified','record_status':'published'}]}
            for slot,count in zip(slots,(1,2))]
        archive_inventory = {'slots':archive_slots,'blockers':[{'slot':'slot-b','reason':'archive_quota'}]}
        report = {'event':'config_retention_inventory', 'reclamation_authority':False,
                  'production_admission':False, 'journal_history_complete':True, 'journal_latest_generation':1,
                  'journal_sha256':'3'*64, 'slots':slots, 'metadata_jobs':[ledger], 'record_jobs':[row],
                  'registry_id':'e'*32, 'manager_registry_checked':True, 'manager_registry':registry,
                  'manager_reclamation_blockers':[], 'new_reservation_blockers':[],
                  'installed_archive_inventory':archive_inventory}
        projected = retain(report, predecessor)
        self.assertEqual(projected['journal_sha256'], '3'*64)
        self.assertEqual(projected['slots'], {'slot-a':'1'*64, 'slot-b':'2'*64})
        self.assertEqual(projected['metadata_reservation_id'], 'b'*32)
        self.assertEqual(projected['record_reservation_id'], 'c'*32)
        self.assertEqual(projected['archive_counts'], {'slot-a':{'entries':1,'quota':2},'slot-b':{'entries':2,'quota':2}})
        self.assertEqual(projected['new_reservation_blockers'], [])
        quota = report | {'new_reservation_blockers':['record_quota']}
        self.assertEqual(retain(quota, predecessor)['new_reservation_blockers'], ['record_quota'])
        full_target = archive_inventory | {'slots':[archive_slots[0] | {'archive_entries':2},archive_slots[1]]}
        wrong_source = archive_inventory | {'blockers':[{'slot':'slot-b','reason':'archive_recovery'}]}
        for inventory, reason in ((full_target,'installed_archive_quota'),(wrong_source,'installed_archive_recovery')):
            changed = report | {'installed_archive_inventory':inventory}
            self.assertEqual(retain(changed,predecessor)['new_reservation_blockers'], [reason])
        bad_selected = archive_slots[0] | {'archives':[archive_slots[0]['archives'][0] | {'manifest_sha256':'f'*64}]}
        for changed, message in (({'journal_history_complete':False}, 'retained history'),
                                 ({'journal_latest_generation':2}, 'retained history'),
                                 ({'slots':slots[:1]}, 'both selected signed slots'),
                                 ({'metadata_jobs':[ledger | {'pending_manifest':True}]}, 'reservation binding'),
                                 ({'record_jobs':[row | {'metadata_reservation_id':'f'*32}]}, 'reservation binding'),
                                 ({'manager_registry':registry | {'source_hold':hold | {'active':True}}}, 'released Manager source'),
                                 ({'installed_archive_inventory':archive_inventory | {'slots':[bad_selected,archive_slots[1]]}},
                                  'selected archive binding differs')):
            with self.subTest(message=message), self.assertRaisesRegex(RuntimeError, message):
                retain(report | changed, predecessor)

    def test_successor_staging_binds_bundle_and_kernel_without_install_authority(self):
        stage = self.runner['stage_successor_inputs']
        with tempfile.TemporaryDirectory(dir='/var/tmp') as directory:
            root = Path(directory)
            source, output, origin = (root/leaf for leaf in ('source','staged','signed-cohort'))
            source.mkdir()
            integrity = origin/'stages/A/etc/sbk-image-integrity.json'
            integrity.parent.mkdir(parents=True)
            kernel, image, bundle = (origin/name for name in ('Image','image.ext4','A2.raucb'))
            kernel.write_bytes(b'kernel fixture')
            with image.open('wb') as stream:
                stream.truncate(256*self.runner['MIB'])
            bundle.write_bytes(b'bundle fixture')
            kernel_sha = hashlib.sha256(kernel.read_bytes()).hexdigest()
            integrity.write_text(json.dumps({'layout':'qemu-slot-kernel-v1', 'kernel':{
                'sha256':kernel_sha, 'bytes':kernel.stat().st_size, 'path':'boot/Image', 'release':'fixture'}}))
            (source/'inputs.json').write_text(json.dumps({'kernel_image_sha256':kernel_sha, 'kernel_release':'fixture'}))
            candidate = {'slot':'A', 'image':str(image), 'image_sha256':'a'*64, 'bundle':str(bundle),
                         'bundle_bytes':bundle.stat().st_size, 'bundle_sha256':hashlib.sha256(bundle.read_bytes()).hexdigest(),
                         'manifest_sha256':'b'*64, 'platform':{'compatible':'sbk.edge.qemu.paired-gateway-lab',
                         'layout_sha256':hashlib.sha256(integrity.read_bytes()).hexdigest()}}
            pinned = {'candidate':candidate, 'live_manager_catalog_verified':False, 'install_authority':False}
            with patch.dict(stage.__globals__, {'successor_inputs':Mock(return_value=pinned)}):
                report = stage(source, output)
                template = output/'policy-template.json'
                self.assertFalse(report['install_authority'])
                self.assertTrue(report['requires_fresh_source_for_install'])
                self.assertEqual((output/'valid.raucb').read_bytes(), bundle.read_bytes())
                self.assertEqual(report['policy_template_sha256'], hashlib.sha256(template.read_bytes()).hexdigest())
                self.assertEqual(json.loads(template.read_text())['kernel_sha256'], kernel_sha)
                self.assertNotIn('job', json.loads(template.read_text()))
                self.assertFalse((output/'policy.json').exists())
                load = self.runner['load_successor_policy_template']
                bind = self.runner['bind_successor_install_policy']
                verified = load(output, source, pinned)
                plan = {'format':'sbk.config.branch-plan','format_version':1,'job_id':'d'*32,
                        'target_release_sha256':candidate['manifest_sha256']}
                self.assertEqual(bind(verified, json.dumps(plan)), verified | {'job':'d'*32})
                with self.assertRaisesRegex(ValueError, 'policy and job plan differ'):
                    bind(verified, json.dumps(plan | {'target_release_sha256':'f'*64}))
                with self.assertRaisesRegex(ValueError, 'evidence or bundle differs'):
                    load(output, source, pinned | {'live_manager_catalog_verified':True})
                template.chmod(0o600)
                template.write_text(json.dumps(verified | {'kernel_release':'different'}))
                report_path = output/'staged-successor.json'
                report_path.chmod(0o600)
                report_path.write_text(json.dumps(report | {'policy_template_sha256':hashlib.sha256(template.read_bytes()).hexdigest()}))
                with self.assertRaisesRegex(ValueError, 'template policy differs'):
                    load(output, source, pinned)
                with self.assertRaisesRegex(ValueError, 'fresh sibling directory'):
                    stage(source, output)
                kernel.write_bytes(b'changed kernel')
                with self.assertRaisesRegex(ValueError, 'kernel or boot layout differs'):
                    stage(source, root/'wrong-kernel')
                self.assertFalse((root/'wrong-kernel').exists())
                kernel.write_bytes(b'kernel fixture')
                bundle.write_bytes(b'changed bundle')
                with self.assertRaisesRegex(ValueError, 'staged successor bundle differs'):
                    stage(source, root/'wrong-bundle')
                self.assertFalse((root/'wrong-bundle').exists())

    def test_cow_install_policies_use_successor_branch_and_candidate_across_root_phases(self):
        source = {'branch_id':'a'*32, 'expected':{'store_id':'b'*32,'binding_id':'local','config_epoch':'c'*32,
                  'generation_id':'d'*32,'revision':'7'}}
        plan = {'job_id':'e'*32,'operation_id':'f'*32,'source':source,'target_release_sha256':'1'*64}
        release = {'manifest_sha256':'1'*64,'bundle_sha256':'2'*64,'bundle_bytes':12345}
        metadata = {'reservation_id':'3'*32, 'context_root':'/state/cow/context',
                    'selection_root':'/state/cow/selection', 'jobs_root':'/state/cow/metadata-jobs'}
        records = {'root':'/state/cow/record-jobs', 'reservation_id':'4'*32, 'generic_count':32,
                   'health_window_root':'/state/cow/health-windows/job-a2',
                   'retained_health_windows':{'5'*32:'/state/cow/health-windows/job-b'}}
        registry = {'registry_id':'6'*32, 'revision':'5', 'reset_epoch':'7'*32, 'reset_generation':'1'}
        plan_path = Path('/state/cow/job-2/plan.json')
        render = self.health['cow'].cow_install_policies
        policies = render(plan_path, plan, release, metadata, records, registry)
        self.assertEqual(list(policies), ['reserve','hold','prepare','install','activate'])
        for phase, policy in policies.items():
            self.assertEqual(policy['metadata'], metadata)
            self.assertEqual(policy['records'], records)
            self.assertEqual(policy.get('candidate'),
                             None if phase == 'activate' else 'installed-catalog '+plan['job_id']+' '+release['bundle_sha256']+' 12345')
            if phase in ('hold','prepare'):
                self.assertEqual(policy['scope']['active_branch_id'], source['branch_id'])
                self.assertEqual(policy['scope']['active_version'], source['expected'] | {'revision':7})
                self.assertEqual(policy['scope']['operation_id'], plan['operation_id'])
        self.assertEqual(policies['hold']['scope']['registry_revision'], 5)
        self.assertNotIn('registry_revision', policies['prepare']['scope'])
        self.assertNotIn('preflight_ready', policies['install']['manager'])
        self.assertIn('prepared_secret_key', policies['activate']['manager'])
        with self.assertRaisesRegex(RuntimeError, 'plan and signed candidate differ'):
            render(plan_path, plan, release | {'manifest_sha256':'8'*64}, metadata, records, registry)

    def test_successor_reservation_requires_both_root_events_and_same_journal(self):
        verify = self.health['cow'].successor_reservation_ready
        plan, plan_sha = {'job_id':'a'*32}, 'b'*64
        metadata, records = {'reservation_id':'c'*32}, {'reservation_id':'d'*32}
        retained = {'journal_sha256':'e'*64}
        transaction = {'inventory_sha256':retained['journal_sha256'],'job':plan['job_id'],
                       'generation':2,'source_slot':'B','target_slot':'A'}
        gate = {'event':'uboot_generation_candidate_gate', 'reader_quiesced':True,
                'persistent_unchanged':True, 'proof':{'decision':'compatible'},
                'request':{'transaction':transaction}}
        ready = {'event':'config_branch_reservations_ready', 'job':plan['job_id'], 'generation':2,
                 'plan_sha256':plan_sha, 'metadata_reservation_id':metadata['reservation_id'],
                 'record_reservation_id':records['reservation_id'], 'source_slot':'slot-b', 'target_slot':'slot-a',
                 'production_admission':False}
        self.assertEqual(verify([gate,ready], plan, plan_sha, metadata, records, retained,2), ready)
        gate_b3 = gate | {'request':{'transaction':transaction | {'source_slot':'A','target_slot':'B','generation':3}}}
        ready_b3 = ready | {'source_slot':'slot-a','target_slot':'slot-b','generation':3}
        self.assertEqual(verify([gate_b3,ready_b3],plan,plan_sha,metadata,records,retained,3), ready_b3)
        for events in ([gate], [gate,gate,ready], [gate | {'reader_quiesced':False},ready],
                       [gate,ready | {'target_slot':'slot-b'}], [gate,ready | {'generation':3}],
                       [gate,ready | {'record_reservation_id':'f'*32}]):
            with self.subTest(events=events), self.assertRaises(RuntimeError):
                 verify(events, plan, plan_sha, metadata, records, retained,2)
        with self.assertRaisesRegex(RuntimeError, 'retained journal binding differs'):
            verify([gate,ready], plan, plan_sha, metadata, records, {'journal_sha256':'f'*64},2)

    def test_b3_slot_quota_stops_guest_before_creating_a_job_or_running_root_writes(self):
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = root/'payload'
            payload.mkdir()
            bundle = payload/'valid.raucb'
            bundle.write_bytes(b'candidate fixture')
            release = {'slot':'B','bundle_bytes':bundle.stat().st_size,'bundle_sha256':cow.sha(bundle),
                       'manifest_sha256':'a'*64,'image_sha256':'b'*64}
            template = payload/'policy-template.json'
            cow.write(template,{'bundle_sha256':release['bundle_sha256'],'release_sha256':release['manifest_sha256'],
                                'image_sha256':release['image_sha256']})
            releases = payload/'releases.json'
            cow.write(releases,{'releases':{'B3':release}})
            def guest_path(value):
                return {'/payload/successor-reserve':payload,'/payload/releases.json':releases}.get(value,Path(value))
            catalog = Mock(return_value=({}, {'new_reservation_blockers':['installed_archive_quota']}))
            observed = {'slot':'A'}
            scenario = {'mode':'successor-install','job':3,'template_sha256':cow.sha(template),
                        'predecessor':{'slot':'A','generation':2}}
            with patch.dict(sys.modules,{'gateway_cow_health':Mock(inspect_successor_source=catalog)}), \
                    patch.multiple(cow,ROOT=root,Path=guest_path), patch.object(cow.subprocess,'run') as run:
                with self.assertRaisesRegex(RuntimeError, 'retention blocks successor reservation'):
                    cow.run_successor(scenario,observed)
                catalog.assert_called_once_with({'mode':'successor-source','job':3,'predecessor':scenario['predecessor']},
                                                observed,reclaim_factory=True)
                run.assert_not_called()
                self.assertFalse((root/'job-3').exists())

    def test_quota_probe_measures_protected_state_before_and_after_root_inspection(self):
        probe = self.health['inspect_successor_quota']
        cow = self.health['cow']
        previous = {'job':'1'*32,'generation':2,'boot':'2'*32,'slot':'A','config_branch':{'branch_id':'3'*32}}
        observed = {'boot':'30000000-0000-0000-0000-000000000001','slot':'A','actual_boot_issuer':True,
                    'config_branch':previous['config_branch']}
        scenario = {'mode':'successor-quota','job':3,'predecessor':previous}
        before = {key:'4'*64 for key in ('selection','context','registry','head','nor_sector')}
        retained = {'new_reservation_blockers':['installed_archive_quota'],'journal_sha256':'5'*64}
        with tempfile.TemporaryDirectory() as directory, patch.object(cow,'ROOT',Path(directory)), \
                patch.object(cow,'emit') as emit:
            state = Mock(return_value=before)
            root = Mock(return_value=retained)
            with patch.dict(probe.__globals__,{'successor_quota_state':state,'inspect_successor_root':root}):
                probe(scenario,observed)
                self.assertEqual(root.call_count,2)
                self.assertTrue(all(call.kwargs == {'preview_factory':True} for call in root.call_args_list))
                self.assertEqual(state.call_count,2)
                self.assertEqual(emit.call_args.kwargs['protected_sha256'],before)
                self.assertFalse(emit.call_args.kwargs['root_reserve_called'])
                self.assertEqual(emit.call_args.kwargs['target_slot'],'B')
                self.assertFalse((Path(directory)/'job-3').exists())
                for changed in ('head','selection','context','registry','nor_sector'):
                    state.side_effect = [before,before | {changed:'6'*64}]
                    with self.subTest(changed=changed), self.assertRaisesRegex(RuntimeError,'changed protected state'):
                        probe(scenario,observed)
                state.side_effect = None
                root.side_effect = [retained,retained | {'journal_sha256':'6'*64}]
                with self.assertRaisesRegex(RuntimeError,'changed protected state'):
                    probe(scenario,observed)
                root.side_effect = None
                for blockers in ([],['installed_archive_quota','journal_recovery']):
                    root.return_value = retained | {'new_reservation_blockers':blockers}
                    with self.subTest(blockers=blockers), self.assertRaisesRegex(RuntimeError,'actual Root quota blockers'):
                        probe(scenario,observed)
                with self.assertRaisesRegex(RuntimeError,'fresh verified source'):
                    probe(scenario,observed | {'boot':previous['boot']})
                self.assertEqual(emit.call_count,1)

    @unittest.skipUnless(os.geteuid() == 0, 'protected quota fixture needs Root')
    def test_quota_state_hashes_owner_files_and_the_full_nor_sector(self):
        capture = self.health['successor_quota_state']
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            health = root/'health-windows/job-a2'
            for relative in ('job-2','selection','context','manager/registry','health-windows/job-a2'):
                (root/relative).mkdir(parents=True)
            cow.write(root/'job-2/reserve.json',{'records':{'health_window_root':str(health)}})
            config = root/'fw_env.config'
            config.write_text('/dev/mtd0 0x4000000 0x4000 0x40000\n')
            files = {'selection':root/'selection/selection.json','context':root/'context/install-context.json',
                     'registry':root/'manager/registry/registry.json','head':health/'head.bin'}
            for name,path in files.items():
                path.write_bytes(name.encode())
                path.chmod(0o600)
            os.chown(files['registry'],21001,21001)
            def fixture_path(path):
                return config if path == '/etc/fw_env.config' else Path(path)
            io = Mock(wraps=os,O_RDONLY=os.O_RDONLY,O_CLOEXEC=os.O_CLOEXEC,
                      O_NOFOLLOW=os.O_NOFOLLOW,O_NONBLOCK=os.O_NONBLOCK)
            io.open.side_effect=lambda path,flags: os.open('/dev/zero',flags)
            io.pread.side_effect=[b'a'*0x20000,b'b'*0x20000]
            with patch.object(sys,'path',[str(RUNNER.parents[2]/'tests/integration'),*sys.path]), \
                    patch.object(cow,'ROOT',root), patch.dict(capture.__globals__,{'Path':fixture_path,'os':io}):
                state = capture(2)
                self.assertEqual(state,{key:hashlib.sha256(path.read_bytes()).hexdigest() for key,path in files.items()} |
                    {'nor_sector':hashlib.sha256(b'a'*0x20000+b'b'*0x20000).hexdigest()})
                self.assertEqual([args.args[1:] for args in io.pread.call_args_list],[(0x40000,0x4000000),(0x20000,0x4020000)])
                io.pread.side_effect=[b'']
                with self.assertRaisesRegex(RuntimeError,'complete quota NOR erase sector'):
                    capture(2)
                os.chown(files['registry'],0,0)
                with self.assertRaisesRegex(ValueError,'protected bounded service witness file'):
                    capture(2)

    def test_quota_report_rejects_foreign_inventory_nor_and_success_events(self):
        validate = self.runner['successor_quota_result']
        startup = {'event':'rl09_cow_startup','boot':'live-boot'}
        boot = {'event':'rl09_cow_boot_complete','boot':'live-boot'}
        inputs = {'predecessor':{'job':'1'*32,'slot':'A'},'candidate':{'generation':3,'slot':'B'}}
        selected = {'slot-a':'a'*64,'slot-b':'b'*64}
        retained = {'slots':selected,'new_reservation_blockers':['installed_archive_quota'],
                    'archive_counts':{'slot-b':{'entries':2,'quota':2}},
                    'factory_reclaim_preview':{'status':'predecessor_unverified'}}
        protected = {key:'e'*64 for key in ('selection','context','registry','head','nor_sector')}
        quota = {'event':'rl09_cow_successor_quota_blocked','job':3,'predecessor_job':'1'*32,'slot':'A',
                 'target_slot':'B','boot':boot['boot'],'protected_sha256':protected,'retained':retained,
                 'root_reserve_called':False,'protected_state_unchanged':True,'production_admission':False}
        self.assertEqual(validate([startup,quota,boot],startup,boot,inputs,selected,'e'*64,{}),quota)
        for delta in ({'root_reserve_called':True}, {'boot':'stale-boot'}, {'target_slot':'A'},
                      {'protected_sha256':protected | {'head':'0'*64}},
                      {'retained':retained | {'slots':selected | {'slot-b':'c'*64}}},
                      {'retained':retained | {'archive_counts':{'slot-b':{'entries':1,'quota':2}}}}):
            with self.subTest(delta=delta), self.assertRaisesRegex(ValueError,'quota evidence'):
                validate([startup,quota | delta,boot],startup,boot,inputs,selected,'e'*64,{})
        with self.assertRaisesRegex(ValueError,'quota evidence'):
            validate([startup,quota,boot],startup,boot,inputs,selected,'f'*64,{})
        with self.assertRaisesRegex(ValueError,'quota evidence'):
            validate([startup,quota,{'event':'config_cow_phase_started'},boot],startup,boot,inputs,selected,'e'*64,{})

    def test_job5_rollover_and_quota_require_exact_archives_and_same_v2_predecessor(self):
        signed = {
            'A2':{'manifest_sha256':'a'*64,'bundle_sha256':'b'*64,'bundle_bytes':1024},
            'B1':{'manifest_sha256':'c'*64,'bundle_sha256':'d'*64,'bundle_bytes':2048},
        }
        preview = {'status':'verified','previous_sha256':'1'*64,'proposal_sha256':'2'*64,
                   'boundary_last_good_sha256':'3'*64,'active_last_good_sha256':'4'*64,
                   'archives':{'slot-a':signed['A2'],'slot-b':signed['B1']}}
        slots = {'slot-a':'5'*64,'slot-b':'6'*64}
        full = {slot:{'entries':2,'quota':2} for slot in slots}
        freed = {slot:{'entries':1,'quota':2} for slot in slots}
        protected = {name:'7'*64 for name in ('selection','context','registry','head','nor_sector')}
        protected['lineage'] = preview['previous_sha256']
        proof = {'proposal':preview,'checkpoint':'/state/cow/lineage','archive_counts_before':full,
                 'registry_revision_before':18,'retired_generations':[1,2],'retained_generations':[3,4],
                 'protected_before':protected}
        retained = {'slots':slots,'archive_counts':freed,'registry_revision':20,
                    'new_reservation_blockers':[],'job5_rollover':proof}
        validate = self.runner['validate_job5_rollover']
        validate(retained,signed)
        for change in ({'checkpoint':'/state/foreign'}, {'retired_generations':[1,3]},
                       {'retained_generations':[2,4]},
                       {'proposal':preview | {'archives':{'slot-a':signed['B1'],'slot-b':signed['A2']}}},
                       {'proposal':preview | {'proposal_sha256':preview['previous_sha256']}}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                validate(retained | {'job5_rollover':proof | change},signed)
        for change in ({'registry_revision':18}, {'archive_counts':full},
                       {'new_reservation_blockers':['record_quota']}):
            with self.subTest(change=change), self.assertRaises(ValueError):
                validate(retained | change,signed)

        startup = {'event':'rl09_cow_startup','boot':'live-boot'}
        boot = {'event':'rl09_cow_boot_complete','boot':'live-boot'}
        inputs = {'predecessor':{'job':'1'*32,'slot':'A'}, 'candidate':{'generation':5,'slot':'B'}}
        quota = {'event':'rl09_cow_successor_quota_blocked','boot':boot['boot'],'job':5,
                 'predecessor_job':'1'*32,'slot':'A','target_slot':'B','production_admission':False,
                 'protected_state_unchanged':True,'root_reserve_called':False,'protected_sha256':protected,
                 'retained':{'slots':slots,'archive_counts':full,'new_reservation_blockers':['installed_archive_quota'],
                             'job5_rollover_preview':preview}}
        quota_result = self.runner['successor_quota_result']
        self.assertEqual(quota_result([startup,quota,boot],startup,boot,inputs,slots,'7'*64,signed),quota)
        foreign = quota | {'protected_sha256':protected | {'lineage':'8'*64}}
        with self.assertRaisesRegex(ValueError,'active v2 predecessor'):
            quota_result([startup,foreign,boot],startup,boot,inputs,slots,'7'*64,signed)

        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            source, negative = base/'a4', base/'quota'
            source.mkdir()
            negative.mkdir()
            evidence = negative/'successor-quota-report.json'
            parent = inputs | {'snapshot_sha256':{'state':'8'*64,'nor':'9'*64}}
            report = parent | {'quota':quota,'signed_slots_unchanged':True,'nor_tail_unchanged':True,'counter_rearmed':False}
            evidence.write_text(json.dumps(report))
            confirm = self.runner['job5_quota_from_same_parent']
            self.assertEqual(confirm(source,evidence,parent)[0],quota)
            with self.assertRaisesRegex(ValueError,'different signed A4 parent'):
                confirm(source,evidence,parent | {'snapshot_sha256':{'state':'0'*64}})
            with self.assertRaisesRegex(ValueError,'separate fork'):
                confirm(source,None,parent)

    def test_job5_reader_denial_rejects_foreign_reader_or_any_reserve(self):
        signed = {
            'A2':{'manifest_sha256':'a'*64,'bundle_sha256':'b'*64,'bundle_bytes':1024},
            'B1':{'manifest_sha256':'c'*64,'bundle_sha256':'d'*64,'bundle_bytes':2048},
        }
        preview = {'status':'verified','previous_sha256':'1'*64,'proposal_sha256':'2'*64,
                   'boundary_last_good_sha256':'3'*64,'active_last_good_sha256':'4'*64,
                   'archives':{'slot-a':signed['A2'],'slot-b':signed['B1']}}
        protected = {name:'7'*64 for name in ('selection','context','registry','head','nor_sector')}
        protected['lineage'] = preview['previous_sha256']
        slots = {'slot-a':'5'*64,'slot-b':'6'*64}
        files = {'active.json':{'sha256':'9'*64},'owner.lock':{},'lineage-a.json':{'sha256':protected['lineage']}}
        retained = {'slots':slots,'job5_rollover_preview':preview,'protected_sha256':protected,
                    'checkpoint_files':files,'new_reservation_blockers':['installed_archive_quota']}
        fixture = {'elf_sha256':'e'*64}
        startup = {'event':'rl09_cow_startup','boot':'live-boot'}
        boot = {'event':'rl09_cow_boot_complete','boot':'live-boot'}
        inputs = {'predecessor':{'job':'1'*32}}
        denied = {'event':'rl09_cow_job5_reader_v2_denied','job':5,'predecessor_job':'1'*32,'slot':'A',
                  'boot':boot['boot'],'reader_sha256':fixture['elf_sha256'],'denial':'retained_reader_floor',
                  'prepared':False,'root_reserve_called':False,'protected_state_unchanged':True,
                  'retained':retained,'production_admission':False}
        validate = self.runner['job5_reader_v2_result']
        def run(value, extra=()):
            return validate([startup,value,*extra,boot],startup,boot,inputs,slots,'7'*64,signed,fixture)
        self.assertEqual(run(denied),denied)
        for changed in ({'reader_sha256':'f'*64}, {'prepared':True}, {'root_reserve_called':True},
                        {'retained':retained | {'checkpoint_files':files | {'unexpected':{}}}}):
            with self.subTest(changed=changed), self.assertRaisesRegex(ValueError,'protected state'):
                run(denied | changed)
        for event in ('config_lineage_checkpoint_prepared','config_branch_reservations_ready'):
            with self.subTest(event=event), self.assertRaisesRegex(ValueError,'denial before writes'):
                run(denied,[{'event':event}])

    def test_job5_guest_denial_counts_only_an_explicit_root_reader_floor(self):
        inspect = self.health['inspect_successor_root']
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            checkpoint = root/'lineage'
            checkpoint.mkdir()
            releases = root/'releases.json'
            cow.write(releases,{'releases':{}})
            earlier = {}
            predecessor = {'generation':4,'job':'4'*32}
            for generation in (1,2,3,4):
                identifier = str(generation)*32
                records = {'reservation_id':identifier,'health_window_root':str(root/f'health-windows/job-{generation}'),
                           'retained_health_windows':dict(earlier),'lineage_checkpoint':str(checkpoint)}
                job = root/f'job-{generation}'
                job.mkdir()
                cow.write(job/'reserve.json',{'records':records,'plan_path':str(job/'plan.json'),'metadata':{}})
                earlier[identifier] = records['health_window_root']
            cow.write(root/'job-4/plan.json',{'job_id':predecessor['job']})
            projected = {'slots':{},'new_reservation_blockers':['installed_archive_quota']}
            preview = {'previous_sha256':'5'*64,'proposal_sha256':'6'*64}
            observed = {'lineage':preview['previous_sha256']}
            namespace = {'active.json':{'sha256':'7'*64}}
            exact_error = b'RAUC installed trial LAB: COW checkpoint reader floor on both retained slots\n'
            temporary = tempfile.TemporaryDirectory
            for error, altered in ((exact_error,False),(b'RAUC installed trial LAB: deadline\n',False),(exact_error,True)):
                calls = []
                def run(argv, **kwargs):
                    calls.append(argv[1])
                    if argv[1] == '--prepare-config-checkpoint':
                        policy = json.loads(argv[2].read_text())['lineage_checkpoint']
                        self.assertEqual(policy['proposal_sha256'],preview['proposal_sha256'])
                        self.assertEqual(policy['boot_policies'][0]['policy'],str(root/'job-4/target-health.json'))
                        return subprocess.CompletedProcess(argv,1,stdout=b'',stderr=error)
                    self.assertEqual(argv[1],'--inspect-config-retention')
                    return subprocess.CompletedProcess(argv,0,stdout=b'{"version":4}')
                fake = {'successor_root_inventory':Mock(return_value=projected),
                        'job5_rollover_preview':Mock(return_value=preview),
                        'successor_quota_state':Mock(return_value=observed),
                        'job5_checkpoint_namespace':Mock(side_effect=[namespace,{} if altered else namespace]),
                        'Path':lambda value:releases if value == '/payload/releases.json' else Path(value)}
                with patch.object(cow,'ROOT',root), patch.dict(inspect.__globals__,fake), \
                        patch.object(tempfile,'TemporaryDirectory',side_effect=lambda **kwargs:temporary(dir=root)), \
                        patch.object(subprocess,'run',side_effect=run):
                    if error != exact_error or altered:
                        with self.assertRaisesRegex(RuntimeError,'reader floor|changed protected state'):
                            inspect(predecessor,deny_job5_reader=True)
                        self.assertEqual(len(calls),2)
                    else:
                        self.assertEqual(inspect(predecessor,deny_job5_reader=True)['checkpoint_files'],namespace)
                        self.assertEqual(calls,['--inspect-config-retention','--prepare-config-checkpoint',
                                                '--inspect-config-retention'])

    def test_job5_cold_readback_requires_same_v3_state_release_and_service_watermarks(self):
        job = 'a'*32
        before = {key:'1'*64 for key in ('selection','context','registry','head','lineage','nor_sector')}
        after = before | {'nor_sector':'2'*64}
        expected = {'slot-a':'3'*64,'slot-b':'4'*64}
        retained = {'slots':expected,'registry_revision':19,'lineage_sha256':after['lineage'],
                    'registry_sha256':after['registry'],
                    'release_operation':hashlib.sha256(('rl09-release-source:'+job).encode()).hexdigest()[:32]}
        inputs = {'predecessor':{'job':job},'job5_protected_sha256':before}
        prior = {'source_release':{'root_result':{'registry_revision':19}}}
        boot = {'event':'rl09_cow_boot_complete','boot':'new'}
        startup = {'event':'rl09_cow_startup','boot':'new'}
        probe = {'event':'uboot_env_tools','wrote':False,'counter_write':False}
        readonly = {'event':'uboot_rauc_readonly','status':{'boot_primary':'rootfs.1'},'mark_denied':True,
                    'environment_unchanged':True,'credentials_verified':True}
        scope = {'witness_sha256':'5'*64,'profile_sha256':'6'*64,'source_boot':'factory',
                 'cursor':3,'sequence':7,'polling_revision':2,'time_revision':2}
        data = {key:scope[key] for key in ('witness_sha256','profile_sha256','polling_revision','time_revision')} | {
            'event':'rl09_cow_verified_pre_ota_services','job':5,'slot':'B','boot':'new','production_admission':False,
            'rows':4,'cursor':4,'sequence':8,'primary_revision':2,'credentials_preserved':True,
            'credential_values_exported':False}
        readback = {'event':'rl09_cow_job5_cold_readback','generation':5,'job':job,'boot':'new','slot':'B',
                    'retained':retained,'protected_sha256':after,'effect_dispatches':0,'production_admission':False}
        validate = self.runner['job5_cold_result']

        def run(row, service=data, others=()):
            return validate([probe,readonly,startup,service,row,*others,boot],startup,boot,inputs,expected,
                            after['nor_sector'],prior,scope)

        self.assertEqual(run(readback),(readback,data))
        for changed in ({'boot':'stale'}, {'effect_dispatches':1}, {'slot':'A'},
                        {'protected_sha256':after | {'head':'7'*64}},
                        {'protected_sha256':after | {'nor_sector':'7'*64}},
                        {'retained':retained | {'release_operation':'8'*32}}):
            with self.subTest(changed=changed), self.assertRaises(ValueError):
                run(readback | changed)
        with self.assertRaisesRegex(ValueError,'service witness'):
            run(readback,data | {'cursor':2})
        with self.assertRaisesRegex(ValueError,'no OTA effects'):
            run(readback,others=[{'event':'rl09_cow_source_released'}])

    def test_job5_guest_reads_durable_services_only_after_clean_shutdown(self):
        inspect = self.health['inspect_job5_cold']
        cow = self.health['cow']
        job = 'a'*32
        predecessor = {'job':job,'generation':5,'slot':'B','boot':'1'*32,'config_branch':{'branch_id':'3'*32}}
        observed = {'boot':'20000000-0000-0000-0000-000000000001','slot':'B','actual_boot_issuer':True,
                    'config_branch':predecessor['config_branch']}
        protected = {key:'4'*64 for key in ('selection','context','registry','head','lineage','nor_sector')}
        registry = {'lineage_sha256':protected['lineage'],'registry_sha256':protected['registry'],
                    'release_operation':hashlib.sha256(('rl09-release-source:'+job).encode()).hexdigest()[:32]}
        data = {'cursor':3,'sequence':7}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            profile = root/'lab-2eth.hardware.json'
            profile.write_bytes(b'{}')
            (root/'manager-startup.json').write_bytes(b'{}')
            status = root/'services.json'
            status.write_text(json.dumps({'services':{'runtime':{'status':{'active_revision':2}}}}))
            scope = {'source_boot':'factory','witness_sha256':'5'*64,'profile_sha256':cow.sha(profile),
                     'predecessor_cursor':3,'predecessor_sequence':7}
            request = {'mode':'job5-cold','job':5,'predecessor':predecessor,'pre_ota_services':scope,
                       'protected':{key:value for key,value in protected.items() if key != 'nor_sector'}}
            gateway = Mock(state=Mock(read_text=Mock(side_effect=status.read_text)))
            stop = Mock()
            persistence = Mock(stop=stop)
            persistence.read_cow_witness.return_value = {'credentials':{'test':'value'}}
            persistence.service_credential_proof.return_value = {'test':'value'}
            measurement = Mock(side_effect=[protected,protected])
            inventory = Mock(return_value=registry)
            verify = Mock(return_value=data)
            lifecycle = Mock()
            for name, action in (('wait',gateway.wait), ('snapshot',gateway.state.read_text),
                                 ('stop',stop), ('readback',verify), ('protected_state',measurement)):
                lifecycle.attach_mock(action,name)
            with patch.dict(sys.modules,{'gateway_persistence_test':persistence}), \
                    patch.dict(inspect.__globals__,{'successor_quota_state':measurement,'inspect_successor_root':inventory,
                        'launch':Mock(return_value=(gateway,None)),'service_simulators':lambda callback:callback({},None),
                        'verify_pre_ota_services':verify}), patch.multiple(cow,ROOT=root,FIXTURES=root,emit=Mock()):
                inspect(request,observed)
                inventory.assert_called_once_with(predecessor,job5_cold=True)
                stop.assert_called_once_with(gateway)
                self.assertEqual([entry[0] for entry in lifecycle.mock_calls],
                                 ['protected_state','wait','snapshot','stop','readback','protected_state'])
                self.assertEqual(verify.call_args.args[-1],json.loads(status.read_text()))
                self.assertEqual([call.args[0] for call in cow.emit.call_args_list],
                                 ['rl09_cow_verified_pre_ota_services','rl09_cow_job5_cold_readback'])
                cow.emit.reset_mock()
                measurement.side_effect = [protected,protected | {'head':'6'*64}]
                with self.assertRaisesRegex(RuntimeError,'service readback changed control state'):
                    inspect(request,observed)
                cow.emit.assert_not_called()

                lifecycle.reset_mock()
                measurement.side_effect = [protected]
                stop.side_effect = AssertionError('service survived shutdown')
                with self.assertRaisesRegex(AssertionError,'service survived shutdown'):
                    inspect(request,observed)
                self.assertEqual([entry[0] for entry in lifecycle.mock_calls],
                                 ['protected_state','wait','snapshot','stop'])
                verify.assert_not_called()
                cow.emit.assert_not_called()

    def test_factory_reclaim_preview_carries_only_verified_unselected_factory_archives(self):
        project = self.health['factory_reclaim_preview']
        host = self.runner['validate_factory_reclaim_preview']
        selected = {'slot-a':'a'*64,'slot-b':'b'*64}
        signed = {slot+'0':{'manifest_sha256':manifest*64,'bundle_sha256':bundle*64,'bundle_bytes':2048}
                  for slot,manifest,bundle in (('A','1','2'),('B','3','4'))}
        archives = [{'slot':'slot-'+slot.lower(),'generation':0,'job':'','operation':'','bundle_job':job*32,
                     'reference_sha256':ref*64,**signed[slot+'0']}
                    for slot,job,ref in (('A','5','6'),('B','7','8'))]
        inventory = {'slots':[{'slot':archive['slot'],'archives':[{'manifest_sha256':archive['manifest_sha256'],
            'generation':0,'selected_verified':False,'archive_status':'verified','record_status':'published',
            'record_sha256':archive['reference_sha256'],'job':None,'install_operation':None,
            'bundle':{'job':archive['bundle_job'],'sha256':archive['bundle_sha256'],'bytes':archive['bundle_bytes']}}]}
            for archive in archives]}
        retirement = {'previous_boundary':0,'reservations':[],'archives':archives}
        proposal = {'status':'verified','generation':0,'revision':1,'witness_count':0,'bytes':4096,
                    'last_good_sha256':'','sha256':'9'*64,'retirement':retirement}
        checkpoint = {'status':'unpublished','next':proposal}
        report = {'version':4,'lineage_checkpoint':checkpoint,'installed_archive_inventory':inventory}
        projected = project(report,selected)
        host(projected,signed)
        self.assertEqual(projected['archives'],{'slot-a':signed['A0'],'slot-b':signed['B0']})
        unresolved = project(report | {'lineage_checkpoint':checkpoint | {'next':{'status':'predecessor_unverified'}}},selected)
        self.assertEqual(unresolved,{'status':'predecessor_unverified'})
        host(unresolved,signed)
        for delta in ({'generation':1},{'witness_count':1},
                      {'retirement':retirement | {'reservations':[{'generation':1}]}},
                      {'retirement':retirement | {'archives':[archives[0]]}},
                      {'retirement':retirement | {'archives':[archives[0] | {'manifest_sha256':selected['slot-a']},archives[1]]}},
                      {'retirement':retirement | {'archives':[archives[0],archives[1] | {'bundle_sha256':'f'*64}]}}):
            with self.subTest(delta=delta), self.assertRaisesRegex(RuntimeError,'factory preview'):
                project(report | {'lineage_checkpoint':checkpoint | {'next':proposal | delta}},selected)
        with self.assertRaisesRegex(RuntimeError,'unpublished Root checkpoint'):
            project(report | {'lineage_checkpoint':checkpoint | {'status':'verified'}},selected)
        with self.assertRaisesRegex(ValueError,'signed A0/B0'):
            host(projected,signed | {'B0':signed['B0'] | {'bundle_sha256':'e'*64}})
        verify_reclaim = self.runner['validate_factory_reclaim']
        full = {slot:{'entries':2,'quota':2} for slot in selected}
        reduced = {slot:{'entries':1,'quota':2} for slot in selected}
        evidence = {'proposal':projected,'archive_counts_before':full,'checkpoint':'/state/cow/lineage'}
        readback = {'archive_counts':reduced,'new_reservation_blockers':[],'factory_reclaim':evidence}
        verify_reclaim(readback,signed)
        for wrong in (readback | {'archive_counts':full}, readback | {'new_reservation_blockers':['installed_archive_quota']},
                      readback | {'factory_reclaim':evidence | {'proposal':unresolved}}):
            with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                verify_reclaim(wrong,signed)

    def test_factory_preview_uses_only_root_inspect_and_a_virgin_checkpoint(self):
        inspect = self.health['inspect_successor_root']
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for child in ('job-1','job-2','lineage'):
                (root/child).mkdir()
            (root/'lineage/owner.lock').touch()
            first = {'reservation_id':'1'*32,'health_window_root':str(root/'health-windows/job-b')}
            second = {'reservation_id':'2'*32,'health_window_root':str(root/'health-windows/job-2'),
                      'retained_health_windows':{first['reservation_id']:first['health_window_root']}}
            plan_path = root/'job-2/plan.json'
            predecessor = {'generation':2,'job':'3'*32}
            cow.write(plan_path,{'job_id':predecessor['job']})
            cow.write(root/'job-1/reserve.json',{'records':first})
            cow.write(root/'job-2/reserve.json',{'records':second,'plan_path':str(plan_path),'metadata':{}})
            projected = {'slots':{'slot-a':'a'*64,'slot-b':'b'*64}}
            root_report = {'version':4,'lineage_checkpoint':{'status':'unpublished','next':{'status':'no_new_prefix'}}}
            def command(argv, **kwargs):
                self.assertEqual(argv[:2],['/bin/rauc-trial-lab','--inspect-config-retention'])
                policy = json.loads(argv[2].read_text())
                self.assertEqual(policy['lineage_checkpoint'],str(root/'lineage'))
                self.assertEqual(policy['records'],second)
                return subprocess.CompletedProcess(argv,0,stdout=json.dumps(root_report).encode())
            projected_inventory = Mock(return_value=projected)
            temporary = tempfile.TemporaryDirectory
            with patch.object(cow,'ROOT',root), patch.dict(inspect.__globals__,{'successor_root_inventory':projected_inventory}), \
                    patch.object(tempfile,'TemporaryDirectory',side_effect=lambda **kw:temporary(dir=root)), \
                    patch.object(subprocess,'run',side_effect=command) as run:
                result = inspect(predecessor,preview_factory=True)
                self.assertEqual(result['factory_reclaim_preview'],{'status':'no_new_prefix'})
                (root/'lineage/active.next').touch()
                with self.assertRaisesRegex(RuntimeError,'virgin checkpoint storage'):
                    inspect(predecessor,preview_factory=True)
                self.assertEqual(run.call_count,1)

    def test_factory_reclaim_checks_each_root_result_before_the_next_step(self):
        inspect = self.health['inspect_successor_root']
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for child in ('job-1','job-2','lineage'):
                (root/child).mkdir()
            checkpoint = root/'lineage'
            (checkpoint/'owner.lock').touch()
            first = {'reservation_id':'1'*32,'health_window_root':str(root/'health-windows/job-1')}
            second = {'reservation_id':'2'*32,'health_window_root':str(root/'health-windows/job-2'),
                      'retained_health_windows':{first['reservation_id']:first['health_window_root']}}
            predecessor = {'generation':2,'job':'3'*32}
            plan_path = root/'job-2/plan.json'
            cow.write(plan_path,{'job_id':predecessor['job']})
            cow.write(root/'job-1/reserve.json',{'records':first})
            cow.write(root/'job-2/reserve.json',{'records':second,'plan_path':str(plan_path),'metadata':{}})
            digest = '4'*64
            signed = {slot+'0':{'manifest_sha256':manifest*64,'bundle_sha256':bundle*64,'bundle_bytes':2048}
                      for slot,manifest,bundle in (('A','5','6'),('B','7','8'))}
            releases = root/'releases.json'
            cow.write(releases,{'releases':signed})
            preview = {'status':'verified','generation':0,'proposal_sha256':digest,
                       'archives':{'slot-a':signed['A0'],'slot-b':signed['B0']}}
            base = {'slots':{'slot-a':'a'*64,'slot-b':'b'*64},'registry_revision':7,
                'metadata_reservation_id':'9'*32,'record_reservation_id':'2'*32}
            before = base | {'archive_counts':{slot:{'entries':2,'quota':2} for slot in base['slots']},
                'new_reservation_blockers':['installed_archive_quota']}
            after = base | {'archive_counts':{slot:{'entries':1,'quota':2} for slot in base['slots']},
                'new_reservation_blockers':[]}
            published = {'status':'verified','format_version':2,'revision':1,'generation':0,'sha256':digest,
                         'journal_replay_verified':True}
            order = ['--inspect-config-retention','--prepare-config-checkpoint','--publish-config-checkpoint',
                     '--reclaim-config-checkpoint','--inspect-config-retention']

            def attempt(bad_prepare):
                responses = [{}, {'event':'config_lineage_checkpoint_prepared','generation':0,
                    'sha256':'f'*64 if bad_prepare else digest,'production_admission':False},
                    {'event':'config_lineage_checkpoint_published','revision':1,'sha256':digest,
                     'production_admission':False,'changed':True},
                    {'event':'config_lineage_checkpoint_reclaimed','revision':1,'sha256':digest,
                     'production_admission':False,'reservations':0,'archives':2,'manager_registry_rollover':False},
                    {'lineage_checkpoint':published}]
                calls = []
                def run(argv, **kwargs):
                    index = len(calls)
                    calls.append(argv[1])
                    policy = json.loads(argv[2].read_text())
                    self.assertEqual(kwargs['timeout'],35)
                    if 1 <= index <= 3:
                        self.assertEqual(policy['records']['lineage_checkpoint'],str(checkpoint))
                        self.assertEqual(policy['lineage_checkpoint'],{'root':str(checkpoint),'proposal_sha256':digest,
                            'boot_policies':[{'slot':slot,'policy':str(root/f'job-{generation}'/'target-health.json')}
                                for slot,generation in (('slot-a',2),('slot-b',1))]})
                    return subprocess.CompletedProcess(argv,0,stdout=json.dumps(responses[index]).encode())
                temporary = tempfile.TemporaryDirectory
                with patch.object(cow,'ROOT',root), patch.dict(inspect.__globals__,
                        {'factory_reclaim_preview':Mock(return_value=preview),
                         'successor_root_inventory':Mock(side_effect=(before,after)),
                         'Path':lambda value:releases if value == '/payload/releases.json' else Path(value)}), \
                        patch.object(tempfile,'TemporaryDirectory',side_effect=lambda **kwargs:temporary(dir=root)), \
                        patch.object(subprocess,'run',side_effect=run):
                    if bad_prepare:
                        with self.assertRaisesRegex(RuntimeError,'exact Root factory retirement response'):
                            inspect(predecessor,reclaim_factory=True)
                    else:
                        result = inspect(predecessor,reclaim_factory=True)
                        self.assertEqual(result['factory_reclaim']['proposal'],preview)
                    self.assertEqual(calls,order[:2] if bad_prepare else order)

            attempt(True)
            attempt(False)

    def test_successor_deployment_loads_as_existing_supervisor_job(self):
        cow = self.health['cow']
        supervisor = runpy.run_path(str(RUNNER.parents[2]/'packaging/service/sbk-edge-supervisor.py'))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            work = root/'job-2'
            work.mkdir()
            manager_startup = root/'manager-startup.json'
            manager_startup.write_text(json.dumps({'schema_version':1,'config_branches':{
                'uid':21001,'gid':21001,'installed_trust':str(root/'manager-trust.json')}}))
            source = {'branch_id':'a'*32,'expected':{'revision':'7'}}
            plan = {'job_id':'b'*32,'operation_id':'c'*32,'source':source,'target_release_sha256':'1'*64}
            plan_path = work/'plan.json'
            plan_path.write_text(json.dumps(plan))
            release = {'manifest_sha256':'1'*64,'bundle_sha256':'2'*64,'bundle_bytes':4096}
            registry = {'registry_id':'3'*32,'revision':'5','reset_epoch':'4'*32,'reset_generation':'1'}
            retained = {'5'*32:str(root/'health-windows/job-b')}
            trust = work/'root-trust.json'
            with patch.object(cow, 'ROOT', root):
                policies = cow.cow_install_policies(plan_path, plan, release, {'reservation_id':'6'*32},
                    {'reservation_id':'7'*32,'retained_health_windows':retained}, registry)
                path = cow.successor_deployment(work, policies, trust)
            inputs = supervisor['cow_inputs']
            def fixture_file(path, *, executable=False):
                return Path(path) if executable else Path(path).read_bytes()
            with patch.dict(inputs.__globals__, {'protected_cow_file':fixture_file}):
                config = supervisor['cow_deployment'](path)
                loaded, _, _, binary = inputs(config)
                self.assertEqual(binary, Path('/bin/rauc-install-lab'))
                for policy in loaded.values():
                    self.assertEqual(policy['installed_trust'], str(trust))
                    self.assertEqual(policy['records']['retained_health_windows'], retained)
                self.assertNotIn('manager_startup', loaded['reserve'])
                self.assertEqual(loaded['hold']['scope']['operation_id'], plan['operation_id'])
                cow.write(work/'reserve.json', loaded['reserve'] | {'manager_startup':str(manager_startup)})
                with self.assertRaises(ValueError):
                    inputs(config)

    def test_successor_health_root_starts_with_only_a_protected_lock(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)/'job-2'
            provision = self.health['cow'].provision_health_root
            # Ownership (root:root) is only assertable as Root; everything else is checked in both modes.
            with nullcontext() if os.geteuid() == 0 else patch('os.chown'):
                provision(root)
            lock = root/'owner.lock'
            self.assertEqual(list(root.iterdir()), [lock])
            self.assertEqual(root.stat().st_mode & 0o777, 0o700)
            self.assertEqual(lock.stat().st_mode & 0o777, 0o600)
            self.assertEqual(lock.stat().st_size, 0)
            identity = lock.stat().st_ino
            with self.assertRaises(FileExistsError):
                provision(root)
            self.assertEqual(lock.stat().st_ino, identity)
            if os.geteuid() == 0:
                self.assertEqual((root.stat().st_uid, root.stat().st_gid), (0, 0))

    def test_successor_install_requires_exact_root_sequence_and_slot_nor_readback(self):
        verify = self.runner['successor_install_result']
        boot = {'event':'rl09_cow_boot_complete','slot':'B','boot':'2ed4f08d-367a-4465-b8a8-83ca06665eec'}
        images, sector = {'A':'a'*64,'B':'b'*64}, 'c'*64
        inputs = {'predecessor':{'slot':'B','job':'1'*32}, 'snapshot_sha256':{'B':images['B']},
                  'candidate':{'slot':'A','generation':2,'image_sha256':images['A']}}
        before = {'BOOT_ORDER':'B A','BOOT_A_LEFT':'2','BOOT_B_LEFT':'2','SBK_TRIAL_OP':'2'*32}
        after = before | {'BOOT_ORDER':'A B','BOOT_A_LEFT':'1','SBK_TRIAL_BOOT':boot['boot'],
                          'SBK_TRIAL_OP':'3'*32,'SBK_TRIAL_GENERATION':'2'}
        common = {'job':'4'*32,'generation':2,'production_admission':False}
        reserve = dict(common,event='config_branch_reservations_ready',source_slot='slot-b',target_slot='slot-a',plan_sha256='5'*64)
        writer = {'event':'config_branch_writer_result','state':'observed','error':0,'broker_error':0,'production_admission':False}
        observed = {'boot':boot['boot'],'running_slot':'B','image_bytes':4096,
                    'source_sha256':images['B'],'target_sha256':images['A'],'nor':{'source_attempts':2,'target_attempts':0}}
        install_receipt = {'generation':2,'outcome':'installed','recovered':False,'observed':observed}
        activation_receipt = {'generation':2,'outcome':'activated','recovered':False,'boot':boot['boot'],'running_slot':'B',
                              'observed':{'sector_sha256':sector,'source_attempts':2,'target_attempts':1}}
        root = {'reserve':reserve,'hold':dict(writer,registry_revision=6),'prepare':dict(writer,registry_revision=8),
                'install':{'event':'uboot_generation_installed','boot_activation':False,'production_admission':False,'receipt':install_receipt},
                'activate':{'event':'uboot_generation_activated','full_app_health':False,'production_admission':False,'receipt':activation_receipt}}
        events = []
        for phase, result in root.items():
            events.append({'event':'config_cow_phase_started','phase':phase,'job':common['job'],'production_admission':False})
            events.append(dict(common,event='config_cow_phase_completed',phase=phase,root_result=result,registry_revision=5))
        installed = dict(common,event='rl09_cow_installed',boot=boot['boot'],source_slot='B',target_slot='A',
                         plan_sha256=reserve['plan_sha256'],identity_preserved=True,credential_preserved=True)
        events.extend((dict(common,event='config_cow_awaiting_reboot'),installed,boot))
        report = verify(events, boot, inputs, 4096, images, before, after, sector)
        self.assertTrue(report['signed_install_tested'])
        self.assertFalse(report['target_boot_tested'])
        self.assertFalse(report['health_confirmation_tested'])
        # Exercise the handoff from the same install receipt and exact NOR preimage.
        handoff = self.runner['successor_health_scenario']
        install = report | {'candidate':inputs['candidate'] | {'release':'A2'}}
        scenario = handoff(install, after, sector)
        self.assertEqual(scenario, {'mode':'successor-target-health','job':2,'job_id':common['job'],
            'plan_sha256':reserve['plan_sha256'],'install_boot':boot['boot'],'trial_operation':'3'*32,'registry_revision':5})
        for wrong_nor, wrong_sector in ((after | {'SBK_TRIAL_BOOT':'foreign'},sector),
                                        (after | {'BOOT_A_LEFT':'0'},sector), (after,'d'*64)):
            with self.subTest(nor=wrong_nor), self.assertRaisesRegex(ValueError, 'exact activation'):
                handoff(install, wrong_nor, wrong_sector)
        for bad in (events[1:], [events[1],events[0],*events[2:]],
                    [*events[:11],dict(installed,boot='foreign'),boot],
                    [*events[:11],dict(installed,job=inputs['predecessor']['job']),boot],
                    [*events[:11],dict(installed,target_slot='B'),boot]):
            with self.subTest(bad_event=bad[-2]), self.assertRaisesRegex(ValueError, 'phase binding differs'):
                verify(bad, boot, inputs, 4096, images, before, after, sector)
        for wrong_images, wrong_nor, wrong_sector in ((images | {'B':'d'*64},after,sector),
                (images,after | {'BOOT_B_LEFT':'3'},sector), (images,after,'d'*64)):
            with self.subTest(nor=wrong_nor), self.assertRaisesRegex(ValueError, 'readback differs'):
                verify(events, boot, inputs, 4096, wrong_images, before, wrong_nor, wrong_sector)
        install_receipt['recovered'] = True
        with self.assertRaisesRegex(ValueError, 'readback differs'):
            verify(events, boot, inputs, 4096, images, before, after, sector)

    def test_successor_guest_target_requires_selection_plan_reference_and_trial_from_install(self):
        for generation,source,target in ((2,'B','A'),(3,'A','B'),(4,'B','A'),(5,'A','B')):
            with self.subTest(generation=generation):
                self.successor_guest_target_case(generation,source,target)

    def test_successor_fallback_requires_the_held_source_and_exhausted_target(self):
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            job = '1'*32
            version = {'store_id': '2'*32, 'config_epoch': '3'*32, 'generation_id': '4'*32}
            branch = {'branch_id': '5'*32, 'version': version}
            plan = {'job_id': job, 'source': {'branch_id': branch['branch_id'], 'expected': version}}
            plan_path = root/'job-4/plan.json'
            plan_path.parent.mkdir()
            cow.write(plan_path, plan)
            scenario = {'mode': 'successor-fallback-health', 'job': 4, 'job_id': job,
                        'plan_sha256': cow.sha(plan_path), 'install_boot': 'install-boot',
                        'trial_operation': '6'*32, 'registry_revision': 8}
            observed = {'slot': 'B', 'boot': 'fallback-boot', 'config_branch': branch}
            environment = ('BOOT_ORDER=A B\nBOOT_A_LEFT=0\nBOOT_B_LEFT=1\nSBK_TRIAL_GENERATION=4\n'
                           f'SBK_TRIAL_BOOT=install-boot\nSBK_TRIAL_OP={scenario["trial_operation"]}\n')
            with patch.multiple(cow, ROOT=root, b8_mode=lambda: True), patch.object(cow, 'emit') as emit, \
                    patch.object(cow.subprocess, 'check_output', return_value=environment) as read:
                cow.successor_fallback_boot(scenario, observed)
                self.assertEqual(emit.call_args.args, ('rl09_cow_fallback_boot',))
                self.assertFalse(emit.call_args.kwargs['health_confirmed'])
                self.assertFalse(emit.call_args.kwargs['counter_rearmed'])
                with self.assertRaisesRegex(RuntimeError, 'exact held source branch'):
                    cow.successor_fallback_boot(scenario, observed | {'config_branch': None})
                read.return_value = environment.replace('BOOT_A_LEFT=0', 'BOOT_A_LEFT=1')
                with self.assertRaisesRegex(RuntimeError, 'natural exhausted trial'):
                    cow.successor_fallback_boot(scenario, observed)
                self.assertEqual(emit.call_count, 1)

    def successor_guest_target_case(self, generation, source, target):
        cow = self.health['cow']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            slot = 'slot-'+target.lower()
            job_dir = f'job-{generation}'
            for child in (job_dir,'context','selection','records'):
                (root/child).mkdir()
            job, operation, digest = '1'*32,'2'*32,'3'*64
            branch = {'branch_id':'4'*32,'version':{'store_id':'5'*32,'config_epoch':'6'*32,'generation_id':'7'*32}}
            plan = {'job_id':job,'operation_id':operation,'target_release_sha256':digest,
                    'target':{'branch_id':branch['branch_id'],**{key:branch['version'][key] for key in ('store_id','config_epoch')}},
                    'bindings':[{'target_generation_id':branch['version']['generation_id']}]}
            plan_path = root/job_dir/'plan.json'
            cow.write(plan_path, plan)
            scenario = {'mode':'successor-target-health','job':generation,'job_id':job,'plan_sha256':cow.sha(plan_path),
                        'install_boot':'source-boot','trial_operation':'8'*32,'registry_revision':8}
            observed = {'slot':target,'boot':'target-boot','config_branch':branch}
            committed = {'slot':slot,'job_id':job,'release_sha256':digest,'generation':str(generation),'operation_id':job}
            selected = {'slot':slot,'job_id':job,'release_sha256':digest,'install_generation':str(generation),'install_operation_id':job,
                        'initial_version':branch['version'],'branch_id':branch['branch_id'],
                        'prepared':{'operation_id':operation,'plan_sha256':scenario['plan_sha256']}}
            cow.write(root/'context/install-context.json', {'slots':[committed]})
            selection = root/'selection/selection.json'
            cow.write(selection, {'slots':[selected]})
            release_name = target+str(generation)
            release = {'release_id':release_name,'manifest_sha256':digest,'bundle_sha256':'9'*64}
            releases = root/'releases.json'
            cow.write(releases, {'releases':{release_name:release}})
            reference = {'format_version':2,'slot':slot,'archive_job':job,'install_generation':str(generation),
                         'install_operation_id':job,'job_id':job,**release}
            reference_path = root/'records'/f'{slot}-g{generation}-{job}.json'
            cow.write(reference_path, reference)
            environ = (f'BOOT_ORDER={target} {source}\nBOOT_{target}_LEFT=0\nBOOT_{source}_LEFT=2\n'
                       f'SBK_TRIAL_GENERATION={generation}\nSBK_TRIAL_BOOT=source-boot\nSBK_TRIAL_OP={scenario["trial_operation"]}\n')
            with patch.multiple(cow, ROOT=root, Path=lambda path: releases if path == '/payload/releases.json' else Path(path)), \
                    patch.object(cow, 'emit') as emit, patch.object(cow.subprocess, 'check_output', return_value=environ) as read:
                cow.successor_target_boot(scenario, observed)
                read.assert_called_once_with(['/bin/fw_printenv','-c','/etc/fw_env.config','-l','/run'],text=True)
                self.assertEqual(emit.call_args.kwargs['job'], job)
                self.assertFalse(emit.call_args.kwargs['counter_rearmed'])
                witness = {'source_boot':'factory-boot','witness_sha256':'b'*64,'profile_sha256':'c'*64,
                           'predecessor_cursor':1,'predecessor_sequence':10}
                with_data = scenario | {'pre_ota_services':witness}
                cow.successor_target_boot(with_data, observed)
                self.assertIs(with_data['pre_ota_services'], witness)
                self.assertEqual(emit.call_args.kwargs['plan_sha256'], scenario['plan_sha256'])
                with self.assertRaisesRegex(RuntimeError, 'explicit pre-OTA witness scope'):
                    cow.successor_target_boot(scenario | {'pre_ota_services':None}, observed)
                with self.assertRaisesRegex(RuntimeError, 'explicit successor health request'):
                    cow.successor_target_boot(with_data | {'unknown':True}, observed)
                without_plan = {key:value for key,value in with_data.items() if key != 'plan_sha256'}
                with self.assertRaisesRegex(RuntimeError, 'explicit successor health request'):
                    cow.successor_target_boot(without_plan, observed)
                with self.assertRaisesRegex(RuntimeError, 'verified successor install plan'):
                    cow.successor_target_boot(scenario | {'plan_sha256':'a'*64}, observed)
                with self.assertRaisesRegex(RuntimeError, 'fresh actual successor Manager boot'):
                    cow.successor_target_boot(scenario, observed | {'boot':scenario['install_boot']})
                cow.write(selection, {'slots':[selected | {'job_id':'a'*32}]})
                with self.assertRaisesRegex(RuntimeError, 'exact committed installed branch'):
                    cow.successor_target_boot(scenario, observed)
                cow.write(selection, {'slots':[selected]})
                cow.write(reference_path, reference | {'archive_job':'a'*32})
                with self.assertRaisesRegex(RuntimeError, 'installed reference matches plan'):
                    cow.successor_target_boot(scenario, observed)
                cow.write(reference_path, reference)
                read.return_value = environ.replace(f'BOOT_{target}_LEFT=0',f'BOOT_{target}_LEFT=1')
                with self.assertRaisesRegex(RuntimeError, 'natural successor trial boot'):
                    cow.successor_target_boot(scenario, observed)
                self.assertEqual(emit.call_count, 2)

    def test_a2_target_confirmation_requires_main_receipt_committed_health_and_source_release(self):
        verify = self.runner['successor_confirmation_readback']
        boot, job, operation, sector = '2ed4f08d-367a-4465-b8a8-83ca06665eec','1'*32,'2'*32,'3'*64
        scenario = {'job':2,'job_id':job,'plan_sha256':'4'*64,'registry_revision':8}
        target = {'job':job,'generation':2,'plan_sha256':scenario['plan_sha256'],'boot':boot,'slot':'A','counter_rearmed':False}
        binding = {'boot':boot.replace('-',''),'slot':'A','operation':operation,'generation':2}
        window = {key:binding[key] for key in ('boot','slot','generation')} | {'storage_revision':6,'health_revision':1}
        main = {'operation':operation,'phase':3,'journal_phase':3,'reason':12}
        root = {'job':job,'boot':binding['boot'],'slot':'A','operation':operation,'readback_sha256':sector,'production_admission':False}
        health = binding | {'root_result':root,'updater_receipt':main,'health_window':window}
        result = {'state':'observed','error':0,'broker_error':0,'registry_revision':9,'production_admission':False}
        release = {'root_result':result,'confirmation':health.copy()}
        report = {'target':target,'health':health,'source_release':release}
        before = {'BOOT_ORDER':'A B','BOOT_A_LEFT':'1','BOOT_B_LEFT':'2','SBK_HEALTH_OP':'5'*32}
        after = before | {'BOOT_A_LEFT':'3','SBK_HEALTH_OP':operation,'SBK_HEALTH_BOOT':boot}
        verify(report,scenario,before,after,sector)
        b_root = root | {'slot':'B'}
        b_health = health | {'slot':'B','generation':3,'root_result':b_root,'health_window':window | {'slot':'B','generation':3}}
        b_report = {'target':target | {'slot':'B','generation':3}, 'health':b_health,
                    'source_release':release | {'confirmation':b_health}}
        b_before = before | {'BOOT_ORDER':'B A','BOOT_A_LEFT':'2','BOOT_B_LEFT':'1'}
        b_after = b_before | {'BOOT_B_LEFT':'3','SBK_HEALTH_OP':operation,'SBK_HEALTH_BOOT':boot}
        verify(b_report,scenario | {'job':3},b_before,b_after,sector)
        for changed, reason in (({'target':target | {'job':'0'*32}},'readback differs'),
                ({'health':health | {'updater_receipt':main | {'reason':0}}},'readback differs'),
                ({'source_release':release | {'root_result':result | {'registry_revision':8}}},'readback differs'),
                ({'source_release':release | {'confirmation':health | {'operation':'a'*32}}},'readback differs')):
            with self.subTest(changed=changed), self.assertRaisesRegex(ValueError, reason):
                verify(report | changed,scenario,before,after,sector)
        with self.assertRaisesRegex(ValueError, 'readback differs'):
            verify(report,scenario,before,after | {'BOOT_B_LEFT':'3'},sector)
        with self.assertRaisesRegex(ValueError, 'readback differs'):
            verify(report,scenario,before,after,'b'*64)
        window['generation'] = 1
        with self.assertRaisesRegex(ValueError, 'rolling health does not match'):
            verify(report,scenario,before,after,sector)

    def test_cow_archive_covers_successive_health_boots_without_changing_retention(self):
        archive = {'max_records': 256, 'max_db_pages': 128, 'retention_ms': 864_000_000,
                   'fixture_capture_ms': 200, 'fixture_flush_ms': 100, 'path': '/state/archive.db'}
        settings = {'iec104': {'archive': archive}, 'health_reporting': True}
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory)/'connector.json'
            config.write_text(json.dumps(settings))
            self.health['size_cow_service_archive'](config)
            updated = json.loads(config.read_text())
        self.assertEqual(updated, settings | {'iec104': {'archive': archive | {
            'max_records': 16_384, 'max_db_pages': 1_024}}})
        # Carry r21's 171 rows into four observed-boot intervals, with the
        # actual fixture cadence and the Supervisor's 120 s actor bound.
        bounded_rows = 171 + 4 * (120_000 // archive['fixture_capture_ms'])
        self.assertLess(bounded_rows, updated['iec104']['archive']['max_records'])

    def test_signed_health_policy_uses_postboot_trust_and_reserved_window(self):
        trust='/state/cow/postboot-root-trust.json'
        policy = self.health['health_window_policy']({'schema_version':3}, {'uid':21001,'gid':21001},
            self.reserve(), trust)
        self.assertEqual(policy['format'], 'sbk.edge.qemu.health-window-owner')
        self.assertEqual(policy['version'], 2)
        self.assertEqual(policy['records']['health_window_root'], policy['health_window_root'])
        self.assertEqual(policy['installed_trust'], trust)
        self.assertEqual(policy['mount_namespace'], 'inherited-private-lab')
        self.assertNotIn('cow_job', policy)

    def test_signed_health_policy_requires_absolute_postboot_trust(self):
        with self.assertRaisesRegex(RuntimeError, 'absolute postboot installed trust'):
            self.health['health_window_policy']({'schema_version':3}, {'uid':21001,'gid':21001},
                self.reserve(), 'relative-root-trust.json')
        self.assertEqual(self.runner['HEALTH_OWNER_HELPER'], 'sbk-edge-rauc-health-owner-window-lab')

    def test_signed_health_policy_requires_the_pre_reserved_window(self):
        reserve = self.reserve()
        del reserve['records']['health_window_root']
        with self.assertRaisesRegex(RuntimeError, 'absolute reserved health window'):
            self.health['health_window_policy']({}, {'uid':21001,'gid':21001}, reserve,
                '/state/cow/postboot-root-trust.json')

    def test_window_inspection_requires_committed_current_health(self):
        value = {'event':'uboot_health_window_inspected','version':1,'generation':1,'boot':'a'*32,
            'slot':'B','storage_revision':9,'health_revision':1,'pending':False,'recovery_only':False,
            'effect_dispatches':0,'production_admission':False}
        self.assertEqual(self.health['validate_health_window_inspection'](value,'B',1), value)
        for field, replacement in (('pending',True),('slot','A'),('health_revision',0),('production_admission',True)):
            changed = dict(value, **{field:replacement})
            with self.subTest(field=field), self.assertRaisesRegex(RuntimeError, 'committed rolling health inspection'):
                self.health['validate_health_window_inspection'](changed,'B',1)

    def test_inspection_subprocess_receives_only_the_read_only_v1_policy(self):
        foreground = self.health['health_window_policy']({'schema_version':3}, {'uid':21001,'gid':21001},
            self.reserve(), '/state/cow/postboot-root-trust.json')
        original = json.dumps(foreground)
        confirmed = {'slot':'B','generation':1,'boot':'a'*32,'job':'b'*32,'operation':'c'*32}
        summary = {**confirmed,'storage_revision':6,'health_revision':1}
        result = {key:value for key,value in summary.items() if key not in ('job','operation')}
        result.update({'event':'uboot_health_window_inspected','version':1,
                       'pending':False,'recovery_only':False,'effect_dispatches':0,'production_admission':False})
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            policy_path = work/'health-window-inspect.json'
            command = ['/bin/rauc-health-owner-lab','--inspect-config-window',str(policy_path)]
            inspect = self.health['inspect_health_window']
            with patch.object(subprocess, 'run', return_value=subprocess.CompletedProcess(command,0,json.dumps(result))) as invoke, \
                 patch.object(inspect.__globals__['time'], 'monotonic', return_value=10):
                unknown = dict(foreground, unexpected=True)
                missing = {key:value for key,value in foreground.items() if key != 'mount_namespace'}
                for malformed in (unknown, missing, dict(foreground,version=1)):
                    with self.assertRaisesRegex(RuntimeError, 'foreground rolling health policy'):
                        inspect(work,malformed,confirmed,15)
                invoke.assert_not_called()
                self.assertFalse(policy_path.exists())
                with self.assertRaisesRegex(RuntimeError, 'rolling health inspection deadline'):
                    inspect(work,foreground,confirmed,10)
                invoke.assert_not_called()
                self.assertEqual(inspect(work,foreground,confirmed,15),summary)
                invoke.assert_called_once_with(command,check=True,timeout=5,stdout=subprocess.PIPE,text=True)
            policy = json.loads(policy_path.read_text())
            expected = dict(foreground, version=1)
            del expected['identity']
            self.assertEqual(policy,expected)
        self.assertEqual(json.dumps(foreground),original)

    def test_signed_runner_requires_health_head_to_advance_after_reopen(self):
        first = {'generation':1,'boot':'a'*32,'slot':'B','storage_revision':9,'health_revision':1}
        second = {'generation':1,'boot':'b'*32,'slot':'B','storage_revision':15,'health_revision':2}
        self.assertEqual(self.runner['rolling_health_summary'](first,slot='B',boot='a'*32), first)
        self.assertEqual(self.runner['rolling_health_summary'](second,slot='B',boot='b'*32,previous=first), second)
        stale = dict(second, health_revision=1)
        with self.assertRaisesRegex(ValueError, 'head did not advance'):
            self.runner['rolling_health_summary'](stale,slot='B',boot='b'*32,previous=first)


class ServiceDataGate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        repo = RUNNER.parents[2]
        paths = [str(RUNNER.parent), str(repo/'tests/integration'), str(repo/'tests/qemu')]
        sys.path[:0] = paths
        try:
            import gateway_persistence_test

            cls.runner = runpy.run_path(str(RUNNER))
            cls.persistence = runpy.run_path(str(repo/'tests/integration/gateway_persistence_test.py'))
            cls.persistence_module = gateway_persistence_test
            cls.health = runpy.run_path(str(repo/'tests/integration/gateway_cow_health.py'))
        finally:
            del sys.path[:len(paths)]

    class ConnectorSocket:
        def __init__(self, power, quality, address=4660, point=1):
            body = struct.pack('<BBBBH',13,1,20,0,address) + point.to_bytes(3,'little') + struct.pack('<fB',power,quality)
            self.response = b'\x68\x04\x0b\x00\x00\x00' + bytes((0x68,len(body)+4)) + b'\x00'*4 + body
            self.timeouts = []

        def __enter__(self):
            return self

        def __exit__(self, *_):
            pass

        def settimeout(self, seconds):
            self.timeouts.append(seconds)

        def sendall(self, _):
            pass

        def recv(self, size):
            result, self.response = self.response[:size], self.response[size:]
            return result

    def test_pre_and_post_ota_config_reads_bind_each_manager_owner(self):
        read = self.persistence['committed_service_config']
        generation = 'a'*32
        manifest = json.dumps({'format':'sbk.config.generation','generation_id':generation,
                               'revision':'2','config_epoch':'b'*32,'files':[{'name':'policy.json','bytes':2,
                               'sha256':hashlib.sha256(b'{}').hexdigest(),'schema_id':'policy','schema_version':1}]}).encode()
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)
            for binding in (self.health['TIME_POLICY_BINDING'],self.health['POLLING_BINDING'],'local'):
                with self.subTest(binding=binding):
                    active = {'generation_id':generation,'revision':'2','manifest_sha256':hashlib.sha256(manifest).hexdigest()}
                    files = {path/'store.json':b'{"format_version":2}',
                             path/'bindings'/(binding+'.json'):json.dumps({'binding_id':binding,'active':active}).encode(),
                             path/'generations'/generation/'manifest.json':manifest,
                             path/'generations'/generation/'policy.json':b'{}'}
                    with patch.dict(read.__globals__,{'witness_file':lambda file, *_:files[file]}):
                        self.assertEqual(read(path,binding=binding)['revision'],2)
                        files[path/'bindings'/(binding+'.json')] = json.dumps({'binding_id':'foreign','active':active}).encode()
                        with self.assertRaisesRegex(ValueError,'service owner binding differs'):
                            read(path,binding=binding)

    def test_live_gi_retries_unready_samples_and_disconnects(self):
        read = self.persistence['await_iec104_live_telemetry']
        endpoint = ('198.51.100.2',2404)
        for first in (self.ConnectorSocket(0,0x80), self.ConnectorSocket(1,0), self.ConnectorSocket(2.5,0x80),
                      self.ConnectorSocket(2.5,0,address=1), self.ConnectorSocket(2.5,0,point=2), EOFError()):
            connection = self.ConnectorSocket(2.5,0)
            gateway = Mock()
            with self.subTest(first=first), patch.object(read.__globals__['socket'],'create_connection',side_effect=(first,connection)) as connect:
                read(gateway,endpoint,4660)
                self.assertEqual(connect.call_count,2)
                gateway.drain.assert_called_once()
                self.assertTrue(connection.timeouts)
                self.assertTrue(all(0 < seconds <= 2 for seconds in connection.timeouts))

    def test_live_gi_uses_one_deadline_when_quality_never_becomes_good(self):
        read = self.persistence['await_iec104_live_telemetry']
        clock = [50.0]

        def advance(timeout):
            clock[0] = min(58.0, round(clock[0] + timeout, 5))

        gateway = Mock()
        with patch.object(read.__globals__['time'],'monotonic',side_effect=lambda: clock[0]), \
             patch.object(read.__globals__['time'],'sleep',side_effect=advance), \
             patch.object(read.__globals__['socket'],'create_connection',side_effect=lambda *args,**kwargs: self.ConnectorSocket(2.5,0x80)):
            with self.assertRaisesRegex(RuntimeError, 'live GI deadline'):
                read(gateway,('198.51.100.2',2404),4660)
        self.assertEqual(clock[0],58.0)
        self.assertEqual(gateway.drain.call_count,80)

    def test_failed_live_gi_stops_services_and_leaves_witness_absent(self):
        from contextlib import ExitStack

        seed = self.health['seed_pre_ota_services']
        with tempfile.TemporaryDirectory() as directory, ExitStack() as stack:
            root = Path(directory)
            polling = root/'polling.json'
            polling.write_text('{}')
            (root/'manager-startup.json').write_text(json.dumps({'polling_factory':str(polling)}))
            connector = root/'connector.json'
            connector.write_text(json.dumps({'iec104':{'profile':'evn.2026-v1','common_address':4660,'address':'198.51.100.2'}}))
            settings = {'connector_settings':connector,'port':2404}
            gateway = Mock()
            gateway.command.side_effect = ({'revision':1},{'saved':True,'revision':2},{})
            witness = root/'witness.json'
            stack.enter_context(patch.object(seed.__globals__['cow'],'ROOT',root))
            # Keep the real temporary path absent at seed entry, then let the simulator create it.
            service_root = root/'service'

            def simulate(bootstrap):
                service_root.mkdir()
                bootstrap(settings,Mock())

            stack.enter_context(patch.dict(seed.__globals__,{'SERVICE_ROOT':service_root,'DATA_WITNESS':witness,
                'service_simulators':simulate,'launch':Mock(return_value=(gateway,None))}))
            stack.enter_context(patch.object(self.persistence_module,'save_time',return_value={}))
            stack.enter_context(patch.object(self.persistence_module,'await_iec104_live_telemetry',side_effect=RuntimeError('live GI deadline')))
            stop = stack.enter_context(patch.object(self.persistence_module,'stop'))
            publish = stack.enter_context(patch.object(self.persistence_module,'publish_cow_witness'))
            with self.assertRaisesRegex(RuntimeError, 'live GI deadline'):
                seed({'slot':'A'})
            stop.assert_called_once_with(gateway)
            self.assertEqual(gateway.command.call_count,3)
            publish.assert_not_called()
            self.assertFalse(witness.exists())

    def row(self):
        return {'event':'rl09_cow_verified_pre_ota_services','boot':'30000000-0000-0000-0000-000000000002','slot':'B','job':1,
                'profile_sha256':'a'*64,'witness_sha256':'b'*64,'polling_revision':2,'time_revision':2,'primary_revision':1,
                'rows':4,'cursor':5,'sequence':6,'credentials_preserved':True,'credential_values_exported':False,
                'production_admission':False}

    def test_host_binds_actual_post_ota_readback_to_pinned_preimage_and_boot(self):
        row = self.row()
        expected = {key:row[key] for key in ('profile_sha256','witness_sha256','polling_revision','time_revision','cursor','sequence')}
        expected['source_boot'] = '30000000-0000-0000-0000-000000000001'
        readback = self.runner['service_data_result']
        self.assertEqual(readback([row],row['event'],boot=row['boot'],slot='B',expected=expected),row)
        for events in ([], [row,row], [dict(row,boot=expected['source_boot'])], [dict(row,slot='A')], [dict(row,job=2)],
                       [dict(row,profile_sha256='c'*64)], [dict(row,witness_sha256='d'*64)], [dict(row,cursor=0)],
                       [dict(row,sequence=5)], [dict(row,polling_revision=3)], [dict(row,rows=3)],
                       [dict(row,credentials_preserved=False)], [dict(row,credential_values_exported=True)],
                       [{'event':row['event'],'pre_ota_persistent_stores_preservation_tested':True}]):
            with self.subTest(events=events), self.assertRaises(ValueError):
                readback(events,row['event'],boot=row['boot'],slot='B',expected=expected)
        with self.assertRaisesRegex(ValueError,'unexpected'):
            readback([row],row['event'],boot=row['boot'],slot='B',expected=False)

    def test_successor_data_gate_keeps_original_witness_and_predecessor_watermark(self):
        baseline = self.runner['successor_service_baseline']
        readback = self.runner['service_data_result']
        original = self.row()
        seed = {key:original[key] for key in ('profile_sha256','witness_sha256','polling_revision','time_revision','cursor','sequence')}
        seed['source_boot'] = '30000000-0000-0000-0000-000000000001'
        previous = original | {'job':2,'boot':'30000000-0000-0000-0000-000000000003','slot':'A','cursor':7,'sequence':9}
        current = previous | {'job':3,'boot':'30000000-0000-0000-0000-000000000004','slot':'B','cursor':8,'sequence':10}
        predecessor = {'generation':2,'slot':'A','boot':previous['boot'].replace('-','')}
        prior = {'target':{'boot':previous['boot'],'slot':'A'},'pre_ota_service_readback':previous}
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            path = output/'prior-target-health-report.json'
            def pin(report):
                path.write_text(json.dumps(report))
                return {'predecessor':predecessor,'prior_target_health_sha256':hashlib.sha256(path.read_bytes()).hexdigest()}
            installed = pin(prior) | {'pre_ota_services':seed}
            factory = {'pre_ota_services':seed}
            actual_seed, expected = baseline(output,installed,factory)
            self.assertEqual(actual_seed,seed)
            self.assertEqual(expected,seed | {'cursor':7,'sequence':9})
            self.assertEqual(readback([current],current['event'],boot=current['boot'],slot='B',job=3,expected=expected),current)
            for wrong in ({'cursor':6}, {'sequence':8}, {'job':2}, {'witness_sha256':'f'*64}):
                with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                    readback([current | wrong],current['event'],boot=current['boot'],slot='B',job=3,expected=expected)
            with self.assertRaisesRegex(ValueError, 'factory service witness'):
                baseline(output,pin(prior),factory)
            path.write_text('{}')
            with self.assertRaisesRegex(ValueError, 'pinned predecessor report'):
                baseline(output,installed,factory)
            for wrong_prior in (prior | {'target':{'boot':current['boot'],'slot':'B'}},
                                prior | {'pre_ota_service_readback':previous | {'job':1}},
                                {'target':prior['target'],'pre_ota_persistent_stores_preservation_tested':True}):
                with self.subTest(wrong_prior=wrong_prior), self.assertRaises(ValueError):
                    baseline(output,pin(wrong_prior) | {'pre_ota_services':seed},factory)
            self.assertEqual(baseline(output,pin({'target':prior['target']}),{}),(None,False))
            with self.assertRaisesRegex(ValueError,'unexpected'):
                baseline(output,pin(prior),{})

    def test_successor_guest_blocks_archive_regression_before_release(self):
        verify = self.health['verify_successor_archive_progress']
        verify({'cursor':7,'sequence':11},7,9)
        for cursor,sequence,previous_cursor,previous_sequence in ((6,11,7,9),(7,8,7,9),(9,8,7,9),(7,9,True,9),(7,9,8,7)):
            with self.subTest(cursor=cursor,sequence=sequence), self.assertRaisesRegex(RuntimeError,'archive cursor or sequence regressed'):
                verify({'cursor':cursor,'sequence':sequence},previous_cursor,previous_sequence)

    @unittest.skipUnless(os.geteuid() == 0, 'protected witness and archive fixture need Root')
    def test_witness_bytes_and_binding_must_match_independent_commitment(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'witness.json'
            boot = '30000000-0000-0000-0000-000000000001'
            value = {'format':'sbk.edge.qemu.pre-ota-service-witness-v1','job':1,'source_boot':boot,'source_slot':'A',
                     'profile_sha256':'a'*64,'primary':{'revision':1},'polling':{'revision':2},'time':{'revision':2},
                     'archive':{'cursor':3,'sequence':4,'rows':[[i,'b'*64] for i in (4,3,2,1)]},
                     'credentials':{'files':8},'owner_save':{'polling':True,'time':True,'iec104_cursor':True}}
            publish = self.persistence['publish_cow_witness']
            commitment = publish(path,value)
            with self.assertRaises(FileExistsError):
                publish(path,dict(value,job=2))
            readback = self.persistence['read_cow_witness']
            self.assertEqual(readback(path,commitment,job=1,source_boot=boot,profile_sha256='a'*64),value)
            for job, profile in ((2, 'a'*64), (1, 'c'*64)):
                with self.assertRaisesRegex(ValueError,'binding'):
                    readback(path,commitment,job=job,source_boot=boot,profile_sha256=profile)
            path.write_text(json.dumps(dict(value, job=2)))
            with self.assertRaisesRegex(ValueError,'commitment'):
                readback(path,commitment,job=1,source_boot=boot,profile_sha256='a'*64)
            path.unlink()
            with self.assertRaises(FileNotFoundError):
                readback(path,commitment,job=1,source_boot=boot,profile_sha256='a'*64)

    @unittest.skipUnless(os.geteuid() == 0, 'protected archive fixture need Root')
    def test_sqlite_requires_actual_saved_rows_and_nonregressing_cursor(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)/'archive.db'
            with sqlite3.connect(path) as db:
                db.executescript('CREATE TABLE station(id,identity,ca,sbk_lineage_format,sbk_lineage_id,'
                                 'sbk_lineage_origin,sbk_lineage_operation,cursor,last_seq);'
                                 'CREATE TABLE sample(seq,utc_ms,offset_min,valid,payload);')
                db.execute('INSERT INTO station VALUES(1,?,4660,1,?,"created",NULL,3,4)', (b'station',b'lineage'))
                db.executemany('INSERT INTO sample VALUES(?,?,?,?,?)', [(i,1000+i,420,1,b'payload') for i in range(1,5)])
            os.chown(path,21003,21003)
            station, rows = self.persistence['archive_state'](path)
            expected = {'lineage':self.persistence['archive_lineage_proof'](station),'cursor':3,'sequence':4,
                        'rows':[self.persistence['archive_sample_proof'](row) for row in rows]}
            oracle = self.persistence['verify_cow_archive']
            self.assertEqual(oracle(path,expected),{'rows':4,'cursor':3,'sequence':4})
            with sqlite3.connect(path) as db:
                db.execute('UPDATE station SET sbk_lineage_id=?',(b'lineage'.hex(),))
            with self.assertRaisesRegex(ValueError,'cursor'):
                oracle(path,expected)
            with sqlite3.connect(path) as db:
                db.execute('UPDATE station SET sbk_lineage_id=?',(b'lineage',))
                db.execute('UPDATE station SET cursor=0')
            with self.assertRaisesRegex(ValueError,'cursor'):
                oracle(path,expected)
            with sqlite3.connect(path) as db:
                db.execute('UPDATE station SET cursor=3')
                db.execute('DELETE FROM sample WHERE seq=2')
            with self.assertRaisesRegex(AssertionError,'archive rows'):
                oracle(path,expected)


if __name__=='__main__':
    if not sys.platform.startswith('linux') or not os.access('/var/tmp', os.W_OK):
        sys.exit(77)
    unittest.main()
