#!/usr/bin/env python3
"""Verify signed MODEL bundles against actual LAB files; never install or boot."""
import argparse
import copy
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import subprocess

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def check(args):
    os.umask(0o077)
    output = args.output.resolve()
    if Path('/var/tmp') not in output.parents:
        raise ValueError('new isolated /var/tmp output required')
    output.mkdir(mode=0o700)
    reader = json.loads(args.reader_json.read_text())
    lock = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    tool = json.loads(Path(reader['tool_json']).read_text())
    if reader['source'] != lock or tool['source'] != lock:
        raise ValueError('reader/tool source pin mismatch')
    if sha(reader['reader']) != reader['reader_sha256'] or sha(tool['tool']) != tool['tool_sha256']:
        raise ValueError('reader/tool binary pin mismatch')
    environment = dict(os.environ)
    environment.update(tool['environment'])
    environment['LC_ALL'] = 'C'

    def run(name, argv, env=environment, expected=0):
        with (output / (name + '.stdout')).open('xb') as stdout, (output / (name + '.stderr')).open('xb') as stderr:
            result = subprocess.run([str(item) for item in argv], stdout=stdout, stderr=stderr, env=env, timeout=30)
        for suffix in ('.stdout', '.stderr'):
            if (output / (name + suffix)).stat().st_size > 128 * 1024:
                raise ValueError('bounded LAB command output exceeded')
        if result.returncode != expected:
            raise ValueError(f'{name} exit {result.returncode}, expected {expected}; inspect LAB logs')
        return (output / (name + '.stdout')).read_bytes()

    # Ephemeral LAB-only keys remain outside the source tree. Never release keys.
    for name in ('trusted', 'untrusted'):
        run('ca-' + name, ['openssl', 'req', '-new', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2',
            '-keyout', output / (name + '.key'), '-out', output / (name + '.pem'), '-subj', '/CN=sbk-edge-LAB-' + name,
            '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign'])
    run('signer-key', ['openssl', 'req', '-new', '-newkey', 'rsa:2048', '-nodes', '-keyout', output / 'signer.key',
        '-out', output / 'signer.csr', '-subj', '/CN=sbk-edge-LAB-installed-pair'])
    (output / 'signer.ext').write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n')
    run('signer-cert', ['openssl', 'x509', '-req', '-in', output / 'signer.csr', '-CA', output / 'trusted.pem',
        '-CAkey', output / 'trusted.key', '-CAcreateserial', '-days', '1', '-extfile', output / 'signer.ext', '-out', output / 'signer.pem'])
    (output / 'system.conf').write_text('[system]\ncompatible=sbk.edge.qemu.ab-model\nbootloader=noop\nbundle-formats=verity\n'
        '[keyring]\npath=' + str(output / 'trusted.pem') + '\ncheck-purpose=codesign\nuse-bundle-signing-time=false\n')
    products, bundles, payloads = {}, {}, {}
    for role in ('candidate', 'current', 'fallback'):
        content = output / (role + '-content'); content.mkdir(mode=0o700)
        product = json.loads((REPO / 'tests/fixtures/update/release-storage-v1.json').read_text())
        product['release_id'] = 'sbk-edge-linux.c4d2-' + role
        product['build_id'] = 'c4d2-model-not-an-image'
        payloads[role] = {}
        for component in product['components']:
            payload = (component['id'] + '-' + role + '\n').encode() + b'x' * 65553
            component['sha256'] = hashlib.sha256(payload).hexdigest()
            payloads[role][component['id']] = payload
        product_path = content / 'sbk-release.json'
        product_path.write_text(json.dumps(product, indent=2) + '\n')
        # MODEL payload, not a bootable rootfs or installed-image conformance test.
        (content / 'rootfs.img').write_bytes(b'MODEL-NOT-AN-IMAGE\n' + product_path.read_bytes() + random.Random(104).randbytes(64 * 1024))
        (content / 'manifest.raucm').write_text('[update]\ncompatible=sbk.edge.qemu.ab-model\nversion=0.2.0\n[bundle]\nformat=verity\n'
            '[image.rootfs]\nfilename=rootfs.img\n[meta.sbk-edge]\nrelease-manifest-sha256=' + sha(product_path) + '\n')
        bundle = output / (role + '.raucb')
        run(role + '-bundle', [tool['tool'], '--conf=' + str(output / 'system.conf'), 'bundle', '--cert=' + str(output / 'signer.pem'),
            '--key=' + str(output / 'signer.key'), '--mksquashfs-args=-processors 2', content, bundle])
        products[role], bundles[role] = product, bundle

    def file(path):
        return {'path': str(path), 'sha256': sha(path)}

    base = {'reader': file(Path(reader['reader'])), 'sandbox': file(args.sandbox), 'unsquashfs': file(Path('/usr/bin/unsquashfs')),
            'keyring': file(output / 'trusted.pem'), 'library_directory': reader['environment']['LD_LIBRARY_PATH']}
    formats = [{'id': name, 'version': version} for name, version in [('sbk.config.generation', 2), ('sbk.config.store', 3),
        ('sbk.config.binding', 1), ('sbk.config.operations', 2), ('sbk.config.reset-protocol', 1), ('sbk.config.reset', 1)]]
    owner = lambda name, component, schema, values: {'owner': name, 'component': component, 'schema_id': schema, 'schema': 1, 'formats': values}
    base['fixture_requirements'] = {'owners': [
        owner('manager.site', 'manager', 'sbk.edge.site', formats + [{'id': 'sbk.config.site', 'version': 1}, {'id': 'sbk.config.network', 'version': 1}]),
        owner('manager.polling', 'manager', 'sbk.edge.polling', formats + [{'id': 'sbk.polling', 'version': 1}]),
        owner('manager.time-policy', 'manager', 'sbk.config.time', formats + [{'id': 'sbk.config.time', 'version': 1}]),
        owner('connector.archive', 'connector', 'sbk.edge.iec104-archive', [{'id': 'sbk.edge.iec104-archive', 'version': 1}, {'id': 'sbk.edge.iec104-lineage', 'version': 1}]),
        owner('update.state', 'update-agent', 'sbk.edge.update-state', [{'id': name, 'version': 1} for name in
            ('sbk.edge.ota-trial', 'sbk.edge.file-backend', 'sbk.edge.file-backend-admission', 'sbk.edge.staged-artifact')])],
        'startup': [{'component': component, 'schema_id': schema, 'version': version} for component, schema, version in [
            ('manager', 'sbk.manager.run-config', 2), ('runtime', 'sbk.runtime.run-config', 1), ('connector', 'sbk.connector.run-config', 1),
            ('update-agent', 'sbk.update-platform', 1), ('update-agent', 'sbk.update.catalog-config', 1), ('update-agent', 'sbk.edge.file-backend-admission', 1), ('update-agent', 'sbk.edge.installed-trust', 1)]]}
    cases = [('valid-signed-pair', None, None, 1), ('current-tampered', 'pair', 10, None), ('fallback-tampered', 'pair', 10, None),
        ('fallback-missing', 'pair', 2, None), ('wrong-role', 'pair', 7, None), ('same-slot', 'pair', 14, None),
        ('wrong-manifest-binding', 'pair', 7, None), ('wrong-bundle-binding', 'pair', 8, None),
        ('root-symlink', 'pair', 2, None), ('partial-owner-requirements', None, None, 0),
        ('unsupported-stored-format', None, None, 2), ('untrusted-ca', 'signature', 7, None)]
    results = []
    for number, (name, phase, error, decision) in enumerate(cases, 1):
        lab = output / name; lab.mkdir(mode=0o700)
        config = copy.deepcopy(base); config['lab_root'] = str(lab)
        for index, role in enumerate(('candidate', 'current', 'fallback')):
            (lab / ('stage-' + role)).mkdir(mode=0o700)
            config[role] = {'bundle': str(bundles[role]), 'expected': {'job': f'{number * 3 + index:032x}',
                'sha256': sha(bundles[role]), 'bytes': bundles[role].stat().st_size}}
        shutil.copyfile(REPO / 'tests/fixtures/update/platform-deployment-v1.json', lab / 'platform.json')
        records = {}
        for role, slot in [('current', 'rootfs-a'), ('fallback', 'rootfs-b')]:
            tree = lab / role; tree.mkdir(mode=0o700); (tree / 'bin').mkdir(mode=0o700)
            mappings = []
            for component, payload in payloads[role].items():
                (tree / 'bin' / component).write_bytes(payload); mappings.append({'id': component, 'path': 'bin/' + component})
            records[role] = {'format': 'sbk.edge.installed-release', 'format_version': 1, 'revision': '1', 'role': role, 'slot': slot,
                'release_id': products[role]['release_id'], 'manifest_sha256': sha(output / (role + '-content/sbk-release.json')),
                'bundle_sha256': sha(bundles[role]), 'components': mappings}
        first = next(iter(payloads['current']))
        if name == 'current-tampered': (lab / 'current/bin' / first).write_bytes(b'changed')
        if name == 'fallback-tampered': (lab / 'fallback/bin' / first).write_bytes(b'changed')
        if name == 'fallback-missing': (lab / 'fallback/bin' / first).unlink()
        if name == 'wrong-role': records['fallback']['role'] = 'current'
        if name == 'same-slot': records['fallback']['slot'] = 'rootfs-a'
        if name == 'wrong-manifest-binding': records['fallback']['manifest_sha256'] = records['current']['manifest_sha256']
        if name == 'wrong-bundle-binding': records['fallback']['bundle_sha256'] = records['current']['bundle_sha256']
        if name == 'partial-owner-requirements': config['fixture_requirements']['owners'].pop()
        if name == 'unsupported-stored-format': config['fixture_requirements']['owners'][0]['formats'][0]['version'] = 99
        if name == 'untrusted-ca': config['keyring'] = file(output / 'untrusted.pem')
        for role, record in records.items(): (lab / role / 'record.json').write_text(json.dumps(record))
        if name == 'root-symlink':
            (lab / 'fallback').rename(lab / 'original-fallback'); (lab / 'fallback').symlink_to(lab / 'original-fallback', target_is_directory=True)
        request = lab / 'request.json'; request.write_text(json.dumps(config))
        raw = run(name, [args.probe, request], env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}, expected=4 if phase else 0)
        result = json.loads(raw)
        assert result['install_authority'] is False and result['target_assessment'] == 'unknown' and result['requirements_fixture'] is True, result
        if phase:
            assert result['phase'] == phase and result['error'] == error, (name, result)
        else:
            assert result['pair_verified'] and result['signature_verified'] and result['live'] and result['storage_decision'] == decision, (name, result)
            assert result['current_release'] != result['fallback_release'], result
        results.append({'case': name, 'passed': True, 'native': result})
    report = {'passed': len(results), 'cases': results, 'probe_sha256': sha(args.probe), 'reader_sha256': reader['reader_sha256'],
        'tool_sha256': tool['tool_sha256'], 'sandbox_sha256': sha(args.sandbox), 'bundles': {role: sha(path) for role, path in bundles.items()},
        'limits': ['Actual cryptographic bundle verification and matching installed-tree bytes; MODEL is not a bootable image.',
                   'Storage/startup requirements are synthetic fixtures, not actual owner catalog or persisted-startup proof.',
                   'No actual running PIDs/rootfs/verity/slot/boot/A-B/install/HIL evidence.']}
    (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({'passed': len(results), 'report': str(output / 'report.json')}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('reader-json', 'probe', 'sandbox', 'output'): parser.add_argument('--' + name, type=Path, required=True)
    check(parser.parse_args())
