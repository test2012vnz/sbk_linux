#!/usr/bin/env python3
"""Create private B1 fault-test guests from an audited RL09 signed cohort."""
import argparse
import ast
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import uuid

from ota_probe_package import stage_executable
from ota_uboot_lab import ENV_BYTES, MIB, REPO, create_erased_flash, decode_environment, sha


def runner():
    spec = importlib.util.spec_from_file_location('cow', Path(__file__).with_name('run-rl09-cow-lab.py'))
    cow = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(cow)
    return cow


def private(path):
    if Path('/var/tmp') not in path.parents or path.resolve() != path:
        raise ValueError('canonical private lab path required')


def copy(source, target, expected):
    if source.is_symlink() or not source.is_file() or sha(source) != expected:
        raise ValueError('audited lab input changed: ' + source.name)
    subprocess.run(['cp', '--reflink=auto', '--sparse=always', '--', source, target], check=True)
    if sha(target) != expected:
        raise ValueError('copied lab bytes changed: ' + target.name)


def write(path, value):
    with path.open('x') as stream:
        json.dump(value, stream, sort_keys=True, indent=2)
        stream.write('\n')


def seed(origin, initial, output, bundle_sha, *, startup_base=None):
    cow = runner()
    prepared = json.loads(initial.read_text())
    signed = json.loads((origin/'signed.json').read_text())
    settings = json.loads((origin/'settings.json').read_text())
    if (signed['B1']['bundle_sha256'] != bundle_sha or not settings.get('pre_ota_service_data') or
            settings.get('execution_actors') or sha(Path(prepared['firmware'])) != prepared['firmware_sha256']):
        raise ValueError('audited signed B1 provenance required')
    hashes = {}
    output.mkdir(mode=0o700)
    for name, key in (('A', 'A0'), ('B', 'B0')):
        row = next(r for r in prepared['disks'] if r['name'] == name)
        if row['initial_sha256'] != signed[key]['image_sha256']:
            raise ValueError('signed factory slot mismatches initial metadata')
        copy(Path(signed[key]['image']), output/Path(row['file']).name, row['initial_sha256'])
    for filename, digest in (('paired-boot.ext4', next(r['initial_sha256'] for r in prepared['disks'] if r['name']=='boot')),
                             ('Image', prepared['kernel_image_sha256'])):
        copy(origin/filename, output/filename, digest)
    create_erased_flash(output/'envstore.img')
    state = output/'state-stage'
    state.mkdir(mode=0o755)
    cow.image(output, 'state', state, 1024 * MIB)
    payload = output/'payload-stage'
    payload.mkdir(mode=0o700)
    if startup_base is None:
        cow.stage_helpers(payload)
    else:
        provenance = json.loads((startup_base/'rl10-seed-provenance.json').read_bytes())
        if provenance['signed_index_sha256'] != sha(origin/'signed.json') or provenance['audited_source'] != str(origin):
            raise ValueError('startup harness belongs to a different signed cohort')
        source = startup_base/'payload-stage'
        inventory = json.loads((source/'harness.json').read_bytes())
        for name, artifact in inventory['files'].items():
            if Path(name).name != name or not name.endswith('.py') or (source/name).stat().st_size != artifact['bytes']:
                raise ValueError('invalid frozen startup helper')
            copy(source/name, payload/name, artifact['sha256'])
        copy(source/'harness.json', payload/'harness.json', sha(source/'harness.json'))
    for name in ('A0', 'B0', 'B1', 'A2'):
        # The bootstrap needs factory inventory. The installer later uses
        # its own job-1/valid.raucb, copied exclusively from RL10 staging.
        copy(Path(signed[name]['bundle']), payload/(name+'.raucb'), signed[name]['bundle_sha256'])
    for filename in ('platform.json', 'releases.json'):
        copy(origin/'payload-stage'/filename, payload/filename, sha(origin/'payload-stage'/filename))
    cow.image(output, 'payload', payload, 512 * MIB)
    prepared['envstore'] = str(output/'envstore.img')
    for row in prepared['disks']:
        filename = Path(row['file']).name
        digest = sha(output/filename)
        hashes[filename] = digest
        row.update(file=str(output/filename), initial_sha256=digest)
    settings['output'] = str(output)
    write(output/'settings.json', settings)
    write(output/'inputs.json', prepared)
    for name in ('signed.json', 'cohort-lineage.json'):
        copy(origin/name, output/name, sha(origin/name))
    write(output/'rl10-seed-provenance.json', {'audited_source':str(origin), 'initial_inputs_sha256':sha(initial),
          'signed_index_sha256':sha(origin/'signed.json'), 'boot_assets_unchanged':True,
          'fresh_lab_state_and_erased_nor':True, 'disk_sha256':hashes | {'envstore.img':sha(output/'envstore.img')}})


