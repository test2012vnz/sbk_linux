#!/usr/bin/env python3
"""Boot an isolated U-Boot/Linux slot trial and fallback at 256MiB/two NICs."""
import argparse
import json
import os
from pathlib import Path
from ota_uboot_lab import REPO, prepare, exercise, sha, verify_environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--uboot-json', required=True, type=Path)
    parser.add_argument('--packages', type=Path, default=REPO / 'build/qemu-arm64')
    parser.add_argument('--host-debs', type=Path, default=REPO / 'build/vp01-qemu/debs')
    parser.add_argument('--kernel-release', default='6.8.0-151-generic')
    parser.add_argument('--mtd-modules-extra', type=Path, help='Enable Linux MTD readback with the locked kernel package')
    parser.add_argument('--boot-source-probe', type=Path)
    parser.add_argument('--probe-sysroot', type=Path)
    parser.add_argument('--env-tools-json', type=Path, help='LAB marker write only, no boot control or install grant')
    parser.add_argument('--rauc-target-json', type=Path)
    parser.add_argument('--boot-handler', type=Path)
    parser.add_argument('--rauc-launcher', type=Path)
    parser.add_argument('--rauc-keyring', type=Path, help='Public LAB CA only')
    parser.add_argument('--guarded-env-json', type=Path)
    parser.add_argument('--boot-effect-lab', type=Path)
    parser.add_argument('--rauc-effect-lab', type=Path)
    parser.add_argument('--rauc-boot-client', type=Path)
    parser.add_argument('--rauc-guard-launcher', type=Path)
    args = parser.parse_args(); os.umask(0o077)
    if (args.boot_source_probe is None) != (args.probe_sysroot is None) or (args.boot_source_probe is not None and args.mtd_modules_extra is None):
        parser.error('--boot-source-probe requires --probe-sysroot and --mtd-modules-extra')
    if args.env_tools_json is not None and args.boot_source_probe is None: parser.error('--env-tools-json requires --boot-source-probe')
    if (args.guarded_env_json is None) != (args.boot_effect_lab is None) or (args.guarded_env_json is not None and args.env_tools_json is None):
        parser.error('guarded env requires coordinator and envtools/native probe')
    effect_args = (args.rauc_effect_lab, args.rauc_boot_client, args.rauc_guard_launcher)
    if any(value is not None for value in effect_args) and (not all(value is not None for value in effect_args) or args.guarded_env_json is None or args.rauc_target_json is None):
        parser.error('RAUC effect requires all helpers, guarded env and RAUC target')
    rauc_arguments = (args.rauc_target_json, args.boot_handler, args.rauc_launcher, args.rauc_keyring)
    if any(value is not None for value in rauc_arguments) and (not all(value is not None for value in rauc_arguments) or args.boot_source_probe is None):
        parser.error('RAUC LAB requires target/handler/launcher/public CA and native probe')
    prepared = prepare(args.output, args.uboot_json, args.packages, args.host_debs, args.kernel_release, args.mtd_modules_extra, args.boot_source_probe, args.probe_sysroot, args.env_tools_json,
        args.rauc_target_json, args.boot_handler, args.rauc_launcher, args.rauc_keyring, args.guarded_env_json, args.boot_effect_lab,
        args.rauc_effect_lab, args.rauc_boot_client, args.rauc_guard_launcher)
    output = args.output.resolve()
    public = {key: value for key, value in prepared.items() if key != 'environment'}
    (output / 'inputs.json').write_text(json.dumps(public, indent=2) + '\n')
    first = exercise(output, prepared, True)
    marker = first[0]['env_tools']['marker'] if args.env_tools_json is not None else None
    guard = first[0]['nor_guard'] if prepared['guard'] is not None else None
    trial_state = verify_environment(Path(prepared['envstore']), 2, marker, guard)
    state_after_trial = sha(prepared['envstore'])
    second = exercise(output, prepared, False)
    restart_state = verify_environment(Path(prepared['envstore']), 1, marker, guard)
    all_reports = first + second
    if len({row['boot'] for row in all_reports}) != 3: raise ValueError('boot identity not renewed')
    if marker is not None and any(row['env_tools']['marker'] != marker for row in all_reports): raise ValueError('LAB marker not retained across boots')
    if guard is not None and any(row['nor_guard']['operation'] != guard['operation'] or row['nor_guard']['origin_boot'] != guard['origin_boot'] for row in all_reports):
        raise ValueError('NOR guarded receipt not retained across boots')
    if args.rauc_effect_lab is not None:
        effect = first[0]['rauc_guard']
        if any(row['rauc_guard']['operation'] != effect['operation'] or row['rauc_guard']['origin_boot'] != effect['origin_boot'] for row in all_reports): raise ValueError('RAUC operation receipt lost across boots')
    for disk in prepared['disks']:
        if disk.get('readonly', True) and sha(disk['file']) != disk['initial_sha256']: raise ValueError('readonly disk changed')
    report = {'firmware_boot_verified': True, 'actual_kernel_slots_verified': True, 'trial_fallback_verified': guard is None,
        'guarded_order_transition_verified': guard is not None, 'guarded_nor_primitive_verified': guard is not None,
        'environment_restart_persistence_verified': True, 'memory_mib': 256, 'ethernet_count': 2, 'boots': all_reports,
        'trial_environment': trial_state, 'restart_environment': restart_state,
        'linux_environment_marker_verified': marker is not None, 'effect_grant_verified': False,
        'rauc_readonly_service_verified': prepared['rauc'] is not None,
        'rauc_guarded_mark_verified': args.rauc_effect_lab is not None, 'owner_crash_recovery_primitive_verified': guard is not None,
        'env_after_trial_sha256': state_after_trial, 'env_after_restart_sha256': sha(prepared['envstore']),
        'signed_install_verified': False, 'health_confirmation_verified': False, 'power_cut_verified': False,
        'install_authority': False, 'board_verified': False}
    (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report))


if __name__ == '__main__': main()
