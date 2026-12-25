#!/usr/bin/env python3
"""Read back the CP2 trial/fallback receipts and signed images after QEMU stops."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile

from ota_uboot_lab import ENV_BYTES, MIB, decode_environment, sha

SECTOR = 256 * 1024
JOB = 'b' * 32


def require(condition, message):
    if not condition:
        raise ValueError(message)


def load(path):
    require(not path.is_symlink() and path.is_file() and path.stat().st_size <= 4 * MIB, 'bounded report required')
    return json.loads(path.read_text())


def digest(data):
    return hashlib.sha256(data).hexdigest()


def debugfs(path, name):
    return subprocess.check_output(['debugfs', '-R', 'cat ' + name, path], stderr=subprocess.DEVNULL, timeout=20)


def frame(raw, magic):
    require(len(raw) >= 80 and raw[:8] == magic, 'missing durable health frame')
    size = struct.unpack('<Q', raw[8:16])[0]
    body = raw[80:80 + size]
    require(0 < size <= len(raw) - 80 and not any(raw[80 + size:]) and digest(body).encode() == raw[16:80],
            'invalid durable health frame')
    return json.loads(body), digest(body)


def read_records(shadow):
    directory = '/cow/health-windows/job-b/'
    head, _ = frame(debugfs(shadow, directory + 'head.bin'), b'SBKHWHD1')
    bank, bank_sha = frame(debugfs(shadow, directory + ('bank-a.bin', 'bank-b.bin')[head['bank']]), b'SBKHWN01')
    require(head['sha256'] == bank_sha and head['revision'] == bank['revision'], 'selected health chain mismatch')
    records = dict(bank['records'])
    if bank['checkpoint']:
        records.update(json.loads(bank['checkpoint'])['witnesses'])
    return head, records


def replay_readonly(source, callback):
    before = sha(source)
    with tempfile.TemporaryDirectory(prefix='rl10-offline-', dir=source.parent.parent) as temp:
        shadow = Path(temp)/'state.ext4'
        subprocess.run(['cp', '--reflink=auto', '--sparse=always', '--', source, shadow], check=True)
        subprocess.run(['e2fsck', '-p', '-E', 'journal_only', shadow], check=True, capture_output=True, timeout=60)
        result = callback(shadow)
    require(sha(source) == before, 'audit mutated live guest image')
    return before, result


def audit_indeterminate(root, route):
    require(root.resolve() == root and route in ('https', 'https-retry', 'https-control', 'web'),
            'canonical CP2 trial route required')
    branch = root/route
    status = route + ('.exit' if route == 'https-control' else '-trial.exit')
    require((root/status).read_text().strip() not in ('', '0')
            and not (branch/'target-health-report.json').exists(), 'failed terminal trial required')
    fault = {'wan_cut_requested':False} if route == 'https-control' else load(branch/'cold-rl10-wan.json')
    with (branch/'envstore.img').open('rb') as handle:
        sector = handle.read(SECTOR)
    environment = decode_environment(sector[:ENV_BYTES])
    operation = environment.get('SBK_HEALTH_OP', '').replace('-', '')
    boot = environment.get('SBK_HEALTH_BOOT', '').replace('-', '')

    def summarize(shadow):
        head, records = read_records(shadow)
        plan = json.loads(records.get(f'health-plan-{operation}.json', '{}'))
        return {'revision':head['revision'], 'plan_present':bool(plan),
                'intent_present':f'healthy-{operation}-intent.json' in records,
                'receipt_present':f'healthy-{operation}-receipt.json' in records,
                'last_good_present':any(name.startswith('last-good-') and json.loads(raw).get('operation') == operation
                                        for name, raw in records.items()),
                'nor_matches_plan_effect':plan.get('expected_last_good', {}).get('nor', {}).get('sector_sha256') == digest(sector)}

    state, observed = replay_readonly(branch/'state.ext4', summarize)
    signed = load(branch/'signed.json')
    slots = {slot:sha(branch/f'active-{slot}.ext4') == signed[release]['image_sha256']
             for slot, release in (('A','A0'), ('B','B1'))}
    return {'route':route, 'wan':fault, 'boot':boot, 'health_operation':operation,
            'boot_order':environment['BOOT_ORDER'], 'tries_b':environment['BOOT_B_LEFT'], 'signed_slots_preserved':slots,
            'state_sha256':state, 'journal':observed, 'reported_confirmed':False}


def audit_health(root, slot, report, expected_images, reference_nor):
    actual_images = {name:sha(root/f'active-{name}.ext4') for name in ('A', 'B')}
    require(actual_images == expected_images, 'A/B raw image mismatch')
    nor = root/'envstore.img'
    with nor.open('rb') as handle:
        sector = handle.read(SECTOR)
        handle.seek(ENV_BYTES)
        tail = hashlib.file_digest(handle, 'sha256').hexdigest()
    with reference_nor.open('rb') as handle:
        handle.seek(ENV_BYTES)
        require(tail == hashlib.file_digest(handle, 'sha256').hexdigest(), 'protected NOR tail changed')
    require(len(sector) == SECTOR, 'full NOR sector required')
    environment = decode_environment(sector[:ENV_BYTES])
    health = report['health']
    boot = health['boot'].replace('-', '')
    operation = health['operation']
    require(environment['SBK_HEALTH_OP'] == operation and environment['SBK_HEALTH_BOOT'].replace('-', '') == boot
            and environment['BOOT_ORDER'].split()[0] == slot, 'NOR does not match the actual health outcome')
    def require_receipt(shadow):
        _, records = read_records(shadow)
        plan = json.loads(records[f'health-plan-{operation}.json'])
        intent_raw = records[f'healthy-{operation}-intent.json']
        receipt_raw = records[f'healthy-{operation}-receipt.json']
        intent = json.loads(intent_raw)
        receipt = json.loads(receipt_raw)
        goods = [value for name, raw in records.items() if name.startswith('last-good-')
                 and (value := json.loads(raw)).get('operation') == operation]
        require(len(goods) == 1 and goods[0] == plan['expected_last_good'], 'exact last-good missing')
        require(receipt['operation'] == intent['operation'] == operation
                and receipt['boot'].replace('-', '') == intent['boot'].replace('-', '') == boot
                and receipt['action'] == intent['action'] == 'rauc-healthy-' + slot
                and receipt['after'] == intent['after'] == goods[0]['nor']['sector_sha256'] == digest(sector)
                and intent['before'] == plan['before']['sector_sha256'] != digest(sector)
                and goods[0]['generation'] == 1 and receipt['context'] == intent['context']
                and receipt['child_quiesced'] is True and receipt['effect_dispatches'] == 1
                and (receipt['reconciled'] is True or receipt['observed_exit'] == 0)
                and goods[0]['health_intent_sha256'] == digest(intent_raw.encode())
                and goods[0]['health_receipt_sha256'] == digest(receipt_raw.encode()), 'exact NOR-bound receipt differs')
    before, _ = replay_readonly(root/'state.ext4', require_receipt)
    return {'slot':slot, 'boot':boot, 'operation':operation, 'sector_sha256':digest(sector),
            'nor_tail_unchanged':True, 'raw_slots':actual_images, 'exact_receipt_and_last_good':True,
            'state_sha256':before, 'effect_dispatches':1}


def check_fault(path, mode, slot, result):
    fault = load(path)
    cut = fault['cut']
    require(fault['mode'] == mode and fault['link_restored'] is False and cut['up'] is False
            and cut['device'] == 'rl10-wan' and cut['reply'] == {} and fault['terminal']['event'] == result,
            'missing WAN fault or terminal evidence')
    if mode == 'install':
        require(fault['anchor']['job'] == fault['terminal']['job'] == JOB
                and fault['anchor']['writes_before_install'] < cut['writes_at_cut'] < fault['terminal']['writes_at_completion'],
                'WAN was not cut while the inactive slot was being written')
    else:
        require(fault['anchor']['slot'] == slot and fault['terminal']['boot'].replace('-', '') ==
                fault['anchor']['boot'].replace('-', ''), 'WAN cut and outcome do not bind the same boot')
    return fault


def verify(root, *, web_only=False, https_retry=False):
    require(root.resolve() == root and Path('/var/tmp') in root.parents, 'canonical VM lab root required')
    stage = load(root/'staged/stage-report.json')
    result = {}
    branches = {'web':root/'web'}
    if not web_only:
        branches['https'] = root/('https-retry' if https_retry else 'https')
    for route, branch in branches.items():
        signed = load(branch/'signed.json')
        rows = {'A':signed['A0']['image_sha256'], 'B':signed['B1']['image_sha256']}
        expected = stage[route]['identity']
        handoff = load(branch/'rl10-staging-handoff.json')
        require(handoff == {'transport':route, 'identity':expected, 'pinned_staged_bytes':True}
                and expected['sha256'] == signed['B1']['bundle_sha256']
                and sha(root/'staged'/route/'ready/artifact.raucb') == expected['sha256']
                and digest(debugfs(branch/'payload.ext4', '/job-1/valid.raucb')) == expected['sha256'],
                'published transport bytes did not reach the signed install payload')
        install = load(branch/'install-report.json')
        target = load(branch/'target-health-report.json')
        require(install['job'] == JOB and install['signed_install_tested'] is True and install['activation_tested'] is True
                and target['health_confirmation_tested'] is True and target['health']['updater_receipt']['reason'] == 12
                and target['source_release']['root_result']['state'] == 'observed'
                and target['pre_ota_service_readback']['credentials_preserved'] is True, 'signed install or health did not finish')
        cut_install = check_fault(branch/'install-rl10-wan.json', 'install', 'A', 'config_cow_phase_completed')
        cut_trial = check_fault(branch/'cold-rl10-wan.json', 'trial', 'B', 'rl09_cow_target_healthy')
        result[route] = {'bundle':expected, 'install':cut_install, 'trial':cut_trial,
                         'confirmed':audit_health(branch, 'B', target, rows, root/'seed/envstore.img')}
    fallback = root/'web-fallback'
    report = load(fallback/'fallback-report.json')
    require(report['three_failed_startups_tested'] is True and report['source_fallback_health_tested'] is True
            and report['counter_rearmed'] is False and report['pre_ota_persistent_stores_preservation_tested'] is True
            and report['credentials']['unchanged'] is True, 'expected local failure and natural fallback')
    failures = [check_fault(fallback/f'cold-{i}-rl10-wan.json', 'fallback', 'B', 'rl09_cow_fault_boot') for i in range(2,5)]
    source = check_fault(fallback/'cold-5-rl10-wan.json', 'fallback', 'A', 'rl09_cow_fallback_healthy')
    result['rollback'] = {'failed_boots':failures, 'source_boot':source,
                          'verified':audit_health(fallback, 'A', report, result['web']['confirmed']['raw_slots'],
                                                  root/'web-cold/envstore.img')}
    for branch in branches.values():
        parent = load(branch/'rl10-snapshot-parent.json')
        require(all(sha(root/'seed'/name) == value for name, value in parent['sha256'].items()),
                'shared stopped startup snapshot was modified')
    return result


def verify_control(root):
    control = root/'https-control'
    parent = load(control/'rl10-activation-parent.json')
    comparison = load(root/'https-retry/rl10-activation-parent.json')
    require(parent == comparison and parent['counter_rearmed'] is False, 'control and challenged trial use different preimages')
    command = load(control/'cold-command.json')
    require('-qmp' not in command and not (control/'cold-rl10-wan.json').exists(), 'control requested a WAN fault')
    if (root/'https-control.exit').read_text().strip() != '0':
        outcome = audit_indeterminate(root, 'https-control')
    else:
        signed = load(control/'signed.json')
        images = {'A':signed['A0']['image_sha256'], 'B':signed['B1']['image_sha256']}
        target = load(control/'target-health-report.json')
        require(target['health_confirmation_tested'] is True and target['health']['updater_receipt']['reason'] == 12,
                'control did not receive verified health')
        outcome = audit_health(control, 'B', target, images, root/'seed/envstore.img')
        outcome['reported_confirmed'] = True
    return {'same_activation_parent':True, 'wan_cut_requested':False, 'outcome':outcome}


if __name__ == '__main__':
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--indeterminate', choices=('https','https-retry','web'))
    mode.add_argument('--web-only', action='store_true')
    mode.add_argument('--https-retry', action='store_true')
    mode.add_argument('--control', action='store_true')
    args = parser.parse_args()
    result = (audit_indeterminate(args.root, args.indeterminate) if args.indeterminate else
              verify_control(args.root) if args.control else
              verify(args.root, web_only=args.web_only, https_retry=args.https_retry))
    print(json.dumps(result, sort_keys=True, indent=2), flush=True)