def fork(parent, output, *, activated=False):
    prepared = json.loads((parent/'inputs.json').read_text())
    report = json.loads((parent/'startup-report.json').read_text())
    if report.get('signed_manager_bootstrap_verified') is not True or report.get('signed_install_tested') is not False:
        raise ValueError('fork requires a verified startup checkpoint')
    if activated:
        install = json.loads((parent/'install-report.json').read_text())
        if (install['job'] != 'b'*32 or install['signed_install_tested'] is not True or
                install['activation_tested'] is not True or any((parent/name).exists()
                for name in ('cold-command.json','cold-serial.log','target-health-report.json'))):
            raise ValueError('trial fork requires an activated B1 that has never booted')
    elif (parent/'install-report.json').exists():
        raise ValueError('startup fork requires an untouched install path')
    output.mkdir(mode=0o700)
    names = ('Image', 'settings.json', 'startup-report.json', 'signed.json', 'cohort-lineage.json',
             'rl10-seed-provenance.json', 'envstore.img')
    if activated:
        names += ('install-report.json', 'rl10-staging-handoff.json', 'rl10-snapshot-parent.json',
                  'install-rl10-wan.json', 'install-serial.log', 'install-command.json')
    hashes = {name:sha(parent/name) for name in names}
    for row in prepared['disks']:
        name = Path(row['file']).name
        hashes[name] = sha(parent/name)
        expected = install['images_sha256'][row['name']] if activated and row['name'] in ('A','B') else row['initial_sha256']
        if Path(row['file']).parent != parent or row['name'] != 'journal' and expected != hashes[name]:
            raise ValueError('fork startup inputs changed unexpectedly')
        row.update(file=str(output/name), initial_sha256=hashes[name])
    for name, digest in hashes.items():
        copy(parent/name, output/name, digest)
    if any(path.is_symlink() for path in (parent/'payload-stage').rglob('*')):
        raise ValueError('unexpected symlink in startup payload tree')
    shutil.copytree(parent/'payload-stage', output/'payload-stage')
    prepared['envstore'] = str(output/'envstore.img')
    write(output/'inputs.json', prepared)
    name = 'rl10-activation-parent.json' if activated else 'rl10-snapshot-parent.json'
    write(output/name, {'source':str(parent), 'sha256':hashes, 'counter_rearmed':False})


def install_probe_source(frozen, workspace):
    # Keep the audited guest entry point and replace only the approved function.
    def region(source):
        node, = [node for node in ast.parse(source).body if isinstance(node, ast.FunctionDef)
                 and node.name == 'install_probe']
        return node.lineno - 1, node.end_lineno

    start, end = region(frozen)
    source_start, source_end = region(workspace)
    lines = frozen.splitlines(keepends=True)
    helpers = workspace.splitlines(keepends=True)
    cancel = next(node for node in ast.parse(workspace).body if isinstance(node, ast.FunctionDef)
                  and node.name == 'cancel_staged_install')
    lines[start:end] = helpers[cancel.lineno - 1:cancel.end_lineno] + ['\n', '\n'] + helpers[source_start:source_end]
    return ''.join(lines)


