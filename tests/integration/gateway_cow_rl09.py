"""QEMU RL09 observer and factory fixture using the real COW Manager entry."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import runpy
import tempfile
import time
import traceback
from uuid import uuid4

ROOT = Path('/state/cow')
MANAGER = '/bin/sbk-edge-manager-config-lab'
FIXTURES = '/lab/tests/fixtures/config/site'


def require(value, message):
    if not value:
        raise RuntimeError(message)


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def write(path, value, mode=0o600):
    path.write_text(json.dumps(value, separators=(',', ':'))+'\n')
    path.chmod(mode)


def directory(path, uid=0, mode=0o700):
    path.mkdir(mode=mode)
    path.chmod(mode)
    os.chown(path, uid, uid)


def provision_health_root(path):
    directory(path)
    (path/'owner.lock').touch(mode=0o600, exist_ok=False)


def emit(event, **fields):
    print(json.dumps(dict(event=event, **fields), separators=(',', ':')), flush=True)


def b8_mode():
    marker = Path('/etc/sbk-cow-b8-lab')
    if not marker.is_file():
        return False
    require(marker.read_bytes() == b'branch-abandonment-v1\n', 'signed B8 lab scope')
    return True


def legacy_b8_factory():
    marker = Path('/etc/sbk-cow-b8-legacy')
    if not marker.is_file():
        return False
    require(b8_mode() and marker.read_bytes() == b'fallback-root-reader-v0\n' and
            Path('/etc/sbk-release').read_bytes() == b'rl09-A0\n', 'signed legacy B8 factory scope')
    return True


def initialize():
    require(not ROOT.exists(), 'fresh COW factory root')
    directory(ROOT, mode=0o755)
    for name in ('context', 'selection', 'records', 'retained', 'candidate',
                 'manager-candidate', 'metadata-jobs', 'record-jobs', 'lineage', 'health-windows'):
        directory(ROOT/name)
    for name in ('context', 'selection', 'records', 'metadata-jobs', 'record-jobs', 'lineage'):
        (ROOT/name/'owner.lock').touch(mode=0o600)
    if b8_mode():
        provision_health_root(ROOT/'abandonment')
    provision_health_root(ROOT/'health-windows'/'job-b')
    directory(ROOT/'manager', 21001)
    for name in ('legacy', 'registry', 'branches', 'keys', 'polling', 'ipc'):
        directory(ROOT/'manager'/name, 21001)
    branch_lock = ROOT/'manager/branches/owner.lock'
    branch_lock.touch(mode=0o600)
    os.chown(branch_lock, 21001, 21001)
    def manager_identity():
        os.setgroups([])
        os.setgid(21001)
        os.setuid(21001)
    factory = subprocess.run(['/bin/config-branch-factory-lab'], preexec_fn=manager_identity,
                             check=True, stdout=subprocess.PIPE, text=True, timeout=30)
    observed = json.loads(factory.stdout)
    require(observed['event']=='rl09_factory_manager', 'factory source initialized')
    for action in ('keys', 'runtime-key'):
        subprocess.run([MANAGER, action, ROOT/'manager/keys'], preexec_fn=manager_identity,
                       check=True, stdout=subprocess.DEVNULL, timeout=10)
    document = json.loads(Path('/payload/releases.json').read_text())
    entries = []
    selections = []
    trust_slots = []
    for slot, release, archive_job in (('slot-a','A0','1'*32), ('slot-b','B0','2'*32)):
        row = document['releases'][release]
        archive = Path('/payload')/(release+'.raucb')
        require(sha(archive)==row['bundle_sha256'], 'factory archive digest')
        base = ROOT/'retained'/slot
        directory(base)
        (base/'owner.lock').touch(mode=0o600)
        stem = slot+'-g0-'+row['manifest_sha256']
        stage = base/stem
        directory(stage)
        subprocess.run(['/bin/ota-stage-probe', stage, archive, archive_job,
                        row['bundle_sha256'], str(row['bundle_bytes'])], check=True, timeout=30)
        reference = {'format':'sbk.edge.installed-release', 'format_version':2, 'revision':'1',
            'slot':slot, 'release_id':row['release_id'], 'install_generation':'0',
            'install_operation_id':None, 'job_id':None, 'archive_job':archive_job,
            'bundle_bytes':str(row['bundle_bytes']), 'manifest_sha256':row['manifest_sha256'],
            'bundle_sha256':row['bundle_sha256'],
            'components':[{'id':key,'path':path} for key,path in document['components'].items()]}
        write(ROOT/'records'/(stem+'.json'), reference)
        entries.append({'slot':slot, 'release_sha256':row['manifest_sha256'],
                        'generation':'0', 'operation_id':None, 'job_id':None})
        selections.append({'slot':slot, 'release_sha256':row['manifest_sha256'],
            'install_generation':'0', 'install_operation_id':None, 'job_id':None,
            'branch_id':'4'*32, 'reset_epoch':'6'*32, 'reset_generation':'1',
            'initial_version':observed['version'], 'prepared':None})
        trust_slots.append({'slot':slot, 'record_root':str(ROOT/'records'),
                            'retained_stage_root':str(base)})
    write(ROOT/'context/install-context.json',
          {'format':'sbk.update.committed-install-context', 'version':1, 'context_id':'9'*32,
           'revision':'1', 'slots':entries})
    write(ROOT/'selection/selection.json',
          {'format':'sbk.config.boot-selection', 'version':1, 'selection_id':'a'*32,
           'registry_id':'5'*32, 'revision':'1', 'slots':selections})
    (ROOT/'ca.pem').write_bytes(Path('/etc/rauc-guard-lab-ca.pem').read_bytes())
    (ROOT/'ca.pem').chmod(0o600)
    (ROOT/'identity.bin').write_bytes(os.urandom(32))
    (ROOT/'identity.bin').chmod(0o600)
    (ROOT/'credential.bin').write_bytes(os.urandom(32))
    (ROOT/'credential.bin').chmod(0o600)
    platform = json.loads(Path('/payload/platform.json').read_text())
    write(ROOT/'update-platform.json', platform)
    write(ROOT/'factory.json', dict(observed, trust_slots=trust_slots,
        identity_sha256=sha(ROOT/'identity.bin'), credential_sha256=sha(ROOT/'credential.bin')))


def startup_probe():
    require(os.getuid()==os.geteuid()==0 and os.uname().machine=='aarch64', 'QEMU ARM64 Root')
    require(Path('/etc/sbk-cow-rl09-lab').read_text()=='factory-and-boot-v1\n', 'RL09 marker')
    if not ROOT.exists():
        initialize()
    factory = json.loads((ROOT/'factory.json').read_text())
    slot = Path('/etc/sbk-slot').read_text().strip().lower()
    require(slot in ('a','b'), 'boot slot')
    def tool(name):
        path = '/bin/'+name
        return {'path':path, 'sha256':sha(path)}
    active_slot = 'slot-'+slot
    trust_slots = [dict(row, component_root='/' if row['slot']==active_slot else
                        '/run/sbk/slots/'+row['slot'])
                   for row in factory['trust_slots']]
    trust = {'format':'sbk.edge.installed-trust', 'format_version':2, 'revision':'1',
        'verifier':{'reader':tool('sbk-edge-rauc-reader'), 'sandbox':tool('sbk-edge-ota-reader-sandbox'),
                    'unsquashfs':tool('unsquashfs'),
                    'keyring':{'path':str(ROOT/'ca.pem'), 'sha256':sha(ROOT/'ca.pem')},
                    'library_directory':'/lib'},
        'platform':{'root':str(ROOT),'path':'update-platform.json'},
        'candidate_stage':str(ROOT/'manager-candidate'), 'slots':trust_slots,
        'limits':{'artifact_bytes':str(64*1024*1024), 'stage_quota_bytes':str(128*1024*1024),
                  'reserve_free_bytes':'0', 'component_bytes':str(32*1024*1024),
                  'total_component_bytes':str(128*1024*1024), 'prepare_timeout_ms':30000}}
    write(ROOT/'manager-trust.json', trust)
    catalog = {'schema_version':1, 'profiles':[
        {'id':name, 'revision':1, 'path':'/lab/configs/device-profiles/'+leaf}
        for name,leaf in [('schneider.pm5300','schneider-pm5300-v1.json')]]}
    polling = {'schema_version':1, 'poll_interval_ms':200, 'max_age_ms':1000, 'max_skew_ms':500,
        'tcp_endpoints':[], 'devices':[{'id':101, 'role':'pcc',
            'profile':{'id':'schneider.pm5300','revision':1}, 'transport':'rtu',
            'endpoint':'rs485_1', 'unit':1, 'power_point':'ac.active_power.total', 'inverted':False}]}
    profile = Path(FIXTURES)/'rl10-t08-polling.json'
    profile_sha = None
    if profile.is_file():
        from gateway_cow_fallback import read
        raw = read(profile)
        requested = json.loads(raw)
        require(requested == dict(polling, tcp_endpoints=[{'id':'pcs','address':'127.0.0.1','port':15020}],
            devices=polling['devices'] + [{'id':203, 'role':'pcs', 'profile':{'id':'eh12.emu','revision':1},
                'transport':'tcp', 'endpoint':'pcs', 'unit':1, 'power_point':'battery.active_power', 'inverted':False}]),
            'explicit signed B1 optional PCS profile')
        polling = requested
        profile_sha = hashlib.sha256(raw).hexdigest()
        catalog['profiles'].append({'id':'eh12.emu','revision':1,'path':'/lab/configs/device-profiles/eh12-emu-v1.json'})
    write(ROOT/'catalog.json', catalog, 0o644)
    write(ROOT/'polling-factory.json', polling, 0o644)
    policy = json.loads(Path('/etc/sbk-boot-source.json').read_text())
    startup = {'schema_version':1, 'store':str(ROOT/'manager/legacy'),
        'endpoint':str(ROOT/'manager/ipc'), 'keys':str(ROOT/'manager/keys'),
        'network':FIXTURES+'/network-2eth.json', 'fixtures':FIXTURES,
        'polling_store':str(ROOT/'manager/polling'), 'catalog':str(ROOT/'catalog.json'),
        'polling_factory':str(ROOT/'polling-factory.json'),
        'config_branches':{'uid':21001,'gid':21001,'install_context_root':str(ROOT/'context'),
            'selection_root':str(ROOT/'selection'),'registry_root':str(ROOT/'manager/registry'),
            'branches_root':str(ROOT/'manager/branches'),'legacy_branch_id':'4'*32,
            'installed_trust':str(ROOT/'manager-trust.json'),
            'boot_policy':{key:value for key,value in policy.items() if key not in ('format','version')}}}
    if b8_mode() and not legacy_b8_factory():
        startup['config_branches']['abandonment_root'] = str(ROOT/'abandonment')
    write(ROOT/'manager-startup.json', startup)
    seeded = ROOT/'polling-factory-initialized.json'
    if not seeded.exists():
        factory_startup = {key:value for key,value in startup.items() if key!='config_branches'}
        write(ROOT/'factory-manager-startup.json', factory_startup, 0o644)
        def factory_identity():
            os.setgroups([])
            os.setgid(21001)
            os.setuid(21001)
        factory_child = subprocess.Popen([MANAGER, 'run-config', ROOT/'factory-manager-startup.json'],
            preexec_fn=factory_identity, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        try:
            require(select.select([factory_child.stdout], [], [], 35)[0], 'factory Manager startup deadline')
            first = json.loads(factory_child.stdout.readline())
            require(first.get('event')=='listening', 'factory Manager '+str(first))
            factory_child.communicate('quit\n', timeout=12)
            require(factory_child.returncode==0, 'factory Manager clean stop')
            write(seeded, {'factory_provisioned':True, 'boot_authority':False})
        finally:
            if factory_child.poll() is None:
                factory_child.terminate()
                factory_child.wait(timeout=10)
    child = subprocess.Popen([MANAGER, 'run-config-cow', ROOT/'manager-startup.json'],
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    try:
        deadline = time.monotonic()+35
        while True:
            require(time.monotonic()<deadline, 'Manager boot handoff deadline')
            require(select.select([child.stdout], [], [], 1)[0] or child.poll() is None, 'Manager boot failed')
            if not select.select([child.stdout], [], [], 0)[0]:
                continue
            line = child.stdout.readline()
            require(bool(line), 'Manager closed before listening')
            value = json.loads(line)
            if value.get('event')=='listening':
                break
            require(value.get('event')!='lab_failure', 'Manager boot failure '+str(value))
        identity = Path('/proc')/str(child.pid)/'status'
        fields = dict(line.split(':',1) for line in identity.read_text().splitlines() if ':' in line)
        require(fields['Uid'].split()==['21001']*4 and fields['Gid'].split()==['21001']*4, 'Manager credentials')
        require(all(int(fields[name].strip(),16)==0 for name in ('CapPrm','CapEff','CapAmb')), 'Manager capabilities')
        child.stdin.write('status\nquit\n')
        child.stdin.flush()
        output = child.communicate(timeout=12)[0]
        require(child.returncode==0, 'Manager stopped cleanly')
        status = next(json.loads(line) for line in output.splitlines() if json.loads(line).get('event')=='status')
        selection = json.loads((ROOT/'selection/selection.json').read_text())
        selected = next(row for row in selection['slots'] if row['slot']=='slot-'+slot)
        require(status['revision']==int(selected['initial_version']['revision']), 'selected config revision')
        branch = value.get('config_branch')
        if branch is not None:
            require(branch=={'branch_id':selected['branch_id'], 'version':selected['initial_version']},
                    'actual Manager branch and full version match committed selection')
        require(sha(ROOT/'identity.bin')==factory['identity_sha256'] and
                sha(ROOT/'credential.bin')==factory['credential_sha256'], 'factory identity preserved')
        observed = dict(slot=slot.upper(), boot=Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
             actual_boot_issuer=True, manager_uid=21001, manager_capabilities=0,
             revision=status['revision'], config_branch=branch, identity_sha256=factory['identity_sha256'],
             credential_sha256=factory['credential_sha256'], production_admission=False)
        if b8_mode():
            from ota_root_readers import measure
            legacy = Path('/etc/sbk-cow-b8-legacy')
            if legacy.exists():
                require(slot=='a' and legacy.read_bytes()==b'fallback-root-reader-v0\n', 'explicit signed legacy fallback fixture')
            reader = measure(Path('/bin/rauc-health-owner-lab'), require_b8=not legacy.exists())
            require(reader == json.loads(Path('/etc/sbk-root-reader.json').read_bytes()), 'signed Root B8 reader')
            index = ROOT/'abandonment/index.json'
            observed['b8_readers'] = {'root_sha256':reader['helper']['sha256'], 'manager_sha256':sha(MANAGER)}
            observed['b8_index_sha256'] = sha(index) if index.is_file() else None
        if profile_sha is not None:
            observed['rl10_polling_profile_sha256'] = profile_sha
        emit('rl09_cow_startup', **observed)
        return observed
    finally:
        if child.poll() is None:
            child.terminate()
            child.wait(timeout=10)


def inspect_prepared(scenario):
    require(scenario=={'mode':'inspect-prepared', 'job':1}, 'explicit read-only prepared scenario')
    require(Path('/etc/sbk-slot').read_text()=='A\n', 'prepared inspection source boot')
    registry_path = ROOT/'manager/registry/registry.json'
    registry_before = sha(registry_path)
    registry = json.loads(registry_path.read_text())
    require(registry['revision']=='4' and len(registry['jobs'])==1 and
            registry['jobs'][0]['prepared'] is not None and registry['maintenance']['release'] is None,
            'inspect the committed job without writing')
    work = ROOT/'job-1'
    policy = json.loads((work/'install.json').read_text())
    peers = policy['manager']
    startup = json.loads((ROOT/'manager-startup.json').read_text())
    startup['root_install'] = {'peer_key':peers['manager_peer_key'],
        'prepared_peer_key':peers['manager_prepared_peer_key'],
        'plan_path':policy['scope']['plan_path'], 'actor_id':policy['scope']['actor_id']}
    manager_path = work/'observer-manager.json'
    write(manager_path, startup)
    readers = {key:peers[key] for key in ('directory','secret_key','public_key','server_key',
                                        'prepared_secret_key','prepared_public_key')}
    observer_policy = work/'observer.json'
    write(observer_policy, {'format':'sbk.edge.config-branch-observer','version':1,
        'plan_path':policy['scope']['plan_path'],'manager':readers})
    metadata = json.loads(Path('/payload/observer-package.json').read_text())
    executable = Path('/payload/config-branch-observer-lab')
    require(metadata=={'path':str(executable), 'sha256':sha(executable)}, 'pinned LAB observer')
    os.setgroups([21001]) # Same explicit endpoint membership as the Root writer.
    child = subprocess.Popen([MANAGER,'run-config-cow',manager_path],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    try:
        require(select.select([child.stdout], [], [], 35)[0], 'observer Manager startup deadline')
        ready = json.loads(child.stdout.readline())
        require(ready.get('event')=='listening', 'observer Manager '+str(ready))
        observed = subprocess.run([executable,observer_policy], check=True, timeout=15,
                                  stdout=subprocess.PIPE, text=True)
        require(len(observed.stdout)<4096, 'bounded branch observer result')
        observation = json.loads(observed.stdout)
        require(observation['event']=='rl09_branch_observation' and observation['write_dispatched'] is False,
                'read-only branch observer result')
        print(observed.stdout, end='', flush=True)
        child.communicate('quit\n', timeout=12)
        require(child.returncode==0, 'observer Manager clean stop')
    finally:
        if child.poll() is None:
            child.terminate()
            child.wait(timeout=10)
    require(sha(registry_path)==registry_before, 'observer preserves registry bytes')
    emit('rl09_prepared_inspection_complete', registry_revision=4, write_dispatched=False,
         production_admission=False)
    return observation


def activate_installed(scenario):
    require(scenario=={'mode':'activate-installed','job':1}, 'explicit installed activation scenario')
    require(Path('/etc/sbk-slot').read_text()=='A\n', 'activation source boot')
    registry = json.loads((ROOT/'manager/registry/registry.json').read_text())
    require(registry['revision']=='4' and registry['jobs'][0]['prepared'] is not None and
            registry['maintenance']['release'] is None, 'activation keeps exact held/prepared registry')
    references = list((ROOT/'records').glob('slot-b-g1-*.json'))
    require(len(references)==1, 'published target reference')
    reference = json.loads(references[0].read_text())
    release = json.loads(Path('/payload/releases.json').read_text())['releases']['B1']
    require(reference['manifest_sha256']==release['manifest_sha256'] and reference['job_id']=='b'*32,
            'activation installed reference lineage')
    actors = json.loads(Path('/payload/recovery-package.json').read_text())
    executable = Path('/payload/root-actors/rauc-trial-lab')
    require(actors=={'path':str(executable),'sha256':sha(executable)}, 'pinned activation actor')
    supervisor = runpy.run_path('/payload/sbk-edge-supervisor.py')
    policy = json.loads((ROOT/'job-1/activate.json').read_text())
    policy['scope']['registry_revision']=4
    template = json.loads((ROOT/'manager-startup.json').read_text())
    os.setgroups([21001])
    with tempfile.TemporaryDirectory(prefix='sbk-config-cow-activation-',dir='/run') as transient:
        result = supervisor['run_cow_phase']('activate',policy,template,executable,MANAGER,Path(transient),lambda:False)
    require(result.get('production_admission') is False and result['receipt']['generation']==1 and
            result['receipt']['outcome']=='activated' and not result['receipt']['recovered'], 'actual activation receipt')
    require(all(json.loads((ROOT/path).read_text())['revision']=='2' for path in
                ('context/install-context.json','selection/selection.json')), 'activation publishes context/selection')
    emit('rl09_cow_activated',job='b'*32,generation=1,root_result=result,production_admission=False)




def recover_installed(scenario):
    require(scenario=={'mode':'recover-installed','job':1}, 'explicit installed recovery scenario')
    require(Path('/etc/sbk-slot').read_text()=='A\n', 'installed recovery source boot')
    work = ROOT/'job-1'
    reserve = json.loads((work/'reserve.json').read_text())
    policy = {key:reserve[key] for key in ('version','plan_path','metadata','records','installed_trust')}
    policy['format'] = 'sbk.edge.rauc-config-recovery'
    path = work/'recovery.json'
    write(path,policy)
    package = json.loads(Path('/payload/recovery-package.json').read_text())
    executable = Path('/payload/root-actors/rauc-trial-lab')
    require(package=={'path':str(executable),'sha256':sha(executable)}, 'pinned recovery actor')
    subprocess.run(['/bin/busybox','mount','--bind','/payload/job-1','/bundle'], check=True)
    subprocess.run(['/bin/busybox','mount','--bind','/bundle/policy.json','/etc/sbk-install-policy.json'], check=True)
    try:
        result = subprocess.run([executable,'--recover-config-generation',path], check=True,
            stdout=subprocess.PIPE, text=True, timeout=90)
        require(len(result.stdout)<16384, 'bounded recovery output')
        print(result.stdout,end='',flush=True)
        reports = [json.loads(line) for line in result.stdout.splitlines() if line.startswith('{')]
        require(len(reports)==1 and reports[0]['event']=='config_generation_recovery' and
            reports[0]['phase']=='installed' and reports[0]['effect_dispatches']==0 and
            reports[0]['receipt']['outcome']=='installed' and not reports[0]['receipt']['recovered'],
            'recovery preserves the original clean install receipt without dispatch')
    finally:
        subprocess.run(['/bin/busybox','umount','/etc/sbk-install-policy.json'], check=True)
        subprocess.run(['/bin/busybox','umount','/bundle'], check=True)
    references = list((ROOT/'records').glob('slot-b-g1-*.json'))
    require(len(references)==1 and not list((ROOT/'records').glob('slot-b-g1-*.json.pending')),
            'installed reference published exactly once')
    reference = json.loads(references[0].read_text())
    release = json.loads(Path('/payload/releases.json').read_text())['releases']['B1']
    require(reference['manifest_sha256']==release['manifest_sha256'] and reference['install_generation']=='1' and
            reference['job_id']=='b'*32 and reference['install_operation_id']=='b'*32, 'published installed lineage')
    emit('rl09_cow_publication_recovered', job='b'*32, generation=1, effect_dispatches=0,
         production_admission=False)


def resume_signed_prepared(scenario):
    require(scenario=={'mode':'resume-signed-prepared','job':1}, 'explicit signed prepared resume')
    require(Path('/etc/sbk-slot').read_text()=='A\n' and not Path('/payload/actor-package.json').exists(),
            'signed source actors without payload replacements')
    registry_path=ROOT/'manager/registry/registry.json'
    before=sha(registry_path)
    registry=json.loads(registry_path.read_text())
    require(registry['revision']=='4' and len(registry['jobs'])==1 and
            registry['jobs'][0]['prepared'] is not None and registry['maintenance']['release'] is None,
            'resume exact committed prepared job')
    require(all(json.loads((ROOT/path).read_text())['revision']=='1' for path in
                ('context/install-context.json','selection/selection.json')), 'no previous publication')
    require({path.name for path in Path('/state/nor-guard').iterdir()}=={'owner.lock'}, 'no previous install intent')
    supervisor=runpy.run_path('/payload/sbk-edge-supervisor.py')
    template=json.loads((ROOT/'manager-startup.json').read_text())
    work=ROOT/'job-1'
    os.setgroups([21001])
    subprocess.run(['/bin/busybox','mount','--bind','/payload/job-1','/bundle'],check=True)
    subprocess.run(['/bin/busybox','mount','--bind','/bundle/policy.json','/etc/sbk-install-policy.json'],check=True)
    Path('/dev/mapper').mkdir(exist_ok=True)
    if not Path('/dev/mapper/control').exists():
        os.mknod('/dev/mapper/control',0o20600,os.makedev(10,236))
    try:
        with tempfile.TemporaryDirectory(prefix='sbk-cow-signed-resume-',dir='/run') as transient:
            for phase,executable in (('prepare','/bin/rauc-trial-lab'),
                    ('install','/bin/rauc-install-lab'),('activate','/bin/rauc-trial-lab')):
                policy=json.loads((work/(phase+'.json')).read_text())
                policy['scope']['registry_revision']=4
                emit('config_cow_phase_started',phase=phase,job='b'*32,resume=True,production_admission=False)
                try:
                    result=supervisor['run_cow_phase'](phase,policy,template,executable,MANAGER,Path(transient),lambda:False)
                except supervisor['COW_ERRORS'] as error:
                    supervisor['report_cow_failure'](error)
                    raise
                require(result.get('production_admission') is False,'native resume result')
                if phase=='prepare':
                    require(result['state']=='observed' and result['registry_revision']==4 and
                            sha(registry_path)==before,'idempotent prepared observation preserves registry')
                else:
                    receipt=result['receipt']
                    require(receipt['generation']==1 and not receipt['recovered'] and
                        receipt['outcome']==('installed' if phase=='install' else 'activated'),'native signed resume receipt')
                emit('config_cow_phase_completed',phase=phase,job='b'*32,generation=1,registry_revision=4,
                    root_result=result,resume=True,production_admission=False)
    finally:
        subprocess.run(['/bin/busybox','umount','/etc/sbk-install-policy.json'],check=True)
        subprocess.run(['/bin/busybox','umount','/bundle'],check=True)
    factory=json.loads((ROOT/'factory.json').read_text())
    require(sha(ROOT/'identity.bin')==factory['identity_sha256'] and
            sha(ROOT/'credential.bin')==factory['credential_sha256'],'signed resume preserves identity')
    emit('rl09_cow_installed',job='b'*32,generation=1,source_slot='A',target_slot='B',
        identity_preserved=True,credential_preserved=True,resumed_from_prepared=True,production_admission=False)


def resume_prepared_install(scenario):
    require(scenario=={'mode':'resume-prepared-install','job':1}, 'explicit prepared resume scenario')
    observed = inspect_prepared({'mode':'inspect-prepared','job':1})
    require(observed['source_verified'] and observed['prepared_verified'] and
            observed['source_error']==observed['prepared_error']==0 and observed['registry_revision']==4,
            'resume requires actual held source and verified prepared receipt')
    require(all(json.loads((ROOT/path).read_text())['revision']=='1' for path in
                ('context/install-context.json','selection/selection.json')), 'no previous publication')
    require({path.name for path in Path('/state/nor-guard').iterdir()}=={'owner.lock'}, 'no previous install intent')
    work = ROOT/'job-1'
    actors = json.loads(Path('/payload/actor-package.json').read_text())
    require(actors['format']=='sbk.edge.qemu.actor-package' and actors['version']==1 and
            set(actors['actors'])=={'installer','trial'}, 'explicit resume LAB actors')
    for name, actor in actors['actors'].items():
        require(actor['path']=='/payload/root-actors/rauc-'+('install' if name=='installer' else 'trial')+'-lab' and
                sha(actor['path'])==actor['sha256'], 'pinned resume actors')
    supervisor = runpy.run_path('/payload/sbk-edge-supervisor.py')
    template = json.loads((ROOT/'manager-startup.json').read_text())
    subprocess.run(['/bin/busybox','mount','--bind','/payload/job-1','/bundle'], check=True)
    subprocess.run(['/bin/busybox','mount','--bind','/bundle/policy.json','/etc/sbk-install-policy.json'], check=True)
    Path('/dev/mapper').mkdir(exist_ok=True)
    if not Path('/dev/mapper/control').exists():
        os.mknod('/dev/mapper/control',0o20600,os.makedev(10,236))
    try:
        with tempfile.TemporaryDirectory(prefix='sbk-config-cow-resume-',dir='/run') as transient:
            for phase, role, outcome in (('install','installer','installed'),('activate','trial','activated')):
                policy = json.loads((work/(phase+'.json')).read_text())
                policy['scope']['registry_revision'] = observed['registry_revision']
                emit('config_cow_phase_started', phase=phase, job='b'*32, resume=True, production_admission=False)
                result = supervisor['run_cow_phase'](phase,policy,template,actors['actors'][role]['path'],
                    MANAGER,Path(transient),lambda:False)
                require(result.get('production_admission') is False and result['receipt']['generation']==1 and
                        result['receipt']['outcome']==outcome and not result['receipt']['recovered'], 'native resume receipt')
                emit('config_cow_phase_completed', phase=phase, job='b'*32, generation=1, registry_revision=4,
                     root_result=result, resume=True, production_admission=False)
    finally:
        subprocess.run(['/bin/busybox','umount','/etc/sbk-install-policy.json'], check=True)
        subprocess.run(['/bin/busybox','umount','/bundle'], check=True)
    factory = json.loads((ROOT/'factory.json').read_text())
    require(sha(ROOT/'identity.bin')==factory['identity_sha256'] and
            sha(ROOT/'credential.bin')==factory['credential_sha256'], 'resume preserves factory identity')
    emit('rl09_cow_installed', job='b'*32, generation=1, source_slot='A', target_slot='B',
         identity_preserved=True, credential_preserved=True, resumed_from_prepared=True, production_admission=False)


def successor_branch_plan(source, predecessor, candidate):
    """Build a plan for the single-binding, non-reset LAB store."""
    version = source['expected']
    if (type(source['binding_count']) is not int or source['binding_count'] != 1 or
            type(source['store_format']) is not int or source['store_format'] not in (1, 2) or
            source['reset_present'] is not False or source['reset_protocol_present'] is not False or
            version['binding_id'] != 'local'):
        raise ValueError('successor branch plan requires a single local binding without reset')
    if ({'branch_id':source['branch_id'], 'version':version} != predecessor['config_branch'] or
            candidate['slot'] not in ('A', 'B') or candidate['slot'] == predecessor['slot'] or
            candidate['generation'] != predecessor['generation'] + 1 or
            candidate['release'] != candidate['slot'] + str(candidate['generation'])):
        raise ValueError('successor branch plan predecessor or candidate differs')
    if any(type(digest) is not str or len(digest) != 64 or digest == '0'*64 or
           any(char not in '0123456789abcdef' for char in digest)
           for digest in (source['inventory_sha256'], source['hardware_sha256'], source['content_sha256'],
                          candidate['manifest_sha256'])):
        raise ValueError('successor branch plan digest differs')
    plan = {'format':'sbk.config.branch-plan', 'format_version':1, 'job_id':uuid4().hex,
            'operation_id':uuid4().hex, 'owner_id':'manager.config', 'migration_id':'single-root-to-branches-v1',
            'source':{'branch_id':source['branch_id'], 'expected':version,
                      'inventory_sha256':source['inventory_sha256'], 'store_format':source['store_format'],
                      'completed_reset':None},
            'target':{name:uuid4().hex for name in ('branch_id', 'store_id', 'config_epoch')},
            'target_release_sha256':candidate['manifest_sha256'],
            'bindings':[{'binding_id':'local', 'source_generation_id':version['generation_id'],
                         'source_revision':version['revision'], 'target_generation_id':uuid4().hex,
                         'hardware_sha256':source['hardware_sha256'], 'content_sha256':source['content_sha256']}]}
    return json.dumps(plan, sort_keys=True, separators=(',', ':')) + '\n'


def cow_install_policies(plan_path, plan, release, metadata, records, registry):
    source = plan['source']
    active_version = dict(source['expected'], revision=int(source['expected']['revision']))
    scope = {'plan_path':str(plan_path), 'actor_id':'7'*32, 'trace_id':'8'*32}
    writer = dict(scope, registry_id=registry['registry_id'], reset_epoch=registry['reset_epoch'],
        reset_generation=int(registry['reset_generation']), active_branch_id=source['branch_id'], active_version=active_version)
    keys, manager_keys = ROOT/'root-keys', ROOT/'manager/keys'
    manager = {'directory':str(ROOT/'manager/ipc'), 'secret_key':str(keys/'observer.secret'),
        'public_key':str(keys/'observer.public'), 'server_key':str(keys/'server.public'),
        'manager_peer_key':str(manager_keys/'root-source.public'), 'preflight_ready':True}
    require(plan['target_release_sha256'] == release['manifest_sha256'], 'COW plan and signed candidate differ')
    common = {'version':1, 'metadata':metadata, 'records':records,
        'installed_trust':str(ROOT/'root-trust.json'),
        'candidate':'installed-catalog '+plan['job_id']+' '+release['bundle_sha256']+' '+str(release['bundle_bytes'])}
    policies = {'reserve':dict(common, format='sbk.edge.rauc-config-reserve', plan_path=str(plan_path))}
    for phase, action in (('hold','hold_source'), ('prepare','prepare')):
        binding = dict(writer, operation=action, operation_id=plan['operation_id'])
        if phase=='hold':
            binding['registry_revision'] = int(registry['revision'])
        policies[phase] = dict(common, format='sbk.edge.rauc-config-branch-writer', scope=binding, manager=manager)
    readers = dict(manager, prepared_secret_key=str(keys/'network.secret'),
        prepared_public_key=str(keys/'network.public'), manager_prepared_peer_key=str(manager_keys/'root-prepared.public'))
    install_readers = {key:value for key,value in readers.items() if key!='preflight_ready'}
    policies['install'] = dict(common, format='sbk.edge.rauc-config-install', scope=scope, manager=install_readers)
    policies['activate'] = dict(common, format='sbk.edge.rauc-config-activation', scope=scope, manager=readers)
    del policies['activate']['candidate']
    return policies


def successor_slots(generation):
    require(type(generation) is int and 2 <= generation <= 5, 'successor job requires generation 2–5')
    return ('A','B') if generation % 2 else ('B','A')


def successor_reservation_ready(events, plan, plan_sha, metadata, records, retained, generation):
    ready = [row for row in events if row.get('event') == 'config_branch_reservations_ready']
    gates = [row for row in events if row.get('event') == 'uboot_generation_candidate_gate']
    require(len(ready) == len(gates) == 1, 'one Root reader gate and reservation result required')
    result, gate = ready[0], gates[0]
    source, target = successor_slots(generation)
    expected = {'job':plan['job_id'], 'generation':generation, 'plan_sha256':plan_sha,
                'metadata_reservation_id':metadata['reservation_id'], 'record_reservation_id':records['reservation_id'],
                 'source_slot':'slot-'+source.lower(), 'target_slot':'slot-'+target.lower(), 'production_admission':False}
    transaction = gate['request']['transaction']
    require(all(result.get(key) == value for key,value in expected.items()) and
            gate['proof']['decision'] == 'compatible' and gate['persistent_unchanged'] is True and
            all(transaction.get(key) == value for key,value in {'inventory_sha256':retained['journal_sha256'],
                'generation':generation,'job':plan['job_id'],'source_slot':source,'target_slot':target}.items()) and
            gate['reader_quiesced'] is True,
            'Root successor reservation or retained journal binding differs')
    return result


@contextmanager
def successor_install_mounts(payload, native_policy):
    Path('/dev/mapper').mkdir(exist_ok=True)
    if not Path('/dev/mapper/control').exists():
        os.mknod('/dev/mapper/control', 0o20600, os.makedev(10,236))
    subprocess.run(['/bin/busybox','mount','--bind',payload,'/bundle'], check=True)
    try:
        subprocess.run(['/bin/busybox','mount','--bind',native_policy,'/etc/sbk-install-policy.json'], check=True)
        try:
            yield
        finally:
            subprocess.run(['/bin/busybox','umount','/etc/sbk-install-policy.json'], check=True)
    finally:
        subprocess.run(['/bin/busybox','umount','/bundle'], check=True)


def successor_deployment(work, policies, trust_path):
    for phase, policy in policies.items():
        write(work/(phase+'.json'), policy | {'installed_trust':str(trust_path)})
    deployment = {'format':'sbk.edge.cow-supervisor', 'version':1,
        'manager':{'executable':MANAGER, 'startup':str(ROOT/'manager-startup.json')},
        'installer':'/bin/rauc-install-lab', 'trial':'/bin/rauc-trial-lab',
        'policies':{phase:str(work/(phase+'.json')) for phase in policies}}
    path = work/'deployment.json'
    write(path, deployment)
    return path


def run_successor(scenario, observed):
    from gateway_cow_health import inspect_successor_source

    cancel_b8 = scenario['mode']=='b8-cancel-successor'
    fields={'mode','job','predecessor','template_sha256'}
    if cancel_b8 and 'b8_case' in scenario:
        fields.add('b8_case')
    require(set(scenario)==fields and scenario['mode'] in ('successor-reserve','successor-install','b8-cancel-successor'),
            'explicit signed successor job')
    generation = scenario['job']
    source_slot, target_slot = successor_slots(generation)
    predecessor = scenario['predecessor']
    require(observed['slot'] == predecessor['slot'] == source_slot and
            predecessor['generation'] == generation-1, 'signed successor predecessor or slot differs')
    install = scenario['mode'] == 'successor-install'
    case=scenario.get('b8_case','normal')
    case_generations={'normal':(2,3),'old-reader':(2,),'crash':(2,),'quota':(4,),'postclose-install':(4,)}
    require(not cancel_b8 or (b8_mode() and generation in case_generations.get(case,())),
            'B8 cancellation requires the specified signed predecessor')
    require(generation != 5 or install, 'B5 requires the integrated install and rollover path')
    work, payload = ROOT/(f'b8-cancel-{generation}' if cancel_b8 else f'job-{generation}'), Path('/payload/successor-reserve')
    require(not work.exists() and not work.is_symlink(), 'fresh successor workspace')
    release_name = target_slot+str(generation)
    release = json.loads(Path('/payload/releases.json').read_text())['releases'][release_name]
    require(release['slot'] == target_slot, 'signed successor release slot differs')
    template_path = payload/'policy-template.json'
    bundle = payload/'valid.raucb'
    require(0 < template_path.stat().st_size <= 4096 and sha(template_path) == scenario['template_sha256'] and
            bundle.stat().st_size == release['bundle_bytes'] and sha(bundle) == release['bundle_sha256'],
            'successor staged policy and bundle differ')
    native_policy = json.loads(template_path.read_text())
    require('job' not in native_policy and native_policy['release_sha256'] == release['manifest_sha256'] and
            native_policy['bundle_sha256'] == release['bundle_sha256'] and
            native_policy['image_sha256'] == release['image_sha256'], 'successor native policy does not bind candidate')
    source_request = {'mode':'successor-source', 'job':generation, 'predecessor':predecessor}
    if (install or cancel_b8) and generation == 3:
        source, retained = inspect_successor_source(source_request, observed, reclaim_factory=True)
    elif generation == 5:
        source, retained = inspect_successor_source(source_request, observed, reclaim_job5=True)
        require(retained['job5_rollover']['checkpoint'] == str(ROOT/'lineage'), 'B5 requires the committed rollover')
    else:
        source, retained = inspect_successor_source(source_request, observed)
    require(not retained['new_reservation_blockers'], 'Root retention blocks successor reservation')
    plan_bytes = successor_branch_plan(source, predecessor, release | {'generation':generation, 'release':release_name})
    plan = json.loads(plan_bytes)
    previous = json.loads((ROOT/f'job-{generation-1}'/'reserve.json').read_text())
    require(previous['metadata']['reservation_id'] == retained['metadata_reservation_id'] and
            previous['records']['reservation_id'] == retained['record_reservation_id'], 'retained successor inputs changed')
    metadata = previous['metadata'] | {'reservation_id':uuid4().hex}
    records = previous['records'] | {'reservation_id':uuid4().hex,
        'health_window_root':str(ROOT/'health-windows'/work.name),
        'retained_health_windows':previous['records'].get('retained_health_windows',{}) |
            {retained['record_reservation_id']:previous['records']['health_window_root']}}
    if cancel_b8 and case=='old-reader':
        transition = Path('/etc/sbk-cow-b8-reader-transition')
        require(transition.read_bytes()==b'a0-to-b1-lab-v1\n' and generation==2 and
                'abandonment_root' not in previous['records'] and
                not (ROOT/'abandonment/index.json').exists(), 'new B8 fence after the signed legacy factory')
        records['abandonment_root'] = str(ROOT/'abandonment')
    if (install or cancel_b8) and generation == 3:
        records['lineage_checkpoint'] = retained['factory_reclaim']['checkpoint']
    registry_path = ROOT/'manager/registry/registry.json'
    registry_raw = registry_path.read_bytes()
    registry = json.loads(registry_raw)
    require(int(registry['revision']) == retained['registry_revision'], 'Manager registry changed before reservation')
    if install or cancel_b8:
        keys, manager_keys = ROOT/'root-keys', ROOT/'manager/keys'
        for root, peer in (('observer.public','root-source.public'),('network.public','root-prepared.public'),
                           ('server.public','server.public')):
            require((keys/root).read_bytes() == (manager_keys/peer).read_bytes(), 'same Manager peer key')
        os.setgroups([21001])
    directory(work)
    directory(work/'candidate')
    plan_path = work/'plan.json'
    plan_path.write_text(plan_bytes)
    plan_path.chmod(0o600)
    policies = cow_install_policies(plan_path, plan, release, metadata, records, registry)
    trust_path = work/'root-trust.json'
    trust = json.loads((ROOT/'manager-trust.json').read_text())
    write(trust_path, trust | {'candidate_stage':str(work/'candidate')})
    native_path = work/'native-policy.json'
    write(native_path, native_policy | {'job':plan['job_id']})
    if install or cancel_b8:
        # The installer allocates journal files only in an existing virgin root.
        provision_health_root(Path(records['health_window_root']))
    if not cancel_b8:
        subprocess.run(['/bin/ota-stage-probe', work/'candidate', bundle, plan['job_id'],
                        release['bundle_sha256'], str(release['bundle_bytes'])], check=True, timeout=30)
    with successor_install_mounts(payload, native_path):
        if cancel_b8:
            from gateway_cow_b8 import exercise
            exercise(work,bundle,plan,release | {'generation':generation,'release':release_name},policies,
                     successor_deployment(work,policies,trust_path),observed,case=case,source=source,predecessor=predecessor)
            return
        if install:
            deployment = successor_deployment(work, policies, trust_path)
            subprocess.run(['/bin/python3','-I','-B','/payload/sbk-edge-supervisor.py',
                            '--config-cow-job',deployment], check=True)
        else:
            reserve_path = work/'reserve.json'
            write(reserve_path, policies['reserve'] | {'installed_trust':str(trust_path),
                  'manager_startup':str(ROOT/'manager-startup.json')})
            result = subprocess.run(['/bin/rauc-install-lab','--reserve-config-generation',reserve_path],
                                    check=True, stdout=subprocess.PIPE, timeout=100)
    if install:
        factory = json.loads((ROOT/'factory.json').read_text())
        require(sha(ROOT/'identity.bin') == factory['identity_sha256'] and
                sha(ROOT/'credential.bin') == factory['credential_sha256'], 'successor install preserves factory identity')
        emit('rl09_cow_installed', job=plan['job_id'], generation=generation, source_slot=source_slot, target_slot=target_slot,
             boot=observed['boot'], plan_sha256=sha(plan_path),
             identity_preserved=True, credential_preserved=True, production_admission=False)
        return
    require(0 < len(result.stdout) <= 128 * 1024 and registry_path.read_bytes() == registry_raw,
            'successor reservation output bound or Manager registry changed')
    events = [json.loads(line) for line in result.stdout.splitlines() if line.startswith(b'{')]
    result = successor_reservation_ready(events, plan, sha(plan_path), metadata, records, retained,generation)
    emit('rl09_cow_successor_reserved', job=plan['job_id'], boot=observed['boot'], slot=source_slot,
         result=result, registry_unchanged=True, production_admission=False)


def cancel_staged_install(command, deployment):
    # The signed LAB topology places raw slot B on vdc. Staging and the
    # journal are separate disks. Linux reports sectors in units of 512 B.
    disk = Path('/sys/class/block/vdc')
    size = int((disk/'size').read_text())
    require(size == 256 * 1024 * 1024 // 512, 'expected inactive B disk')
    def sectors_written():
        return int((disk/'stat').read_text().split()[6])

    before = sectors_written()
    deadline = time.monotonic() + 300
    with subprocess.Popen(command) as installer:
        while installer.poll() is None and time.monotonic() < deadline:
            wrote = sectors_written() - before
            if wrote > 0:
                require(wrote < size, 'cancel must arrive during writes to inactive B')
                result = subprocess.run([*command[:4], '--cancel-config-cow-staged-job', deployment],
                                        check=True, timeout=10, stdout=subprocess.PIPE)
                reply = json.loads(result.stdout)
                require(reply == {'event':'config_cow_staged_job', 'job':'b'*32,
                                  'phase':'cancel_pending_install'}, 'install owner must accept cancel while writing')
                emit('rl10_cancel_during_write', job=reply['job'], sectors_written=wrote, slot_sectors=size)
                require(installer.wait(timeout=120) == 0, 'installer must drain to a safe cut')
                return
            time.sleep(0.025)
        raise ValueError('no cancellable writes observed in T10')


def install_probe(scenario, observed=None, *, ingress=None, cancel_install=False, runtime_gate=None):
    seed_services = scenario.get('pre_ota_services', False)
    require(type(seed_services) is bool, 'explicit pre-OTA service seed')
    scenario = {key:value for key,value in scenario.items() if key != 'pre_ota_services'}
    retry = scenario.get('retry_reserve', False)
    require(scenario in ({'mode':'install', 'job':1}, {'mode':'install', 'job':1, 'retry_reserve':True}),
            'explicit first COW install scenario')
    require(Path('/etc/sbk-slot').read_text()=='A\n', 'factory install starts on A')
    if seed_services:
        require(not retry and observed is not None, 'service seed must precede the first reserve')
        sys.path.extend(('/lab/tests/integration','/lab/tests/qemu'))
        from gateway_cow_health import seed_pre_ota_services
        seed_pre_ota_services(observed)
    factory = json.loads((ROOT/'factory.json').read_text())
    release = json.loads(Path('/payload/releases.json').read_text())['releases']['B1']
    job, operation = 'b'*32, 'c'*32
    work = ROOT/'job-1'
    if retry:
        require(work.is_dir() and not work.is_symlink(), 'existing preflight workspace')
        # Root reserve_pair reopens only the exact unused reservation. Preserve
        # its files; do not remove a partial or foreign Root resource namespace.
        require(all(json.loads((ROOT/path).read_text())['revision']=='1' for path in
                    ('context/install-context.json','selection/selection.json','manager/registry/registry.json')),
                'retry only before metadata or Manager writes')
    else:
        directory(work)
    plan = {'format':'sbk.config.branch-plan', 'format_version':1, 'job_id':job,
        'operation_id':operation, 'owner_id':'manager.config', 'migration_id':'single-root-to-branches-v1',
        'source':{'branch_id':'4'*32, 'expected':factory['version'],
                  'inventory_sha256':factory['inventory_sha256'], 'store_format':factory['store_format'],
                  'completed_reset':None},
        'target':{'branch_id':'d'*32, 'store_id':'e'*32, 'config_epoch':'f'*32},
        'target_release_sha256':release['manifest_sha256'],
        'bindings':[{'binding_id':'local', 'source_generation_id':factory['version']['generation_id'],
            'source_revision':factory['version']['revision'], 'target_generation_id':'a'*32,
            'hardware_sha256':factory['hardware_sha256'], 'content_sha256':factory['content_sha256']}]}
    plan_path = work/'plan.json'
    plan_bytes = json.dumps(plan, sort_keys=True, separators=(',', ':'))+'\n'
    if retry:
        require(plan_path.read_text()==plan_bytes, 'preflight retry keeps the canonical plan')
    else:
        plan_path.write_text(plan_bytes)
        plan_path.chmod(0o600)
    trust = json.loads((ROOT/'manager-trust.json').read_text())
    require(ingress is None or not retry, 'ingress install has its own staging owner')
    trust['candidate_stage'] = str(ROOT/'candidate' if ingress is None else ingress[0])
    write(ROOT/'root-trust.json', trust)
    if retry:
        require(sha(ROOT/'candidate/ready/artifact.raucb')==release['bundle_sha256'], 'same staged candidate')
    elif ingress is None:
        subprocess.run(['/bin/ota-stage-probe', ROOT/'candidate', '/payload/B1.raucb', job,
            release['bundle_sha256'], str(release['bundle_bytes'])], check=True, timeout=30)
    keys = ROOT/'root-keys'
    if not retry:
        directory(keys)
        subprocess.run([MANAGER, 'keys', keys], check=True, timeout=10, stdout=subprocess.DEVNULL)
    manager_keys = ROOT/'manager/keys'
    for source, target in (('observer.public','root-source.public'), ('network.public','root-prepared.public')):
        destination = manager_keys/target
        if retry:
            require(destination.read_bytes()==(keys/source).read_bytes(), 'same Manager peer key')
        else:
            destination.write_bytes((keys/source).read_bytes())
            destination.chmod(0o600)
            os.chown(destination, 21001, 21001)
    if retry:
        require((keys/'server.public').read_bytes()==(manager_keys/'server.public').read_bytes(), 'same server key')
    else:
        (keys/'server.public').write_bytes((manager_keys/'server.public').read_bytes())
    (ROOT/'manager/ipc').chmod(0o750)
    os.setgroups([21001])
    journal = Path('/state/nor-guard')
    if retry:
        require({path.name for path in journal.iterdir()}=={'owner.lock'}, 'retry keeps an unused NOR journal')
    else:
        directory(journal)
        (journal/'owner.lock').touch(mode=0o600)
    metadata = {'context_root':str(ROOT/'context'), 'selection_root':str(ROOT/'selection'),
        'jobs_root':str(ROOT/'metadata-jobs'), 'reservation_id':'1'*32}
    records = {'root':str(ROOT/'record-jobs'), 'reservation_id':'2'*32, 'generic_count':32,
        'health_window_root':str(ROOT/'health-windows'/'job-b')}
    if b8_mode() and not legacy_b8_factory():
        records['abandonment_root'] = str(ROOT/'abandonment')
    registry = json.loads((ROOT/'manager/registry/registry.json').read_text())
    policies = cow_install_policies(plan_path, plan, release, metadata, records, registry)
    for name, policy in policies.items():
        write(work/(name+'.json'), policy)
    deployment = {'format':'sbk.edge.cow-supervisor', 'version':1,
        'manager':{'executable':MANAGER, 'startup':str(ROOT/'manager-startup.json')},
        'installer':'/bin/rauc-install-lab', 'trial':'/bin/rauc-trial-lab',
        'policies':{phase:str(work/(phase+'.json')) for phase in policies}}
    if runtime_gate is not None:
        require(ingress is not None and not cancel_install, 'maintenance fixture requires staged job')
        deployment['runtime_maintenance'] = True
    actor_package = Path('/payload/actor-package.json')
    if actor_package.exists():
        actors = json.loads(actor_package.read_text())
        require(actors['format']=='sbk.edge.qemu.actor-package' and actors['version']==1, 'explicit LAB actors')
        require(set(actors['actors'])=={'installer','trial'}, 'fixed Root actor roles')
        for name, actor in actors['actors'].items():
            require(actor['path']=='/payload/root-actors/rauc-'+('install' if name=='installer' else 'trial')+'-lab' and
                    sha(actor['path'])==actor['sha256'], 'pinned Root actor package')
            deployment[name] = actor['path']
    write(work/'deployment.json', deployment)
    subprocess.run(['/bin/busybox', 'mount', '--bind', '/payload/job-1', '/bundle'], check=True)
    subprocess.run(['/bin/busybox', 'mount', '--bind', '/bundle/policy.json', '/etc/sbk-install-policy.json'], check=True)
    Path('/dev/mapper').mkdir(exist_ok=True)
    if not Path('/dev/mapper/control').exists():
        os.mknod('/dev/mapper/control', 0o20600, os.makedev(10,236))
    try:
        command = ['/bin/python3', '-I', '-B', '/payload/sbk-edge-supervisor.py']
        if ingress is None:
            command += ['--config-cow-job', work/'deployment.json']
        else:
            command += ['--config-cow-staged-job', work/'deployment.json', ingress[1]]
        if runtime_gate is not None:
            from gateway_ota_maintenance_lab import run
            run(command, work/'deployment.json', runtime_gate)
        elif cancel_install:
            require(ingress is not None, 'cancel-by-job requires staged ingress')
            cancel_staged_install(command, work/'deployment.json')
        else:
            result = subprocess.run(command, check=False)
            require(result.returncode==0, 'COW Supervisor install job failed '+str(result.returncode))
        if ingress is not None and runtime_gate is None:
            subprocess.run(command, check=True, timeout=10)
    finally:
        subprocess.run(['/bin/busybox', 'umount', '/etc/sbk-install-policy.json'], check=True)
        subprocess.run(['/bin/busybox', 'umount', '/bundle'], check=True)
    require(sha(ROOT/'identity.bin')==factory['identity_sha256'] and
        sha(ROOT/'credential.bin')==factory['credential_sha256'], 'install preserves factory identity')
    if not cancel_install and runtime_gate != 'pending':
        emit('rl09_cow_installed', job=job, generation=1, source_slot='A', target_slot='B',
             identity_preserved=True, credential_preserved=True, production_admission=False)


def successor_target_plan(scenario, *, fallback=False):
    fields = {'mode','job','job_id','plan_sha256','install_boot','trial_operation','registry_revision'}
    expected_mode = 'successor-fallback-health' if fallback else 'successor-target-health'
    require(set(scenario) == fields and scenario['mode'] == expected_mode and
            type(scenario['registry_revision']) is int and scenario['registry_revision'] > 4,
            'explicit successor health request')
    generation = scenario['job']
    successor_slots(generation)
    plan_path = ROOT/f'job-{generation}'/'plan.json'
    require(plan_path.resolve() == plan_path and plan_path.is_file() and plan_path.stat().st_size <= 128 * 1024 and
            sha(plan_path) == scenario['plan_sha256'], 'verified successor install plan')
    plan = json.loads(plan_path.read_text())
    require(plan['job_id'] == scenario['job_id'], 'successor health job matches the install plan')
    return plan


def successor_fallback_boot(scenario, observed):
    scope = {key: value for key, value in scenario.items() if key != 'pre_ota_services'}
    plan = successor_target_plan(scope, fallback=True)
    generation = scope['job']
    source, target = successor_slots(generation)
    require(b8_mode() and observed['slot'] == source and observed['boot'] != scope['install_boot'] and
            observed['config_branch'] == {'branch_id': plan['source']['branch_id'],
                                          'version': plan['source']['expected']},
            'fallback Manager must select the exact held source branch')
    environment = subprocess.check_output(['/bin/fw_printenv', '-c', '/etc/fw_env.config', '-l', '/run'], text=True)
    nor = dict(line.split('=', 1) for line in environment.splitlines())
    require(all(nor.get(key) == value for key, value in {
        'BOOT_ORDER': target + ' ' + source, 'BOOT_' + target + '_LEFT': '0',
        'BOOT_' + source + '_LEFT': '1', 'SBK_TRIAL_GENERATION': str(generation),
        'SBK_TRIAL_BOOT': scope['install_boot'], 'SBK_TRIAL_OP': scope['trial_operation'],
    }.items()), 'successor fallback uses the natural exhausted trial')
    emit('rl09_cow_fallback_boot', **observed, job=plan['job_id'], generation=generation,
         plan_sha256=scope['plan_sha256'], health_confirmed=False, counter_rearmed=False)


def successor_target_boot(scenario, observed):
    if 'pre_ota_services' in scenario:
        require(isinstance(scenario['pre_ota_services'], dict), 'explicit pre-OTA witness scope')
    plan_scope = {name: value for name, value in scenario.items() if name != 'pre_ota_services'}
    plan = successor_target_plan(plan_scope)
    job = plan['job_id']
    generation = scenario['job']
    source, target = successor_slots(generation)
    slot_name = 'slot-'+target.lower()
    require(observed['slot'] == target and observed['config_branch'] is not None and
            observed['boot'] != scenario['install_boot'], 'fresh actual successor Manager boot')
    release = json.loads(Path('/payload/releases.json').read_text())['releases'][target+str(generation)]
    digest = release['manifest_sha256']
    context = json.loads((ROOT/'context/install-context.json').read_text())
    selection = json.loads((ROOT/'selection/selection.json').read_text())
    contexts = [row for row in context['slots'] if row['slot'] == slot_name]
    selections = [row for row in selection['slots'] if row['slot'] == slot_name]
    require(len(contexts) == len(selections) == 1, 'one committed successor selection')
    selected, installed = selections[0], contexts[0]
    branch = observed['config_branch']
    branch_version = branch['version']
    require(plan['target_release_sha256'] == digest and
            installed == {'slot':slot_name,'release_sha256':digest,'generation':str(generation),'job_id':job,'operation_id':job} and
            all(selected[key] == value for key,value in {'release_sha256':digest,'install_generation':str(generation),
                'install_operation_id':job,'job_id':job,'initial_version':branch_version,'branch_id':branch['branch_id'],
                'prepared':{'operation_id':plan['operation_id'],'plan_sha256':scenario['plan_sha256']}}.items()) and
            branch['branch_id'] == plan['target']['branch_id'] and
            branch_version['store_id'] == plan['target']['store_id'] and
            branch_version['config_epoch'] == plan['target']['config_epoch'] and
            branch_version['generation_id'] == plan['bindings'][0]['target_generation_id'],
            'successor boot selected the exact committed installed branch')
    refs = list((ROOT/'records').glob(f'{slot_name}-g{generation}-*.json'))
    require(len(refs) == 1, 'one published successor installed reference')
    reference = json.loads(refs[0].read_text())
    require(all(reference.get(key) == value for key,value in {'format_version':2,'slot':slot_name,
        'release_id':release['release_id'],'manifest_sha256':digest,'bundle_sha256':release['bundle_sha256'],
        'archive_job':job,'install_generation':str(generation),'install_operation_id':job,'job_id':job}.items()),
        'successor installed reference matches plan and signed release')
    environment = subprocess.check_output(['/bin/fw_printenv','-c','/etc/fw_env.config','-l','/run'], text=True)
    nor = dict(line.split('=',1) for line in environment.splitlines())
    require(all(nor.get(key) == value for key,value in {'BOOT_ORDER':target+' '+source,'BOOT_'+target+'_LEFT':'0',
        'BOOT_'+source+'_LEFT':'2','SBK_TRIAL_GENERATION':str(generation),'SBK_TRIAL_BOOT':scenario['install_boot'],
        'SBK_TRIAL_OP':scenario['trial_operation']}.items()), 'natural successor trial boot with exact activation markers')
    emit('rl09_cow_target_boot', **observed, job=job, generation=generation, plan_sha256=scenario['plan_sha256'],
         health_confirmed=False, counter_rearmed=False)


def target_boot_probe(scenario, observed):
    cold=scenario=={'mode':'confirmed-cold-health','job':1}
    require(cold or scenario=={'mode':'target-boot','job':1}, 'explicit target boot scenario')
    require(observed['slot']=='B' and observed['config_branch'] is not None, 'actual target Manager startup evidence')
    work = ROOT/'job-1'
    plan = json.loads((work/'plan.json').read_text())
    branch = observed['config_branch']
    require(branch['branch_id']==plan['target']['branch_id'] and
            branch['version']['store_id']==plan['target']['store_id'] and
            branch['version']['config_epoch']==plan['target']['config_epoch'] and
            branch['version']['generation_id']==plan['bindings'][0]['target_generation_id'],
            'actual target fork selected')
    require(all(json.loads((ROOT/path).read_text())['revision']=='2' for path in
                ('context/install-context.json','selection/selection.json')), 'committed activation metadata')
    release = json.loads(Path('/payload/releases.json').read_text())['releases']['B1']
    refs = list((ROOT/'records').glob('slot-b-g1-*.json'))
    require(len(refs)==1 and json.loads(refs[0].read_text())['manifest_sha256']==release['manifest_sha256'],
            'installed signed target reference')
    environment = subprocess.check_output(['/bin/fw_printenv','-c','/etc/fw_env.config','-l','/run'], text=True)
    values = dict(line.split('=',1) for line in environment.splitlines())
    require(values['BOOT_ORDER']=='B A' and int(values['BOOT_B_LEFT'],16)==(2 if cold else 0) and
            values['SBK_TRIAL_GENERATION']=='1' and values['SBK_TRIAL_BOOT']!=observed['boot'],
            'natural target boot without rearming')
    if cold:
        require(values.get('SBK_HEALTH_BOOT') not in (None,observed['boot']) and
                len(values.get('SBK_HEALTH_OP',''))==32, 'prior confirmed boot markers')
    emit('rl09_cow_confirmed_cold_boot' if cold else 'rl09_cow_target_boot',
         **observed, health_confirmed=False, counter_rearmed=False)


def finish_scenario_boot():
    slot = Path('/etc/sbk-slot').read_text().strip()
    macs = [Path(path/'address').read_text().strip() for path in Path('/sys/class/net').iterdir() if path.name!='lo']
    memory = next(int(line.split()[1]) for line in Path('/proc/meminfo').read_text().splitlines() if line.startswith('MemTotal:'))
    emit('rl09_cow_boot_complete', slot=slot, boot=Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
         memtotal_kib=memory, macs=macs, production_admission=False)
    os.sync()
    for path in ('/payload','/state'):
        subprocess.run(['/bin/busybox','umount',path], check=True)
    subprocess.run(['/bin/busybox','poweroff','-f'], check=True)


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--startup-probe', action='store_true', required=True)
    parser.parse_args()
    os.umask(0o077)
    try:
        scenario = Path('/payload/scenario.json')
        request = json.loads(scenario.read_text()) if scenario.exists() else None
        runtime_stall = False
        if request is not None and request.get('mode')=='fallback-health':
            from gateway_cow_fallback import before_startup
            runtime_stall = request.pop('rl10_runtime_stall', False)
            require(type(runtime_stall) is bool, 'explicit Runtime stall fixture')
            if not runtime_stall or Path('/etc/sbk-slot').read_text() != 'B\n':
                before_startup(request)
        if request is not None and request.get('mode')=='b8-crash-recover':
            from gateway_cow_b8 import recover_crash
            require(set(request)=={'mode','crash'},'explicit B8 recovery request')
            # The signed Manager rejects an incomplete close fence at startup.
            # Resume it through Root before starting the regular Manager.
            recover_crash(request['crash'])
            startup_probe()
            finish_scenario_boot()
            raise RuntimeError('recovery poweroff returned')
        observed = startup_probe()
        if runtime_stall and observed['slot'] == 'B':
            sys.path.extend(('/lab/tests/integration', '/lab/tests/qemu'))
            from gateway_cow_health import observe_runtime_stall
            observe_runtime_stall(observed)
            finish_scenario_boot()
            raise RuntimeError('fault poweroff returned')
        if request is not None:
            if request.get('mode')=='inspect-prepared':
                inspect_prepared(request)
            elif request.get('mode')=='resume-prepared-install':
                resume_prepared_install(request)
            elif request.get('mode')=='resume-signed-prepared':
                resume_signed_prepared(request)
            elif request.get('mode') == 'b8-replay-boot':
                from gateway_cow_b8 import replay_cancelled_a4
                require(set(request) == {'mode', 'cancelled_job'}, 'explicit B8 replay boot request')
                replay_cancelled_a4(observed, request['cancelled_job'])
            elif request.get('mode') == 'b8-reader-rollback':
                require(b8_mode() and observed.get('b8_index_sha256') is not None,
                        'actual signed B8 reader and prepare pin required')
                require(request.get('job') == 1 and set(request) in ({'mode','job'},{'mode','job','cancelled'}),
                        'explicit signed B8 rollback request')
                if 'cancelled' in request:
                    expect=request['cancelled']
                    require(set(expect) == {'tombstone_sha256','registry_sha256'} and
                            observed['b8_index_sha256'] == expect['tombstone_sha256'] and
                            sha(ROOT/'manager/registry/registry.json') == expect['registry_sha256'],
                            'B8 completed cancellation and quota remain after reader startup')
            elif request.get('mode')=='target-boot':
                target_boot_probe(request, observed)
            elif request == {'mode':'reporting-recovery','job':1}:
                require(observed['slot']=='A' and Path('/payload/rl10-reporting.json').is_file(),
                        'explicit reporting-only reboot of fallback source')
                from gateway_ota_reporting_lab import run
                run('reporting-recovery', observed)
            elif request.get('mode') in ('target-health','confirmed-cold-health','fallback-health',
                                         'successor-target-health','successor-fallback-health'):
                if request['mode']=='fallback-health':
                    from gateway_cow_fallback import source_boot
                    source_boot(observed)
                elif request['mode']=='successor-target-health':
                    successor_target_boot(request, observed)
                elif request['mode']=='successor-fallback-health':
                    cancelled_job = request.pop('cancelled_job', None)
                    successor_fallback_boot(request, observed)
                    if cancelled_job is not None:
                        from gateway_cow_b8 import replay_cancelled_a4
                        replay_cancelled_a4(observed, cancelled_job)
                else:
                    scope={key:value for key,value in request.items() if key!='pre_ota_services'}
                    target_boot_probe(scope if request['mode']=='confirmed-cold-health' else
                                      {'mode':'target-boot','job':1}, observed)
                sys.path.append('/lab/tests/integration')
                sys.path.append('/lab/tests/qemu')
                from gateway_cow_health import confirm_target
                web_status = Path('/payload/rl10-web-status.json').is_file()
                if web_status and request['mode']=='target-health':
                    from gateway_ota_status_lab import verify_and_publish, web_read
                    web_read(verify_and_publish(), observed['boot'])
                confirmed = confirm_target(request, observed)
                if web_status and request['mode'] in ('target-health', 'fallback-health'):
                    from gateway_ota_status_lab import verify_and_publish, web_read
                    web_read(verify_and_publish(confirmed, fallback=request['mode']=='fallback-health'), observed['boot'])
                if Path('/payload/rl10-reporting.json').is_file():
                    from gateway_ota_reporting_lab import run
                    run(request['mode'], observed, confirmed if request['mode'] != 'confirmed-cold-health' else None)
            elif request.get('mode')=='activate-installed':
                activate_installed(request)
            elif request.get('mode')=='recover-installed':
                recover_installed(request)
            elif request.get('mode')=='successor-source':
                sys.path.extend(('/lab/tests/integration','/lab/tests/qemu'))
                from gateway_cow_health import inspect_successor_source
                inspect_successor_source(request, observed)
            elif request.get('mode')=='successor-quota':
                sys.path.extend(('/lab/tests/integration','/lab/tests/qemu'))
                from gateway_cow_health import inspect_successor_quota
                inspect_successor_quota(request,observed)
            elif request.get('mode')=='job5-cold':
                sys.path.extend(('/lab/tests/integration','/lab/tests/qemu'))
                from gateway_cow_health import inspect_job5_cold
                inspect_job5_cold(request,observed)
            elif request.get('mode')=='job5-reader-v2':
                sys.path.extend(('/lab/tests/integration','/lab/tests/qemu'))
                from gateway_cow_health import inspect_job5_reader_v2
                inspect_job5_reader_v2(request,observed)
            elif request.get('mode') in ('successor-reserve','successor-install','b8-cancel-successor'):
                sys.path.extend(('/lab/tests/integration','/lab/tests/qemu'))
                run_successor(request, observed)
            else:
                install_probe(request, observed)
            finish_scenario_boot()
    except Exception as error:
        frames=[{'file':Path(frame.filename).name,'function':frame.name,'line':frame.lineno}
            for frame in traceback.extract_tb(error.__traceback__)
            if frame.filename.startswith(('/payload/','/lab/tests/','/lab/packaging/'))][-16:]
        emit('rl09_cow_harness_error',error_type=type(error).__name__,frames=frames,production_admission=False)
        print('RL09 startup failure '+type(error).__name__,flush=True)
        emit('uboot_rauc_failure',phase='rl09_cow_startup',reason=type(error).__name__)
        sys.exit(1)
