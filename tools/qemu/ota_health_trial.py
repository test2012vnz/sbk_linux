"""Independent verifier for actual main channel -> native Root -> RAUC boots."""
from pathlib import Path
import re
from ota_uboot_lab import MACS, ENV_BYTES, TAIL_OFFSET, TAIL_SENTINEL, decode_environment, sha


def verify_native_health_trial(prepared, policy, first, cold, mode, gateway, *, negative_fault='runtime_sigstop'):
    events = first['events'] + cold['events']
    select = lambda name: [row for row in events if row['event'] == name]
    boots, sources = select('uboot_signed_install_boot'), select('uboot_native_source')
    observations, starts = select('uboot_gateway_health'), select('uboot_health_owner_started')
    effects, pairs, installs = select('uboot_scoped_confirmation'), select('uboot_paired_image'), select('uboot_signed_install')
    activation = select('uboot_installed_trial')
    slots = ['A', 'B', 'B'] if mode == 'confirm' else ['A', 'B', 'A', 'A']
    healthy = [True, True, True] if mode == 'confirm' else [True, False, True, True]
    if not gateway or gateway['version'] != 2 or len(activation) != 1 or activation[0]['phase'] != 'activated' or activation[0]['effect_dispatches'] != 1:
        raise ValueError('native owner activation source')
    if any(len(rows) != len(slots) for rows in (boots, sources, observations, starts, pairs)) or len(installs) != 1 or len(effects) != sum(healthy):
        raise ValueError('native owner boot/event cardinality')
    if [row['slot'] for row in boots] != slots or len({row['boot'] for row in boots}) != len(slots): raise ValueError('native owner slot/boot renewal')
    if len({row['job'] for row in starts}) != len(slots) or len({row['operation'] for row in effects}) != len(effects): raise ValueError('fresh confirmation job/operation per boot')
    applications = {row['id']: row['sha256'] for row in gateway['applications']}
    persistent = observations[0]['persistent_pair']
    selections = first['selections'] + cold['selections']
    if len(selections) != len(slots): raise ValueError('bootloader selection count')
    if first['kernels'] + cold['kernels'] != ['SBK_BOOT_KERNEL slot=' + slot + ' device=' + ('1:0' if slot == 'A' else '2:0') for slot in slots]: raise ValueError('slot kernel pairing')
    for boot, source, observed, start, pair, selected, good in zip(boots, sources, observations, starts, pairs, selections, healthy, strict=True):
        choice = re.fullmatch(r'SBK_BOOT_SELECTION slot=([AB]) A=(\d+) B=(\d+)', selected)
        if not choice or choice[1] != boot['slot'] or source['slot'] != boot['slot'] or source['root_serial'] != 'SBKLAB-' + boot['slot']: raise ValueError('native selected/root identity')
        if {r['bootname']: r['remaining'] for r in source['attempts']} != {'A': int(choice[2]), 'B': int(choice[3])}: raise ValueError('native counter observation')
        compact = boot['boot'].replace('-', '')
        if source['boot'] != compact or start['boot'] != compact or observed['boot'] != boot['boot'] or observed['slot'] != boot['slot']: raise ValueError('native boot correlation')
        if not 196608 <= boot['memtotal_kib'] <= 262144 or sorted(boot['macs']) != sorted(MACS): raise ValueError('native RAM/NIC target')
        if observed['persistent_pair'] != persistent or {name: row['sha256'] for name, row in observed['processes'].items()} != applications: raise ValueError('native owner actual processes/persistent pair')
        if observed['processes']['updater']['pid'] != start['updater_pid'] or observed['file_backend_only'] or observed['main_install_authority'] or not observed['catalog_ready'] or observed['catalog_phase'] != 'before_owner_handoff' or not observed['lan_gate_closed']: raise ValueError('native ownership/authority')
        if observed['native_updater_confirmed'] is not good or observed['rauc_health_grant_verified'] is not good or observed['memory']['samples'] < 1: raise ValueError('native health outcome')
        if pair['boot'] != boot['boot'] or pair['slot'] != boot['slot'] or pair['application_files'] != gateway['applications'] or pair['kernel_sha256'] != policy['kernel_sha256'] or pair['kernel_release'] != policy['kernel_release']: raise ValueError('native paired image proof')
        matched = [effect for effect in effects if effect['boot'] == compact]
        if good:
            if len(matched) != 1: raise ValueError('one native effect per healthy boot')
            effect = matched[0]
            if effect['job'] != start['job'] or effect['updater_pid'] != start['updater_pid'] or effect['journal_version'] != 4 or effect['effect_dispatches'] != 1 or effect['production_admission'] is not False or not 0 < effect['deadline_ms'] - effect['issued_ms'] <= 500: raise ValueError('native effect original scope')
            if effect['slot'] != boot['slot'] or effect['order'] != 'B A' or effect['a_left' if boot['slot'] == 'A' else 'b_left'] != '3': raise ValueError('healthy counter reset/order')
        elif matched or observed['native_confirmation']['service_fault'] != negative_fault: raise ValueError('real unconfirmed boot was confirmed or fault mismatch')
    installed = installs[0]
    if installed['version'] != (1 if policy['version'] == 1 else 2) or installed['image_bytes'] != policy['image_bytes']: raise ValueError('native install receipt version/layout')
    if installed['candidate_sha256'] != policy['image_sha256'] or installed['boot'] != boots[0]['boot'] or installed['production_admission'] or installed['boot_activation']: raise ValueError('native install identity')
    if any(not installed[field] for field in ('wrong_ca_denied', 'tamper_denied', 'inactive_written', 'readback_verified', 'child_quiesced')): raise ValueError('native signed install gates')
    for disk in prepared['disks']:
        actual = sha(Path(disk['file']))
        if disk['name'] == 'B':
            if actual != policy['image_sha256'] or actual == disk['initial_sha256']: raise ValueError('native installed B image')
        elif disk.get('readonly', True) and actual != disk['initial_sha256']: raise ValueError('native readonly image changed')
    with Path(prepared['envstore']).open('rb') as stream:
        state = decode_environment(stream.read(ENV_BYTES)); stream.seek(TAIL_OFFSET)
        if stream.read(len(TAIL_SENTINEL)) != TAIL_SENTINEL: raise ValueError('native NOR tail lost')
    last = effects[-1]
    if state['BOOT_ORDER'] != 'B A' or state['BOOT_A_LEFT'] != '3' or state['BOOT_B_LEFT'] != ('3' if mode == 'confirm' else '0') or state.get('SBK_HEALTH_OP') != last['operation'] or state.get('SBK_HEALTH_BOOT') != boots[-1]['boot'] or 'SBK_CONFIRM_OP' in state: raise ValueError('native fresh final confirmation state')
    return {'signed_inactive_install_verified': True, 'installed_image_boot_verified': True, 'trial_activation_verified': True,
        'lab_confirmation_verified': True, 'natural_fallback_verified': mode == 'fallback', 'cold_restart_verified': True,
        'native_main_rauc_health_verified': True, 'fresh_healthy_boot_confirmation_verified': True,
        'memory_mib': 256, 'ethernet_count': 2, 'mode': mode, 'boots': boots, 'trials': activation,
        'selections': selections, 'install': installed, 'candidate_sha256': policy['image_sha256'],
        'paired_kernel_verified': True, 'application_files_verified': True, 'paired_images': pairs,
        'readonly_disks_unchanged': True, 'production_admission': False, 'full_app_health_verified': True,
        'gateway_running_verified': True, 'gateway_observations': observations, 'native_confirmations': effects,
        'gateway_clock_model': prepared.get('gateway_clock_model', 'wall'), 'physical_timing_verified': False,
        'powercut_verified': False, 'board_verified': False}