def ingress_reset(parent, output, route, binaries, sysroot, initial=None, bundle_sha=None, startup_base=None,
                  *, staged_apply=False, cancel_install=False, runtime_gate=None):
    private(binaries)
    private(sysroot)
    if route not in ('https', 'web'):
        raise ValueError('explicit T04 transport required')
    fresh = initial is not None
    if fresh:
        private(startup_base)
        seed(parent, initial, output, bundle_sha, startup_base=startup_base)
    else:
        fork(parent, output)
    cow = runner()
    prepared_path = output/'inputs.json'
    prepared = json.loads(prepared_path.read_bytes())
    with Path(prepared['envstore']).open('rb') as stream:
        raw_env = stream.read(ENV_BYTES)
    if fresh and raw_env != b'\xff' * ENV_BYTES:
        raise ValueError('T04 fresh factory NOR must be erased')
    before_env = {} if fresh else decode_environment(raw_env)
    left = 3 if fresh else int(before_env['BOOT_A_LEFT'], 16)
    if not fresh and (before_env['BOOT_ORDER'] not in ('A B', 'B A') or left < (1 if staged_apply else 2)
                      or int(before_env['BOOT_B_LEFT'], 16) != 0):
        raise ValueError('T04 needs two unconsumed boots of the stable source')
    payload = output/'payload-stage'
    tools = payload/'rl10-ingress-tools'
    tools.mkdir(mode=0o700)
    for name in ('sbk-edge-ota-transfer', 'sbk-edge-manager-web', 'sbk-edge-ipc-lab', 'openssl'):
        # Noble libcurl brings a 35-library transitive closure to this LAB.
        stage_executable(tools, binaries/name, sysroot, name, library_limit=40 if name == 'sbk-edge-ota-transfer' else 32)
    if runtime_gate is not None:
        stage_executable(tools, binaries/'sbk-edge-runtime-service', sysroot, 'sbk-edge-runtime-service',
                         additional_libraries={'libmodbus.so.5':binaries/'libmodbus.so.5'})
    assets = {'pl10/https_test.py':'tests/pl10/https_test.py',
              'pl10/capabilities_process_test.py':'tests/pl10/capabilities_process_test.py',
              'pl10/http_lab.py':'tests/pl10/http_lab.py',
              'web_ui/web.html':'web_ui/web.html',
              'configs/lab/lab-1rs485-1eth.hardware.json':'configs/lab/lab-1rs485-1eth.hardware.json'}
    for target, source in assets.items():
        path = tools/target
        path.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(REPO/source, path)
    # The minimal signed slot does not provision the OpenSSL command-line config.
    (tools/'openssl.cnf').write_text('[req]\ndistinguished_name = dn\n[dn]\n')
    guest_entry = payload/'gateway_cow_rl09.py'
    harness = payload/'harness.json'
    inventory = json.loads(harness.read_bytes())
    if inventory['files'][guest_entry.name]['sha256'] != sha(guest_entry):
        raise ValueError('T04 requires the frozen guest entry point')
    original = guest_entry.read_text()
    anchor = "            elif request.get('mode')=='target-boot':\n"
    if original.count(anchor) != 1:
        raise ValueError('T04 frozen guest entry point changed')
    hook = ("            elif request.get('mode')=='rl10-ingress-reset':\n"
            "                from gateway_ota_ingress_lab import run\n"
            "                run(request, observed)\n")
    mode = 'rl10-ingress-reset'
    added = []
    if staged_apply:
        mode = 'rl10-ingress-apply'
        original = install_probe_source(original, (REPO/'tests/integration/gateway_cow_rl09.py').read_text())
        hook = ("            elif request.get('mode')=='rl10-ingress-apply':\n"
                "                from gateway_ota_ingress_lab import receive_for_install\n"
                "                ingress = receive_for_install(request, observed)\n"
                "                install_probe({'mode':'install', 'job':1}, observed, ingress=ingress, "
                f"cancel_install={cancel_install!r}, runtime_gate={runtime_gate!r})\n")
        supervisor = payload/'sbk-edge-supervisor.py'
        supervisor.chmod(0o600)
        shutil.copyfile(REPO/'packaging/service'/supervisor.name, supervisor)
        added.append(supervisor)
        launcher = tools/'bin/require-ready'
        launcher.write_text('#!/bin/sh\nexport LD_LIBRARY_PATH=/payload/rl10-ingress-tools/lib:/lib:/usr/lib/aarch64-linux-gnu\n'
                            'exec /payload/rl10-ingress-tools/bin/sbk-edge-ota-transfer "$@"\n')
        launcher.chmod(0o500)
        if runtime_gate is not None:
            for name in ('gateway_ota_maintenance_lab.py', 'runtime_ota_maintenance_test.py'):
                path = payload/name
                shutil.copyfile(REPO/'tests/integration'/name, path)
                added.append(path)
    original = original.replace(anchor, hook + anchor)
    if route == 'web' and not staged_apply:
        # The transport-only scenario starts from the verified boot-source
        # probe and does not create any COW admission or install authority.
        startup = '        observed = startup_probe()\n'
        if original.count(startup) != 1:
            raise ValueError('T04 frozen startup hook changed')
        probe = ("        if request == {'mode':'rl10-ingress-reset', 'route':'web'}:\n"
                 "            from gateway_ota_ingress_lab import run\n"
                 "            run(request, {'slot':Path('/etc/sbk-slot').read_text().strip(),\n"
                 "                          'boot':Path('/proc/sys/kernel/random/boot_id').read_text().strip()})\n"
                 "            finish_scenario_boot()\n"
                 "            sys.exit(0)\n")
        original = original.replace(startup, probe + startup)
    guest_entry.chmod(0o600)
    guest_entry.write_text(original)
    helper = payload/'gateway_ota_ingress_lab.py'
    shutil.copyfile(REPO/'tests/integration'/helper.name, helper)
    for file in (guest_entry, helper, *added):
        file.chmod(0o400)
        inventory['files'][file.name] = {'bytes':file.stat().st_size, 'sha256':sha(file)}
    harness.unlink()
    write(harness, inventory)
    staged = {path.relative_to(tools).as_posix():sha(path) for path in sorted(tools.rglob('*')) if path.is_file()}
    releases = json.loads((output/'signed.json').read_bytes())
    signed = releases['B1']
    bundle = payload/'B1.raucb'
    if sha(bundle) != signed['bundle_sha256'] or bundle.stat().st_size <= 65536:
        raise ValueError('T04 needs the exact audited signed B1 bytes')
    if staged_apply:
        job = payload/'job-1'
        job.mkdir(mode=0o700)
        copy(bundle, job/'valid.raucb', signed['bundle_sha256'])
        cow.stage_first_install_policy(output, releases)
    write(payload/'rl10-ingress.json', {'route':route, 'bundle_sha256':signed['bundle_sha256'],
                                        'bundle_bytes':bundle.stat().st_size, 'files':staged})
    write(payload/'scenario.json', {'mode':mode, 'route':route})
    payload_row = next(row for row in prepared['disks'] if row['name'] == 'payload')
    image = Path(payload_row['file'])
    image.unlink()
    cow.image(output, 'payload', payload, 512 * MIB, log_name='ingress-mkfs-payload.log')
    payload_row['initial_sha256'] = sha(image)
    protected_images = {row['name']:row['initial_sha256'] for row in prepared['disks'] if row['name'] in ('boot', 'A', 'B', 'payload')}
    if staged_apply:
        prepared['rl10_staged_apply_route'] = route
    else:
        prepared['rl10_ingress_reset'] = route
    prepared_path.unlink()
    write(prepared_path, prepared)
    write(output/'ingress-provenance.json', {'route':route, 'mode':mode, 'protected_images':protected_images, 'files':staged,
                                            'bundle_sha256':sha(bundle),
                                            'guest_scripts':{file.name:sha(file) for file in (guest_entry, helper, *added)}})
    with Path(prepared['envstore']).open('rb') as stream:
        stream.seek(ENV_BYTES)
        before_tail = hashlib.file_digest(stream, 'sha256').hexdigest()
    settings = json.loads((output/'settings.json').read_bytes())
    host = Path(prepared['qemu']).parents[2]
    # Transport-only Web uses wall clock. Keep the signed COW clock for
    # both transports when the probe runs the protected installer.
    clock_model = 'wall' if route == 'web' and not staged_apply else settings.get('gateway_clock_model', 'wall')
    prepared.update(gateway_boot=True, gateway_clock_model=clock_model,
                    gateway_clock_sleep=settings.get('gateway_clock_sleep', False),
                    environment=dict(os.environ, LD_LIBRARY_PATH=f'{host}/usr/lib/x86_64-linux-gnu:{host}/lib/x86_64-linux-gnu'))
    spec = importlib.util.spec_from_file_location('signed_install', Path(__file__).with_name('run-ota-signed-install-lab.py'))
    install = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(install)
    if fresh:
        prepared['rl10_ingress_factory_marker'] = str(uuid.uuid4())
    result = install.exercise(output, prepared, cold=not fresh, generation=True)
    if staged_apply:
        verify_staged_apply(output, prepared, result, route, left, protected_images, before_tail,
                            cancel_install=cancel_install, runtime_gate=runtime_gate)
        return
    expected = [f'SBK_BOOT_SELECTION slot=A A={left-i} B=0' for i in (1, 2)]
    if result['selections'] != expected:
        raise ValueError('T04 unexpected boot selections or trial counters')
    for row in prepared['disks']:
        if row['name'] in protected_images and sha(Path(row['file'])) != protected_images[row['name']]:
            raise ValueError('T04 changed protected image ' + row['name'])
    with Path(prepared['envstore']).open('rb') as stream:
        after_env = decode_environment(stream.read(ENV_BYTES))
        after_tail = hashlib.file_digest(stream, 'sha256').hexdigest()
    deltas = [row for row in result['events'] if row['event'] in ('rl10_ingress_partial','rl10_ingress_recovered')]
    stable_env = {key:value for key,value in after_env.items() if key != 'BOOT_A_LEFT'}
    environment_sha = hashlib.sha256(json.dumps(stable_env, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
    if (after_tail != before_tail or after_env.get('BOOT_A_LEFT') != str(left - 2) or len(deltas) != 2 or
            any(row.get('env_sha256') != environment_sha for row in deltas) or
            (not fresh and after_env != before_env | {'BOOT_A_LEFT':str(left - 2)}) or
            (fresh and (after_env.get('BOOT_ORDER') != 'A B' or after_env.get('BOOT_B_LEFT') != '0' or
                        after_env.get('SBK_LAB_MARKER') != prepared['rl10_ingress_factory_marker']))):
        raise ValueError('T04 unexpected effect on NOR state')
    write(output/'ingress-result.json', {'route':route, 'selections':expected, 'a_boots_consumed':2,
                                         'protected_images':protected_images, 'nor_tail_sha256':after_tail,
                                         'events':deltas})


def verify_staged_apply(output, prepared, result, route, left, protected_images, before_tail, *, cancel_install=False,
                        runtime_gate=None):
    def event(name):
        rows = [row for row in result['events'] if row['event'] == name]
        if len(rows) != 1:
            raise ValueError('T10 requires one ' + name)
        return rows[0]

    transfer = event('rl10_ingress_for_install')
    boot = event('rl09_cow_boot_complete')
    phases = [row for row in result['events'] if row['event'] == 'config_cow_phase_completed']
    latches = [row for row in result['events'] if row['event'] == 'config_cow_staged_job']
    deferred = runtime_gate == 'pending'
    expected_phases = ['reserve', 'hold', 'prepare']
    if not deferred:
        expected_phases.append('install')
    cancel = None
    maintenance = None
    if runtime_gate is not None:
        witness = event('rl10_runtime_transport')
        maintenance = event('config_cow_runtime_maintenance')
        if (witness['state'] != runtime_gate or maintenance['state'] != ('deferred' if deferred else 'held') or
                maintenance['job'] != transfer['job']):
            raise ValueError('T11 Runtime transport and install gate disagree')
    if deferred:
        if any(row['event'] in ('rl09_cow_installed', 'config_cow_awaiting_reboot') or
               row['event'] == 'config_cow_phase_started' and row['phase'] == 'activate' for row in result['events']):
            raise ValueError('T11 deferred job reached activation')
    elif cancel_install:
        cancel = event('rl10_cancel_during_write')
        if (any(row['event'] in ('rl09_cow_installed', 'config_cow_awaiting_reboot') or
                row['event'] == 'config_cow_phase_started' and row['phase'] == 'activate' for row in result['events']) or
                cancel['job'] != transfer['job'] or not 0 < cancel['sectors_written'] < cancel['slot_sectors']):
            raise ValueError('T10 requires cancellation during actual writes, with no activation')
    else:
        expected_phases.append('activate')
        if event('rl09_cow_installed')['job'] != transfer['job'] or event('config_cow_awaiting_reboot')['job'] != transfer['job']:
            raise ValueError('T10 requires activation of the staged job')
    latch = 'deferred' if deferred else 'cancelled_after_install' if cancel_install else 'activated'
    expected_latches = [{'event':'config_cow_staged_job', 'job':'b'*32, 'phase':latch}] * (2 if runtime_gate is None else 1)
    if (result['selections'] != [f'SBK_BOOT_SELECTION slot=A A={left-1} B=0'] or
            [row['phase'] for row in phases] != expected_phases or
            latches != expected_latches or transfer['route'] != route or
            transfer['boot'] != uuid.UUID(boot['boot']).hex):
        raise ValueError('T10 expected exact staged install and duplicate observation in one boot')
    signed = json.loads((output/'signed.json').read_bytes())
    images = {row['name']:sha(Path(row['file'])) for row in prepared['disks'] if row['name'] in protected_images}
    if (transfer['bundle_sha256'] != signed['B1']['bundle_sha256'] or
            images != (protected_images if deferred else protected_images | {'B':signed['B1']['image_sha256']})):
        raise ValueError('T10 exact signed raw slots, boot and payload')
    with Path(prepared['envstore']).open('rb') as stream:
        environment = decode_environment(stream.read(ENV_BYTES))
        tail = hashlib.file_digest(stream, 'sha256').hexdigest()
    if (tail != before_tail or environment['BOOT_A_LEFT'] != str(left - 1) or
            (prepared.get('rl10_ingress_factory_marker') is not None and
             environment['SBK_LAB_MARKER'] != prepared['rl10_ingress_factory_marker'])):
        raise ValueError('T10 expected exact protected NOR')
    if cancel_install or deferred:
        stable = {key:value for key,value in environment.items() if key != 'BOOT_A_LEFT'}
        digest = hashlib.sha256(json.dumps(stable, sort_keys=True, separators=(',', ':')).encode()).hexdigest()
        if digest != transfer['env_sha256']:
            raise ValueError('T10 cancelled job changed the boot environment')
    elif (environment['BOOT_ORDER'], environment['BOOT_B_LEFT'], environment['SBK_TRIAL_GENERATION'],
          environment['SBK_TRIAL_BOOT']) != ('B A', '1', '1', boot['boot']):
        raise ValueError('T10 expected bound activation')
    write(output/'staged-install-result.json', {'route':route, 'boot':boot, 'phases':phases,
        'duplicate_observed':runtime_gate is None, 'images_sha256':images, 'nor_tail_sha256':tail,
        'events':latches, 'cancel':cancel, 'maintenance':maintenance})


def web_status_trial(parent, output, binaries, sysroot):
    """Fork the exact stopped T11 B1 trial and refresh only Web LAB assets."""
    private(binaries)
    private(sysroot)
    files = {}
    for row in (parent/'snapshot.sha256').read_text().splitlines():
        digest, name = row.split('  ', 1)
        if name in files or Path(name).name != name or sha(parent/name) != digest:
            raise ValueError('T14 stopped-parent digest mismatch')
        files[name] = digest
    result = json.loads((parent/'staged-install-result.json').read_bytes())
    signed = json.loads((parent/'signed.json').read_bytes())
    job = 'b' * 32
    if (result['maintenance'] != {'event':'config_cow_runtime_maintenance','job':job,'state':'held'} or
            result['events'] != [{'event':'config_cow_staged_job','job':job,'phase':'activated'}] or
            [row['phase'] for row in result['phases']] != ['reserve','hold','prepare','install','activate'] or
            result['images_sha256']['A'] != signed['A0']['image_sha256'] or
            result['images_sha256']['B'] != signed['B1']['image_sha256']):
        raise ValueError('T14 requires verified T11 activation')
    prepared = json.loads((parent/'inputs.json').read_bytes())
    with (parent/'envstore.img').open('rb') as stream:
        before = decode_environment(stream.read(ENV_BYTES))
        if hashlib.file_digest(stream, 'sha256').hexdigest() != result['nor_tail_sha256']:
            raise ValueError('T14 stopped NOR tail changed')
    if (before.get('SBK_TRIAL_BOOT'), before.get('BOOT_ORDER'), before.get('BOOT_B_LEFT')) != (result['boot']['boot'],'B A','1'):
        raise ValueError('T14 target has already booted')
    origin_payload = parent/'payload-stage'
    if any(path.is_symlink() for path in origin_payload.rglob('*')):
        raise ValueError('unexpected link in T11 payload')
    output.mkdir(mode=0o700)
    for row in prepared['disks']:
        path = Path(row['file'])
        if path.parent != parent:
            raise ValueError('disk is outside the stopped parent')
        copy(path, output/path.name, files[path.name])
        row.update(file=str(output/path.name), initial_sha256=files[path.name])
    for name in ('envstore.img','Image','signed.json','settings.json','cohort-lineage.json','install-serial.log','install-command.json'):
        copy(parent/name, output/name, files[name])
    prepared['envstore'] = str(output/'envstore.img')
    payload = output/'payload-stage'
    shutil.copytree(origin_payload,payload)
    tools = payload/'rl10-ingress-tools'
    new_programs = {}
    for name in ('sbk-edge-ota-transfer','sbk-edge-manager-web'):
        file = tools/'bin'/name
        file.unlink()
        staged = stage_executable(tools, binaries/name, sysroot, name, library_limit=40)
        new_programs[name] = staged['files'][0]['sha256']
    write(payload/'rl10-web-status.json', {'version':1,'job':job})
    write(output/'inputs.json',prepared)
    records = [json.loads(line) for line in (parent/'install-serial.log').read_text().splitlines() if line.startswith('{')]
    startup, = [row for row in records if row['event']=='rl09_cow_startup' and row['boot']==result['boot']['boot']]
    write(output/'startup-report.json', startup)
    write(output/'install-report.json', {'boot':result['boot'], 'job':job, 'generation':1,
          'phases':result['phases'], 'execution_actor_package':None,
          'images_sha256':{slot:result['images_sha256'][slot] for slot in ('A','B')},
          'identity_sha256':startup['identity_sha256'], 'credential_sha256':startup['credential_sha256'],
          'signed_install_tested':True,'activation_tested':True,'target_boot_tested':False,
          'health_confirmation_tested':False,'production_admission':False})
    write(output/'web-status-parent.json', {'source':str(parent),'sha256':files,'programs':new_programs,
                                            'counter_rearmed':False})
    if any(sha(parent/name) != digest for name,digest in files.items()):
        raise ValueError('T14 fork changed parent')


if __name__ == '__main__':
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('seed', 'fork', 'trial-fork', 'ingress-reset', 'ingress-apply', 'web-status-trial'))
    parser.add_argument('origin', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--initial', type=Path)
    parser.add_argument('--bundle-sha')
    parser.add_argument('--route', choices=('https', 'web'))
    parser.add_argument('--arm-bin', type=Path)
    parser.add_argument('--sysroot', type=Path)
    parser.add_argument('--startup-base', type=Path)
    parser.add_argument('--cancel-during-install', action='store_true')
    parser.add_argument('--runtime-gate', choices=('pending', 'drained'))
    a = parser.parse_args()
    private(a.origin)
    private(a.output)
    if a.cancel_during_install and a.mode != 'ingress-apply':
        parser.error('cancellation requires ingress-apply')
    if a.runtime_gate is not None and (a.mode != 'ingress-apply' or a.cancel_during_install):
        parser.error('Runtime maintenance requires ingress-apply without cancellation')
    if a.mode == 'seed':
        if a.initial is None or a.bundle_sha is None:
            parser.error('seed requires --initial and --bundle-sha')
        seed(a.origin, a.initial, a.output, a.bundle_sha)
    elif a.mode == 'web-status-trial':
        if a.arm_bin is None or a.sysroot is None:
            parser.error('web-status-trial requires --arm-bin and --sysroot')
        web_status_trial(a.origin, a.output, a.arm_bin, a.sysroot)
    elif a.mode in ('ingress-reset', 'ingress-apply'):
        if a.route is None or a.arm_bin is None or a.sysroot is None:
            parser.error('ingress-reset requires --route, --arm-bin and --sysroot')
        if len([param for param in (a.initial, a.bundle_sha, a.startup_base) if param is not None]) not in (0, 3):
            parser.error('fresh ingress-reset requires --initial, --bundle-sha and --startup-base')
        ingress_reset(a.origin, a.output, a.route, a.arm_bin, a.sysroot, a.initial, a.bundle_sha, a.startup_base,
                      staged_apply=a.mode == 'ingress-apply', cancel_install=a.cancel_during_install,
                      runtime_gate=a.runtime_gate)
    else:
        fork(a.origin, a.output, activated=a.mode == 'trial-fork')
