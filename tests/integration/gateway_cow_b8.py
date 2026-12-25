"""Exercise pre-dispatch cancellation with the real OTA owners in signed LAB."""
import hashlib
import json
import os
from pathlib import Path
import select
import signal
import socket
import stat
import subprocess
import time

import gateway_cow_rl09 as cow


def sector_sha():
    cow.require(Path('/etc/fw_env.config').read_text() == '/dev/mtd0 0x4000000 0x4000 0x40000\n',
                'B8 signed NOR layout')
    fd = os.open('/dev/mtd0', os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        cow.require(stat.S_ISCHR(os.fstat(fd).st_mode), 'B8 signed NOR device')
        data = bytearray()
        while len(data) < 0x40000:
            chunk = os.pread(fd, 0x40000-len(data), 0x4000000+len(data))
            cow.require(chunk, 'B8 whole NOR sector')
            data.extend(chunk)
    finally:
        os.close(fd)
    return hashlib.sha256(data).hexdigest()


def stage_candidate(transfer, stage, bundle, job, release):
    name = 'sbk-b8-transfer-' + job
    peer = '\0' + name
    with subprocess.Popen([transfer, '--track', 'listen', stage, name, '0'],
                          stdout=subprocess.PIPE, text=True) as owner:
        try:
            cow.require(select.select([owner.stdout], [], [], 10)[0] and owner.stdout.readline().strip() == 'listening',
                        'B8 real transfer owner readiness')
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client, bundle.open('rb') as data:
                client.settimeout(35)
                client.connect(peer)
                client.sendall(f"{job} {release['bundle_sha256']} {release['bundle_bytes']}\n".encode('ascii'))
                while chunk := data.read(65536):
                    client.sendall(chunk)
                client.sendall(b'\1')
                client.shutdown(socket.SHUT_WR)
                cow.require(client.recv(1) == b'\0' and client.recv(1) == b'', 'B8 actual transfer result')
        finally:
            if owner.poll() is None:
                owner.send_signal(signal.SIGTERM)
            try:
                status = owner.wait(timeout=10)
            except subprocess.TimeoutExpired:
                owner.kill()
                owner.wait(timeout=5)
                raise
            cow.require(status == 0, 'B8 transfer owner stopped')


def report(command, policy, event):
    result = subprocess.run(['/bin/rauc-trial-lab', command, policy], capture_output=True, timeout=80)
    for line in result.stderr.splitlines():
        if line.startswith((b'RAUC ', b'B8 ', b'COW retention recheck failed phase=b8_')) and len(line) <= 192:
            print(line.decode('ascii',errors='replace'),flush=True)
    cow.require(result.returncode == 0 and 0 < len(result.stdout) <= 128*1024, 'B8 Root result ' + command)
    value = json.loads(result.stdout)
    cow.require(value.get('event') == event and value.get('version') == 1, 'B8 Root event ' + command)
    return value


def marker(index, plan):
    rows=json.loads(index.read_bytes())['rows']
    selected=[row for row in rows if row['id'][1] == plan['operation_id']]
    cow.require(len(selected)==1 and selected[0]['id'][2:4]==[plan['job_id'],plan['target']['branch_id']],
                'B8 exact index identity')
    return selected[0]


def replay_cancelled_a4(observed, job):
    """Send the cancelled A4 job to the real reserve entry on the running slot."""
    cow.require(cow.b8_mode() and isinstance(job, str) and len(job)==32 and
                all(char in '0123456789abcdef' for char in job), 'explicit signed B8 replay identity')
    root = cow.ROOT
    work = root/'b8-cancel-4'
    plan = json.loads((work/'plan.json').read_bytes())
    native = work/'native-policy.json'
    native_policy = json.loads(native.read_bytes())
    reserve = work/'replay.json'
    reserve_policy = json.loads(reserve.read_bytes())
    index = root/'abandonment/index.json'
    old = marker(index, plan)
    bundle = Path('/payload/successor-reserve/valid.raucb')
    release = json.loads(Path('/payload/releases.json').read_bytes())['releases']['A4']
    stage = work/'candidate'
    transfer = Path('/payload/rl10-ingress-tools/bin/require-ready')
    cow.require(plan['job_id']==native_policy['job']==job and old['completed'] and
                old['cancelled']['identity']==old['id'] and 'pre_effect' in old['cancelled'] and
                reserve_policy['plan_path']==str(work/'plan.json') and release['bundle_sha256']==cow.sha(bundle) and
                {entry.name for entry in stage.iterdir()}=={'owner.lock'}, 'exact signed cancelled job preimage')
    paths = (index, root/'manager/registry/registry.json', root/'context/install-context.json',
             root/'selection/selection.json')
    watched = {path: cow.sha(path) for path in paths}
    reservations = (root/'metadata-jobs', root/'record-jobs')
    original_entries = {path: sorted(entry.name for entry in path.iterdir()) for path in reservations}
    before = sector_sha()
    stage_candidate(transfer, stage, bundle, job, release)
    try:
        with cow.successor_install_mounts(bundle.parent, native):
            result = subprocess.run(['/bin/rauc-install-lab', '--reserve-config-generation', reserve],
                                    capture_output=True, timeout=100)
    finally:
        subprocess.run([transfer, '--track', 'discard', stage, job], check=True, timeout=35)
    cow.require(len(result.stdout) <= 128*1024 and len(result.stderr) <= 64*1024,
                'bounded replay evidence')
    denials = {
        b'COW metadata reservation unavailable': 'metadata_reservation',
        b'candidate must differ from old target': 'same_installed_image',
        b'generation candidate source has no boot attempts': 'source_boot_attempts',
        b'generation install needs current last-good proof': 'last_good',
    }
    reasons = [name for error, name in denials.items() if error in result.stderr]
    for line in result.stdout.splitlines():
        if line.startswith(b'{'):
            event = json.loads(line)
            if event.get('event') == 'uboot_generation_candidate_gate' and event['proof']['decision'] != 'compatible':
                reasons.append('candidate_reader')
    if not reasons:
        for line in result.stderr.splitlines():
            if line.startswith(b'RAUC signed install LAB: ') and len(line) <= 192:
                print(line.decode('ascii', errors='replace'), flush=True)
    cow.require(result.returncode==1 and len(reasons)==1 and b'config_branch_reservations_ready' not in result.stdout and
                all(cow.sha(path)==digest for path,digest in watched.items()) and sector_sha()==before and
                all(sorted(entry.name for entry in path.iterdir())==entries
                    for path,entries in original_entries.items()), 'replay denied before reserve without durable changes')
    cow.emit('rl09_cow_b8_reboot_replay', job=job, boot=observed['boot'], slot=observed['slot'],
             denial=reasons[0], marker_sha256=watched[index], production_admission=False)


def crash_closer(policy, paths, index, plan):
    command=['/bin/rauc-trial-lab','--close-b8-job',policy]
    with subprocess.Popen(command,stdout=subprocess.PIPE,stderr=subprocess.PIPE) as child:
        deadline=time.monotonic()+35
        try:
            while child.poll() is None and time.monotonic()<deadline and paths[0].exists():
                time.sleep(0.002)
            cow.require(child.poll() is None and not paths[0].exists(), 'B8 metadata cut reached while Root runs')
            child.send_signal(signal.SIGSTOP)
            while time.monotonic()<deadline:
                status=os.waitid(os.P_PID,child.pid,os.WSTOPPED|os.WEXITED|os.WNOHANG|os.WNOWAIT)
                if status is not None:
                    break
                time.sleep(0.002)
            else:
                raise RuntimeError('B8 crash cut stop deadline')
            cow.require(status.si_code==os.CLD_STOPPED and status.si_status==signal.SIGSTOP,
                        'B8 Root stopped at the requested cut')
            row=marker(index,plan)
            cow.require(row['cancelled'] is not None and 'pre_effect' in row['cancelled'] and not row['completed'] and
                        not paths[0].exists() and paths[1].is_dir() and paths[2].is_dir(),
                        'B8 cut between metadata detach and record reclaim')
        finally:
            if child.poll() is None:
                child.kill()
            _,error=child.communicate(timeout=10)
            for line in error.splitlines():
                if line.startswith((b'RAUC ',b'COW retention recheck failed phase=b8_')) and len(line)<=192:
                    print(line.decode('ascii',errors='replace'),flush=True)
        cow.require(child.returncode==-signal.SIGKILL,'B8 Root process crash')


def recover_crash(expect):
    slot=Path('/etc/sbk-slot').read_text().strip()
    boot=Path('/proc/sys/kernel/random/boot_id').read_text().strip()
    cow.require(cow.b8_mode() and set(expect)=={'job','operation','slot','boot','index_sha256','registry_sha256'} and
                expect['slot']==slot=='B' and expect['boot']!=boot, 'B8 crash fresh source boot')
    root=cow.ROOT
    work=root/'b8-cancel-2'
    plan=json.loads((work/'plan.json').read_bytes())
    reserve=json.loads((work/'reserve.json').read_bytes())
    index=root/'abandonment/index.json'
    registry=root/'manager/registry/registry.json'
    paths=[Path(reserve['metadata']['jobs_root'])/('reservation-'+reserve['metadata']['reservation_id']),
           Path(reserve['records']['root'])/('job-'+reserve['records']['reservation_id']),
           root/'manager/branches'/plan['target']['branch_id']]
    before=sector_sha()
    row=marker(index,plan)
    cow.require(plan['job_id']==expect['job'] and plan['operation_id']==expect['operation'] and
                cow.sha(index)==expect['index_sha256'] and cow.sha(registry)==expect['registry_sha256'] and
                row['cancelled'] is not None and not row['completed'] and not paths[0].exists() and
                all(path.is_dir() for path in paths[1:]), 'B8 exact interrupted scope reopened')
    os.setgroups([21001])
    result=report('--close-b8-job',work/'close.json','b8_pre_effect_close_result')
    row=marker(index,plan)
    state=json.loads(registry.read_bytes())
    cow.require(result['abandonment_authorized'] is True and result['nor_sha256']==before and sector_sha()==before and
                row['completed'] is True and state['maintenance'] is None and
                all(item['plan']['job_id']!=expect['job'] for item in state['jobs']) and
                all(not path.exists() for path in paths), 'B8 resumed and settled exactly the interrupted scope')
    cow.emit('rl09_cow_b8_crash_recovered',slot=slot,boot=boot,job=expect['job'],operation=expect['operation'],
             interrupted_index_sha256=expect['index_sha256'],interrupted_registry_sha256=expect['registry_sha256'],
             nor_sha256=before,index_sha256=cow.sha(index),registry_sha256=cow.sha(registry),
             effect_dispatches=0,production_admission=False)


def fifth_candidate(work, bundle, release, source, predecessor, metadata, records, registry, transfer, *, canonical=False):
    # Give the fifth job a genuinely new identity against the same signed
    # candidate generation. The cancelled fourth job never installed a slot.
    old_work=work
    work=(cow.ROOT/'job-4') if canonical else old_work/'fifth'
    cow.require(not work.exists() and not work.is_symlink(), 'fresh fifth job workspace')
    cow.directory(work)
    stage=work/'candidate'
    cow.directory(stage)
    cow.directory(stage.with_name(stage.name+'.transfer'))
    plan_path=work/'plan.json'
    plan_path.write_text(cow.successor_branch_plan(source,predecessor,release))
    plan_path.chmod(0o600)
    plan=json.loads(plan_path.read_bytes())
    metadata=metadata | {'reservation_id':cow.uuid4().hex}
    records=records | {'reservation_id':cow.uuid4().hex,
                       'health_window_root':str(cow.ROOT/'health-windows'/('b8-fifth-'+plan['job_id']))}
    cow.provision_health_root(Path(records['health_window_root']))
    trust_path=work/'root-trust.json'
    trust=json.loads((cow.ROOT/'manager-trust.json').read_bytes())
    cow.write(trust_path,trust | {'candidate_stage':str(stage)})
    native=work/'native-policy.json'
    policy=json.loads((old_work/'native-policy.json').read_bytes())
    cow.write(native,policy | {'job':plan['job_id']})
    stage_candidate(transfer,stage,bundle,plan['job_id'],release)
    policies=cow.cow_install_policies(plan_path,plan,release,metadata,records,registry)
    reserve=work/'quota-probe.json'
    cow.write(reserve,policies['reserve'] | {'installed_trust':str(trust_path),
              'manager_startup':str(cow.ROOT/'manager-startup.json')})
    return work,native,trust_path,plan_path,plan,metadata,records,reserve


def exercise(work, bundle, plan, release, policies, deployment, observed, *, case='normal', source=None, predecessor=None):
    cow.require(cow.b8_mode(), 'signed B8 LAB')
    transfer = Path('/payload/rl10-ingress-tools/bin/require-ready')
    stage = work/'candidate'
    job = plan['job_id']
    reserve = policies['reserve']
    metadata, records = reserve['metadata'], reserve['records']
    index = cow.ROOT/'abandonment/index.json'
    registry = cow.ROOT/'manager/registry/registry.json'
    target = cow.ROOT/'manager/branches'/plan['target']['branch_id']
    pre_registry = json.loads(registry.read_bytes())
    context_sha = cow.sha(cow.ROOT/'context/install-context.json')
    selection_sha = cow.sha(cow.ROOT/'selection/selection.json')
    before = sector_sha()
    cow.require(transfer.is_file() and not transfer.is_symlink() and not target.exists(), 'B8 pre-dispatch inputs')
    cow.directory(stage.with_name(stage.name + '.transfer'))
    stage_candidate(transfer, stage, bundle, job, release)
    command = ['/bin/python3','-I','-B','/payload/sbk-edge-supervisor.py','--config-cow-b8-cancel-prepared',deployment,transfer]
    cut = subprocess.run(command, stdout=subprocess.PIPE, timeout=290)
    cow.require(len(cut.stdout) <= 256*1024, 'bounded B8 supervisor evidence')
    print(cut.stdout.decode(),end='',flush=True)
    cow.require(cut.returncode == 0, 'B8 real prepare and cancel')
    events = [json.loads(line) for line in cut.stdout.splitlines() if line.startswith(b'{')]
    cow.require([event['phase'] for event in events if event.get('event') == 'config_cow_phase_started'] ==
                ['reserve','hold','prepare'] and
                [event['phase'] for event in events if event.get('event') == 'config_cow_phase_completed'] ==
                ['reserve','hold','prepare'] and
                [event.get('phase') for event in events if event.get('event') == 'config_cow_staged_job'] ==
                ['cancelled'], 'B8 durable pre-dispatch cut')
    charged = json.loads(registry.read_bytes())
    cow.require(len(charged['jobs']) == len(pre_registry['jobs']) + 1 and target.is_dir() and
                charged['maintenance']['job_id'] == job and charged['maintenance']['release'] is None,
                'B8 scope charged after prepare')
    paths = [Path(metadata['jobs_root'])/('reservation-'+metadata['reservation_id']),
             Path(records['root'])/('job-'+records['reservation_id']),target]
    cow.require(all(path.is_dir() for path in paths), 'B8 two charged Root reservations and branch')
    if case=='quota':
        cow.require(len(pre_registry['jobs'])==3 and len(charged['jobs'])==4,'B8 actual four-job quota')
        fifth=fifth_candidate(work,bundle,release,source,predecessor,metadata,records,charged,transfer)
        _,native,_,_,new_plan,new_metadata,new_records,new_reserve=fifth
        cow.require(new_plan['job_id']!=job,'B8 quota attempt is a new job')
        charged_hash=cow.sha(registry)
        with cow.successor_install_mounts(bundle.parent,native):
            denial=subprocess.run(['/bin/rauc-install-lab','--reserve-config-generation',new_reserve],
                                  capture_output=True,timeout=100)
        cow.require(denial.returncode==1 and b'COW Manager job quota exhausted' in denial.stderr and
                    b'config_branch_reservations_ready' not in denial.stdout and cow.sha(registry)==charged_hash and
                    not (Path(new_metadata['jobs_root'])/('reservation-'+new_metadata['reservation_id'])).exists() and
                    not (Path(new_records['root'])/('job-'+new_records['reservation_id'])).exists() and
                    sector_sha()==before,'B8 fifth job blocked while registry is full')
    subprocess.run([transfer,'--track','discard',stage,job],check=True,timeout=35)
    cow.require({entry.name for entry in stage.iterdir()} == {'owner.lock'}, 'B8 staging owner released the artifact')
    scope = {key: reserve[key] for key in ('plan_path','metadata','records','candidate')}
    scope.update(installed_trust=str(work/'root-trust.json'),manager_startup=str(cow.ROOT/'manager-startup.json'),
                 format='sbk.edge.rauc-config-b8-close',version=1)
    policy = work/'close.json'
    cow.write(policy,scope)
    if case=='crash':
        crash_closer(policy,paths,index,plan)
        cow.require(sector_sha()==before and json.loads(registry.read_bytes())==charged and
                    cow.sha(cow.ROOT/'context/install-context.json')==context_sha and
                    cow.sha(cow.ROOT/'selection/selection.json')==selection_sha,'B8 crash preserves protected state')
        cow.emit('rl09_cow_b8_crash_cut',slot=observed['slot'],boot=observed['boot'],job=job,
                 operation=plan['operation_id'],index_sha256=cow.sha(index),registry_sha256=cow.sha(registry),
                 nor_sha256=before,effect_dispatches=0,production_admission=False)
        return
    if case=='old-reader':
        inspection=work/'observe.json'
        cow.write(inspection,{k:v for k,v in scope.items() if k!='candidate'} | {'format':'sbk.edge.rauc-config-b8-inspect'})
        readback=report('--inspect-b8-sources',inspection,'b8_pre_effect_sources_observed')
        cow.require(readback['root_reader_pair_supports_b8'] is False and
                    readback['manager_reader_pair_supports_b8'] is True and readback['archives_unreferenced'] is True and
                    readback['reservation_bytes_unused'] is True and readback['nor_sha256']==before,
                    'B8 signed fallback capability is the refusing source')
        hashes={path:cow.sha(path) for path in (index,registry)}
        denial=subprocess.run(['/bin/rauc-trial-lab','--close-b8-job',policy],capture_output=True,timeout=80)
        cow.require(denial.returncode!=0 and b'B8 signed reader or archive gate refused close' in denial.stderr and
                    all(cow.sha(path)==digest for path,digest in hashes.items()) and all(path.is_dir() for path in paths) and
                    marker(index,plan)['cancelled'] is None and sector_sha()==before and
                    cow.sha(cow.ROOT/'context/install-context.json')==context_sha and
                    cow.sha(cow.ROOT/'selection/selection.json')==selection_sha,'B8 old signed reader refusal before writes')
        cow.emit('rl09_cow_b8_old_reader',slot=observed['slot'],boot=observed['boot'],job=job,
                 root_reader_pair_supports_b8=False,manager_reader_pair_supports_b8=True,
                 nor_sha256=before,index_sha256=hashes[index],registry_sha256=hashes[registry],
                 quota_unchanged=True,effect_dispatches=0,production_admission=False)
        return
    result = report('--close-b8-job', policy, 'b8_pre_effect_close_result')
    cow.emit('rl09_cow_b8_root_result', **{k:v for k,v in result.items() if k != 'event'})
    cow.require(all(result.get(key) is True for key in ('abandonment_authorized','archives_unreferenced',
        'root_reader_pair_supports_b8','manager_reader_pair_supports_b8','reservation_bytes_unused')) and
        result['nor_sha256'] == before, 'B8 Root pre-effect close')
    settled = json.loads(registry.read_bytes())
    rows = json.loads(index.read_bytes())['rows']
    tombstone = [row for row in rows if row['id'][1] == plan['operation_id']]
    cow.require(len(tombstone) == 1 and tombstone[0]['completed'] is True and
                tombstone[0]['id'][2] == job and tombstone[0]['id'][3] == plan['target']['branch_id'] and
                tombstone[0]['cancelled']['identity'] == tombstone[0]['id'] and
                'pre_effect' in tombstone[0]['cancelled'] and settled['jobs'] == pre_registry['jobs'] and
                settled['maintenance'] is None and all(not path.exists() for path in paths),
                'B8 exact tombstone and one reclaimed registry entry')
    index_sha, registry_sha = cow.sha(index), cow.sha(registry)
    stage_candidate(transfer, stage, bundle, job, release)
    replay_policy = work/'replay.json'
    cow.write(replay_policy,reserve | {'installed_trust':scope['installed_trust'],'manager_startup':scope['manager_startup']})
    replay = subprocess.run(['/bin/rauc-install-lab','--reserve-config-generation',replay_policy],
                            capture_output=True,timeout=100)
    cow.emit('rl09_cow_b8_replay', returncode=replay.returncode,
             metadata_denied=b'COW metadata reservation unavailable' in replay.stderr, production_admission=False)
    cow.require(replay.returncode != 0 and b'COW metadata reservation unavailable' in replay.stderr and
                b'config_branch_reservations_ready' not in replay.stdout and
                all(not path.exists() for path in paths), 'B8 same signed candidate denied at metadata reservation')
    subprocess.run([transfer,'--track','discard',stage,job],check=True,timeout=35)
    cow.require(cow.sha(index) == index_sha and cow.sha(registry) == registry_sha and sector_sha() == before and
                cow.sha(cow.ROOT/'context/install-context.json') == context_sha and
                cow.sha(cow.ROOT/'selection/selection.json') == selection_sha, 'B8 protected state after replay')
    cow.emit('rl09_cow_b8_closed', slot=observed['slot'], boot=observed['boot'], job=job,
             prepared_entries=len(charged['jobs']), remaining_entries=len(settled['jobs']),
             metadata_released=True, records_released=True, exact_branch_released=True,
             tombstone_sha256=index_sha, registry_sha256=registry_sha, nor_sha256=before,
             effect_dispatches=0, local_replay_denied=True, production_admission=False)
    if case=='postclose-install':
        cow.require(release['generation']==4 and release['release']=='A4' and observed['slot']=='B'
                    and len(charged['jobs'])==4 and len(settled['jobs'])==3,
                    'postclose install requires four to three on confirmed B3')
        new_work,native,new_trust,new_plan_path,new_plan,new_meta,new_records,_=fifth_candidate(
            work,bundle,release,source,predecessor,metadata,records,settled,transfer,canonical=True)
        cow.require(new_plan['job_id']!=job and new_plan['operation_id']!=plan['operation_id'],
                    'fresh job and operation after B8 close')
        new_policies=cow.cow_install_policies(new_plan_path,new_plan,release,new_meta,new_records,settled)
        new_deployment=cow.successor_deployment(new_work,new_policies,new_trust)
        start=command[:4]+['--config-cow-staged-job',new_deployment,transfer]
        with cow.successor_install_mounts(bundle.parent,native):
            result=subprocess.run(start,stdout=subprocess.PIPE,timeout=420)
        cow.require(len(result.stdout)<=256*1024,'bounded fifth install evidence')
        print(result.stdout.decode(),end='',flush=True)
        cow.require(result.returncode==0,'fifth signed install/activation')
        fresh=marker(index,plan)
        cow.require(fresh==tombstone[0] and all(not path.exists() for path in paths),
                    'exact fourth tombstone survives fifth install')
        factory=json.loads((cow.ROOT/'factory.json').read_text())
        cow.require(cow.sha(cow.ROOT/'identity.bin')==factory['identity_sha256'] and
                    cow.sha(cow.ROOT/'credential.bin')==factory['credential_sha256'],
                    'fifth install preserves factory identity and credentials')
        cow.emit('rl09_cow_installed',job=new_plan['job_id'],generation=4,source_slot='B',target_slot='A',
                 boot=observed['boot'],plan_sha256=cow.sha(new_plan_path),identity_preserved=True,
                 credential_preserved=True,production_admission=False)
        cow.emit('rl09_cow_b8_fifth_activated',job=new_plan['job_id'],cancelled_job=job,
                 exact_old_tombstone=True,quota_guard_tested=False,production_admission=False)
        return
    if case=='quota':
        new_work,native,trust_path,plan_path,new_plan,new_metadata,new_records,_=fifth
        new_policies=cow.cow_install_policies(plan_path,new_plan,release,new_metadata,new_records,settled)
        new_deployment=cow.successor_deployment(new_work,new_policies,trust_path)
        with cow.successor_install_mounts(bundle.parent,native):
            next_cut=subprocess.run(command[:-2]+[new_deployment,transfer],capture_output=True,timeout=290)
        cow.require(next_cut.returncode==0 and len(next_cut.stdout)<=256*1024,'B8 fifth genuine job reaches prepare')
        print(next_cut.stdout.decode(),end='',flush=True)
        events=[json.loads(line) for line in next_cut.stdout.splitlines() if line.startswith(b'{')]
        refilled=json.loads(registry.read_bytes())
        phases=[item for item in events if item.get('event')=='config_cow_phase_completed']
        terminal=[item for item in events if item.get('event')=='config_cow_staged_job']
        cow.require([item['phase'] for item in phases]==['reserve','hold','prepare'] and
                    [item['phase'] for item in terminal]==['cancelled'] and
                    all(item.get('job')==new_plan['job_id'] for item in phases+terminal) and
                    len(refilled['jobs'])==4 and refilled['maintenance']['job_id']==new_plan['job_id'] and
                    marker(index,plan)['completed'] and sector_sha()==before and
                    cow.sha(cow.ROOT/'context/install-context.json')==context_sha and
                    cow.sha(cow.ROOT/'selection/selection.json')==selection_sha,'B8 fifth admitted, prior fence still complete')
        cow.emit('rl09_cow_b8_quota',boot=observed['boot'],slot=observed['slot'],job=job,
                 admitted_job=new_plan['job_id'],full_entries=4,before_admission_blocked=True,
                 remaining_after_close=len(settled['jobs']),new_job_prepared=True,nor_sha256=before,
                 effect_dispatches=0,production_admission=False)
