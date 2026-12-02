"""Independent host checks of booted slots after actual signed installation."""
from pathlib import Path
import re
from ota_uboot_lab import MACS, ENV_BYTES, TAIL_OFFSET, TAIL_SENTINEL, decode_environment, sha


def verify_trial(prepared, policy, first, cold, mode, gateway=None):
    if prepared.get('health_no_effect'):
        from ota_health_no_effect import verify_no_effect
        return verify_no_effect(prepared, policy, first, cold, mode, gateway)
    if prepared.get('health_recovery'):
        from ota_health_recovery import verify_recovery
        return verify_recovery(prepared, policy, first, cold, mode, gateway)
    if prepared.get('health_owner'):
        from ota_health_trial import verify_native_health_trial
        return verify_native_health_trial(prepared, policy, first, cold, mode, gateway)
    events = first['events'] + cold['events']
    trials = [row for row in events if row['event'] == 'uboot_installed_trial']
    boots = [row for row in events if row['event'] == 'uboot_signed_install_boot']
    sources = [row for row in events if row['event'] == 'uboot_native_source']
    installs = [row for row in events if row['event'] == 'uboot_signed_install']
    phases = ['activated', 'confirmed', 'retained'] if mode == 'confirm' else ['activated', 'probation-failed', 'fallback', 'fallback']
    slots = ['A', 'B', 'B'] if mode == 'confirm' else ['A', 'B', 'A', 'A']
    writes = [1, 1, 0] if mode == 'confirm' else [1, 0, 0, 0]
    if len(installs) != 1 or len(boots) != len(phases) or len(sources) != len(phases): raise ValueError('installed trial cardinality')
    if [row['phase'] for row in trials] != phases or [row['slot'] for row in trials] != slots or [row['effect_dispatches'] for row in trials] != writes: raise ValueError('installed trial phases/effects')
    if len({row['boot'] for row in boots}) != len(boots): raise ValueError('boot identity not renewed')
    selections = first['selections'] + cold['selections']
    for boot, trial, source, selection in zip(boots, trials, sources, selections, strict=True):
        matched = re.fullmatch(r'SBK_BOOT_SELECTION slot=([AB]) A=(\d+) B=(\d+)', selection)
        expected_counts = {'A': int(matched[2]), 'B': int(matched[3])} if matched else None
        if not matched or matched[1] != boot['slot'] or boot['slot'] != trial['slot'] or source['slot'] != boot['slot'] or source['root_serial'] != 'SBKLAB-' + boot['slot']: raise ValueError('selected/mounted slot mismatch')
        if {item['bootname']: item['remaining'] for item in source['attempts']} != expected_counts: raise ValueError('kernel/bootloader counters mismatch')
        if trial['boot'] != boot['boot'] or source['boot'] != boot['boot'].replace('-', '') or not 196608 <= boot['memtotal_kib'] <= 262144 or sorted(boot['macs']) != sorted(MACS): raise ValueError('boot context/RAM/NIC mismatch')
        if trial['production_admission'] is not False or trial['full_app_health'] is not False or trial['lab_probation_only'] is not True or trial['journal_version'] != 3 or trial['candidate_sha256'] != policy['image_sha256']: raise ValueError('trial authority/image mismatch')
    install = installs[0]
    if install['version'] != (1 if policy['version'] == 1 else 2) or install['image_bytes'] != policy['image_bytes']: raise ValueError('install policy/layout version mismatch')
    if install['candidate_sha256'] != policy['image_sha256'] or install['boot'] != boots[0]['boot'] or install['production_admission'] is not False or install['boot_activation'] is not False: raise ValueError('install/activation source mismatch')
    if any(install[key] is not True for key in ['wrong_ca_denied', 'tamper_denied', 'inactive_written', 'readback_verified', 'child_quiesced']): raise ValueError('install gates')
    if len({row['install_operation'] for row in trials}) != 1 or trials[0]['install_operation'] != install['operation'] or len({row['activation_operation'] for row in trials}) != 1: raise ValueError('operation lineage changed')
    for disk in prepared['disks']:
        current = sha(Path(disk['file']))
        if disk['name'] == 'B':
            if current != policy['image_sha256'] or current == disk['initial_sha256']: raise ValueError('booted B is not the installed image')
        elif disk.get('readonly', True) and current != disk['initial_sha256']: raise ValueError('readonly fallback/boot/payload changed')
    with Path(prepared['envstore']).open('rb') as source:
        state = decode_environment(source.read(ENV_BYTES)); source.seek(TAIL_OFFSET)
        if source.read(len(TAIL_SENTINEL)) != TAIL_SENTINEL: raise ValueError('NOR tail lost')
    counts = {'BOOT_ORDER': 'B A', 'BOOT_A_LEFT': '2' if mode == 'confirm' else '0', 'BOOT_B_LEFT': '2' if mode == 'confirm' else '0'}
    if any(state[key] != value for key, value in counts.items()) or state.get('SBK_TRIAL_OP') != trials[0]['activation_operation'] or state.get('SBK_TRIAL_BOOT') != boots[0]['boot']: raise ValueError('persisted activation/counters mismatch')
    if mode == 'confirm':
        if state.get('SBK_CONFIRM_BOOT') != boots[1]['boot'] or not re.fullmatch(r'[0-9a-f]{32}', state.get('SBK_CONFIRM_OP', '')) or state['SBK_CONFIRM_OP'] == state['SBK_TRIAL_OP']: raise ValueError('confirmation receipt origin mismatch')
    elif 'SBK_CONFIRM_OP' in state: raise ValueError('failed probation confirmed')
    paired = policy['version'] in (2, 3)
    image_events = [row for row in events if row['event'] == 'uboot_paired_image']
    if paired:
        if gateway is None or any(install[field] != policy[field] for field in ['layout', 'kernel_sha256', 'kernel_release']): raise ValueError('paired install policy mismatch')
        kernel_logs = first['kernels'] + cold['kernels']
        if len(image_events) != len(boots) or kernel_logs != ['SBK_BOOT_KERNEL slot=' + slot + ' device=' + ('1:0' if slot == 'A' else '2:0') for slot in slots]: raise ValueError('per-slot kernel selection/cardinality')
        for boot, image in zip(boots, image_events, strict=True):
            if image['slot'] != boot['slot'] or image['boot'] != boot['boot'] or image['layout'] != policy['layout'] or image['kernel_sha256'] != policy['kernel_sha256'] or image['kernel_release'] != policy['kernel_release'] or image['running_services_verified'] is not False or image['production_admission'] is not False or image['application_files'] != gateway['applications']: raise ValueError('kernel/application image proof')
    elif image_events: raise ValueError('unexpected paired proof in v1')
    gateway_events = [row for row in events if row['event'] == 'uboot_gateway_health']
    gateway_boot = bool(gateway and gateway['version'] == 2)
    if gateway_boot:
        if len(gateway_events) != len(boots): raise ValueError('gateway running boot cardinality')
        expected_apps = {item['id']: item['sha256'] for item in gateway['applications']}
        persistent = gateway_events[0]['persistent_pair']
        for boot, observed in zip(boots, gateway_events, strict=True):
            if observed['boot'] != boot['boot'] or observed['slot'] != boot['slot'] or observed['persistent_pair'] != persistent: raise ValueError('gateway boot/persistent pair mismatch')
            if {name: item['sha256'] for name, item in observed['processes'].items()} != expected_apps: raise ValueError('gateway actual executable mismatch')
            if observed['telemetry_kw'] != 2.5 or not observed['native_updater_confirmed'] or not observed['file_backend_only'] or not observed['catalog_ready'] or not observed['lan_gate_closed']: raise ValueError('gateway data/startup health gates')
            if observed['main_install_authority'] or observed['rauc_health_grant_verified'] or observed['memory']['samples'] < 1: raise ValueError('gateway claim or memory evidence')
    elif gateway_events: raise ValueError('unexpected gateway running proof')
    return {'signed_inactive_install_verified': True, 'installed_image_boot_verified': True, 'trial_activation_verified': True,
        'lab_confirmation_verified': mode == 'confirm', 'natural_fallback_verified': mode == 'fallback', 'cold_restart_verified': True,
        'memory_mib': 256, 'ethernet_count': 2, 'mode': mode, 'boots': boots, 'trials': trials, 'selections': selections, 'install': install,
        'candidate_sha256': policy['image_sha256'], 'paired_kernel_verified': paired, 'application_files_verified': paired, 'paired_images': image_events, 'readonly_disks_unchanged': True, 'production_admission': False,
        'full_app_health_verified': False, 'gateway_running_verified': gateway_boot, 'gateway_observations': gateway_events,
        'gateway_clock_model': prepared.get('gateway_clock_model', 'wall'), 'physical_timing_verified': False,
        'powercut_verified': False, 'board_verified': False}
