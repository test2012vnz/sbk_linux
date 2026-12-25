#!/usr/bin/env python3
"""Fork one stopped signed B1 trial for a single optional dependency outage."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil

from ota_uboot_lab import REPO, sha


def load_runner(name):
    path = REPO/'tools/qemu'/name
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run(parent, output, dependency):
    if (Path('/var/tmp') not in parent.parents or parent.resolve()!=parent or
            output.parent!=parent.parent or output.resolve()!=output or output.exists()):
        raise ValueError('T08 requires a stopped private B1 parent and a fresh sibling fork')
    cow = load_runner('run-rl09-cow-lab.py')
    check = load_runner('verify-rl10-cp2.py')
    clone = load_runner('prepare-rl10-cp2.py')
    settings = check.load(parent/'settings.json')
    startup = check.load(parent/'startup-report.json')
    installed = check.load(parent/'install-report.json')
    prepared = check.load(parent/'inputs.json')
    if ('rl10_t08_ipsec' not in settings or startup['signed_manager_bootstrap_verified'] is not True or
            installed['signed_install_tested'] is not True or installed['activation_tested'] is not True or
            installed['execution_actor_package'] is not None or installed['job']!='b'*32 or
            any((parent/name).exists() for name in ('cold-command.json','cold-serial.log','target-health-report.json'))):
        raise ValueError('T08 parent must be the same signed B1 activation before boot')
    profile_file = '/lab/tests/fixtures/config/site/rl10-t08-polling.json'
    profile = check.digest(check.debugfs(parent/'active-A.ext4', profile_file))
    if (profile!=check.digest(check.debugfs(parent/'active-B.ext4', profile_file)) or
            any(boot.get('rl10_polling_profile_sha256')!=profile for boot in startup['boots'])):
        raise ValueError('signed polling profile must be provisioned on A and present in B')
    paths = [Path(prepared['envstore'])]+[Path(row['file']) for row in prepared['disks']]
    names = ('settings.json','startup-report.json','install-report.json','signed.json','cohort-lineage.json')
    paths += [parent/name for name in names]
    if any(path.parent!=parent or path.is_symlink() or not path.is_file() for path in paths):
        raise ValueError('T08 parent contains a noncanonical input file')
    anchors = {path.name:sha(path) for path in paths}
    payload = parent/'payload-stage'
    if payload.is_symlink() or any(path.is_symlink() for path in payload.rglob('*')):
        raise ValueError('T08 requires a regular payload tree')
    output.mkdir(mode=0o700)
    try:
        for path in paths:
            clone.copy(path, output/path.name, anchors[path.name])
        shutil.copytree(payload, output/'payload-stage')
        prepared['envstore'] = str(output/Path(prepared['envstore']).name)
        for row in prepared['disks']:
            name = Path(row['file']).name
            row.update(file=str(output/name), initial_sha256=anchors[name])
        cow.write(output/'inputs.json', prepared, 0o600)
        cow.write(output/'t08-parent.json', {'sha256':anchors, 'polling_profile_sha256':profile,
            'install_boot':installed['boot']['boot'], 'dependency':dependency}, 0o600)
        cow.target_health_probe(output, dependency=dependency)
        report = check.load(output/'target-health-report.json')
        offline = check.audit_health(output, 'B', report, installed['images_sha256'], parent/'envstore.img')
        if report['dependency_outage']['outage']['polling_profile_sha256']!=profile:
            raise ValueError('booted profile differs from the signed parent')
        result = {'dependency':report['dependency_outage'], 'offline':offline, 'polling_profile_sha256':profile}
    finally:
        if anchors!={path.name:sha(path) for path in paths}:
            raise ValueError('T08 changed the closed B1 parent')
    cow.write(output/'t08-result.json', result, 0o600)
    print(json.dumps(result), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dependency', choices=('modbus','vpn'))
    parser.add_argument('--parent', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    os.umask(0o077)
    run(args.parent, args.output, args.dependency)
