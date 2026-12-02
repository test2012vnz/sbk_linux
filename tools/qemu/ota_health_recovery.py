"""Host verifier for real owner cuts, same-boot resume and bounded cold renewal."""
from pathlib import Path
from ota_uboot_lab import MACS, ENV_BYTES, TAIL_OFFSET, TAIL_SENTINEL, decode_environment, sha


def verify_recovery(prepared, policy, first, cold, mode, gateway):
    events = first['events'] + cold['events']
    select = lambda name: [row for row in events if row['event'] == name]
    boots = select('uboot_signed_install_boot'); sources = select('uboot_native_source')
    observed = select('uboot_gateway_health'); snapshots = select('uboot_scoped_record_snapshot')
    recoveries = select('uboot_health_recovery_verified'); resumes = select('uboot_health_resume')
    starts = select('uboot_health_owner_started'); retained = select('uboot_health_retention')
    pairs = select('uboot_paired_image'); installs = select('uboot_signed_install'); activated = select('uboot_installed_trial')
    assert mode == 'confirm' and gateway['version'] == 2 and prepared['health_recovery']
    slots = ['A'] + ['B'] * 5
    assert all(len(rows) == 6 for rows in (boots, sources, observed, snapshots))
    assert [row['slot'] for row in boots] == slots and len({row['boot'] for row in boots}) == 6
    assert len(installs) == len(activated) == 1 and activated[0]['phase'] == 'activated'
    assert len(starts) == len(retained) == len(pairs) == 8 and len(resumes) == len(recoveries) == 2
    assert [row['fault'] for row in recoveries] == ['after_readback', 'lost_reply']
    assert any(row['removed'] > 0 for row in retained) and all(row['after'] <= 124 for row in retained)
    assert first['selections'] + cold['selections'] == ['SBK_BOOT_SELECTION slot=A A=2 B=0', 'SBK_BOOT_SELECTION slot=B A=3 B=0'] + ['SBK_BOOT_SELECTION slot=B A=3 B=2'] * 4
    assert first['kernels'] + cold['kernels'] == ['SBK_BOOT_KERNEL slot=' + slot + ' device=' + ('1:0' if slot == 'A' else '2:0') for slot in slots]
    apps = {row['id']: row['sha256'] for row in gateway['applications']}
    identity = observed[0]['persistent_pair']; jobs = set(); operations = set()
    for index, (boot, source, obs, snap) in enumerate(zip(boots, sources, observed, snapshots, strict=True)):
        compact = boot['boot'].replace('-', '')
        assert source['boot'] == compact and source['slot'] == boot['slot'] == obs['slot'] and obs['boot'] == boot['boot']
        assert 196608 <= boot['memtotal_kib'] <= 262144 and sorted(boot['macs']) == sorted(MACS)
        assert {key: value['sha256'] for key, value in obs['processes'].items()} == apps and obs['persistent_pair'] == identity
        assert not obs['file_backend_only'] and not obs['main_install_authority'] and obs['catalog_phase'] == 'before_owner_handoff'
        assert obs['native_updater_confirmed'] and obs['rauc_health_grant_verified'] and obs['lan_gate_closed']
        native = obs['native_confirmation']; intent, receipt = snap['intent'], snap['receipt']
        assert all(intent[key] == receipt[key] for key in ('version', 'action', 'operation', 'boot', 'after', 'context'))
        assert intent['version'] == 4 and intent['boot'] == boot['boot'] and intent['action'] == 'rauc-healthy-' + boot['slot']
        assert receipt['effect_dispatches'] == 1 and receipt['child_quiesced'] and not receipt['completion_ack_used']
        assert snap['raw_nor_sha256'] == receipt['after'] and native['operation'] == intent['operation']
        assert native['job'] not in jobs and intent['operation'] not in operations
        jobs.add(native['job']); operations.add(intent['operation'])
        matching = [row for row in starts if row['boot'] == compact]
        assert len(matching) == (2 if index < 2 else 1) and all(row['job'] == native['job'] for row in matching)
        assert matching[-1]['updater_pid'] == obs['processes']['updater']['pid']
        for pair in (row for row in pairs if row['boot'] == boot['boot']):
            assert pair['application_files'] == gateway['applications'] and pair['kernel_sha256'] == policy['kernel_sha256'] and pair['kernel_release'] == policy['kernel_release']
        if index < 2:
            recovered = recoveries[index]
            assert native['resumed'] and native['main_status']['confirm_calls'] == 0
            assert recovered['boot'] == boot['boot'] and recovered['operation'] == intent['operation'] and not recovered['physical_regrant']
            assert recovered['old_updater_pid'] != recovered['new_updater_pid'] == obs['processes']['updater']['pid']
            assert recovered['before_resume_nor_sha256'] == receipt['after']
            assert receipt['reconciled'] is (index == 0) and receipt['observed_exit'] == (None if index == 0 else 0)
        else:
            assert not native['resumed'] and native['main_status']['confirm_calls'] == 1 and receipt['observed_exit'] == 0
    install = installs[0]
    assert install['candidate_sha256'] == policy['image_sha256'] and install['boot'] == boots[0]['boot']
    assert not install['production_admission'] and not install['boot_activation']
    assert all(install[key] for key in ('wrong_ca_denied', 'tamper_denied', 'inactive_written', 'readback_verified', 'child_quiesced'))
    for disk in prepared['disks']:
        actual = sha(Path(disk['file']))
        if disk['name'] == 'B': assert actual == policy['image_sha256']
        elif disk.get('readonly', True): assert actual == disk['initial_sha256']
    with Path(prepared['envstore']).open('rb') as stream:
        state = decode_environment(stream.read(ENV_BYTES)); stream.seek(TAIL_OFFSET)
        assert stream.read(len(TAIL_SENTINEL)) == TAIL_SENTINEL
    assert state['BOOT_ORDER'] == 'B A' and state['BOOT_A_LEFT'] == state['BOOT_B_LEFT'] == '3'
    assert state['SBK_HEALTH_OP'] == snapshots[-1]['intent']['operation'] and state['SBK_HEALTH_BOOT'] == boots[-1]['boot']
    return {'native_owner_recovery_verified': True, 'same_boot_owner_crash_verified': True, 'lost_reply_resume_verified': True,
        'four_cold_boots_verified': True, 'retention_exercised': True, 'memory_mib': 256, 'ethernet_count': 2,
        'mode': 'recovery', 'boots': boots, 'gateway_observations': observed, 'recoveries': recoveries,
        'record_snapshots': snapshots, 'retention': retained, 'install': install, 'candidate_sha256': policy['image_sha256'],
        'native_starts': starts, 'resumes': resumes, 'paired_images': pairs, 'gateway_clock_model': prepared.get('gateway_clock_model'),
        'production_admission': False, 'physical_timing_verified': False, 'powercut_verified': False, 'board_verified': False}
