#!/usr/bin/env python3
"""Run the native verifier against actual signed LAB bundles; never install."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(65536), b''): digest.update(block)
    return digest.hexdigest()


def check(args):
    os.umask(0o077)
    output = args.output.resolve()
    if Path('/var/tmp') not in output.parents:
        raise ValueError('new /var/tmp lab root required')
    output.mkdir(mode=0o700)
    metadata = json.loads(args.reader_json.read_text())
    lock = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    if metadata['source'] != lock or sha(metadata['reader']) != metadata['reader_sha256']:
        raise ValueError('reader does not match pinned RAUC build')
    def file(path):
        path = Path(path).resolve(strict=True)
        return {'path': str(path), 'sha256': sha(path)}
    base = {'reader': file(metadata['reader']), 'sandbox': file(args.sandbox), 'unsquashfs': file('/usr/bin/unsquashfs'),
            'keyring': file(args.lab / 'trusted.pem'), 'library_directory': metadata['environment']['LD_LIBRARY_PATH']}
    tool = json.loads(Path(metadata['tool_json']).read_text())
    if tool['source'] != lock or sha(tool['tool']) != tool['tool_sha256']:
        raise ValueError('bundle builder differs from pinned source')
    content = output / 'other-platform-content'; content.mkdir(mode=0o700)
    shutil.copyfile(args.lab / 'valid-extracted/rootfs.img', content / 'rootfs.img')
    product = json.loads((args.lab / 'valid-extracted/sbk-release.json').read_text())
    product['platform']['compatible'] = 'sbk.edge.other-ab-model'
    (content / 'sbk-release.json').write_text(json.dumps(product))
    (content / 'manifest.raucm').write_text('[update]\ncompatible=sbk.edge.other-ab-model\nversion=0.2.0\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.img\n[meta.sbk-edge]\nrelease-manifest-sha256=' + sha(content / 'sbk-release.json') + '\n')
    other_bundle = output / 'other-platform.raucb'
    environment = dict(os.environ); environment.update(tool['environment']); environment['LC_ALL'] = 'C'
    with (output / 'other-platform-create.log').open('xb') as log:
        subprocess.run([tool['tool'], '--conf=' + str(args.lab / 'system.conf'), 'bundle',
                        '--cert=' + str(args.lab / 'signer.pem'), '--key=' + str(args.lab / 'signer.key'), str(content), str(other_bundle)],
                       env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=15, check=True)
    storage_bundles = {}
    for name, downgrade in [('signed-storage-support', False), ('signed-storage-reader-downgrade', True)]:
        directory = output / (name + '-content'); directory.mkdir(mode=0o700)
        shutil.copyfile(args.lab / 'valid-extracted/rootfs.img', directory / 'rootfs.img')
        product_file = directory / 'sbk-release.json'
        shutil.copyfile(REPO / 'tests/fixtures/update/release-storage-v1.json', product_file)
        if downgrade:
            product = json.loads(product_file.read_text()); product['version']['minimum_reader_minor'] = 0
            product_file.write_text(json.dumps(product))
        (directory / 'manifest.raucm').write_text('[update]\ncompatible=sbk.edge.qemu.ab-model\nversion=0.2.0\n[bundle]\nformat=verity\n[image.rootfs]\nfilename=rootfs.img\n[meta.sbk-edge]\nrelease-manifest-sha256=' + sha(product_file) + '\n')
        bundle = output / (name + '.raucb')
        with (output / (name + '-create.log')).open('xb') as log:
            subprocess.run([tool['tool'], '--conf=' + str(args.lab / 'system.conf'), 'bundle',
                            '--cert=' + str(args.lab / 'signer.pem'), '--key=' + str(args.lab / 'signer.key'), str(directory), str(bundle)],
                           env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=15, check=True)
        storage_bundles[name] = bundle
    cases = [('valid', args.lab / 'valid.raucb', None, None, 0),
             ('wrong-ca', args.lab / 'valid.raucb', args.lab / 'untrusted.pem', 'child_failed', 12),
             ('bad-signature', args.lab / 'bad-signature.raucb', None, 'child_failed', 12),
             ('bad-payload', args.lab / 'bad-payload.raucb', None, 'child_failed', 13),
             ('unsigned', args.lab / 'no-signature.raucb', None, 'child_failed', 12),
             ('wrong-eku', args.lab / 'wrong-purpose.raucb', None, 'child_failed', 12),
             ('expired', args.lab / 'short-lived.raucb', None, 'child_failed', 12),
             ('plain', args.lab / 'plain-format.raucb', None, 'child_failed', 12),
             ('wrong-product-hash', args.lab / 'wrong-product-hash.raucb', None, 'manifest_hash', 0),
             ('signed-platform-header-mismatch', args.lab / 'wrong-compatible.raucb', None, 'metadata_mismatch', 0),
             ('signed-other-platform-content', other_bundle, None, None, 0),
             ('signed-invalid-schema', args.extra_lab / 'bad-json.raucb', None, 'invalid_manifest', 0),
             ('signed-version-mismatch', args.extra_lab / 'wrong-version.raucb', None, 'metadata_mismatch', 0),
             ('signed-oversized-manifest', args.extra_lab / 'oversized.raucb', None, 'output_limit', 0),
             ('signed-storage-support', storage_bundles['signed-storage-support'], None, None, 0),
             ('signed-storage-reader-downgrade', storage_bundles['signed-storage-reader-downgrade'], None, 'invalid_manifest', 0)]
    results = []
    for number, (name, bundle, keyring, expected, child) in enumerate(cases, 1):
        root = output / name; root.mkdir(mode=0o700)
        stage = root / 'stage'; stage.mkdir(mode=0o700)
        config = dict(base)
        if keyring: config['keyring'] = file(keyring)
        config.update(bundle=str(bundle), stage_root=str(stage), expected={'job': f'{number:032x}', 'sha256': sha(bundle), 'bytes': bundle.stat().st_size})
        request = root / 'request.json'; request.write_text(json.dumps(config))
        with (root / 'stdout.json').open('xb') as stdout, (root / 'stderr.log').open('xb') as stderr:
            result = subprocess.run([str(args.probe), str(request)], stdout=stdout, stderr=stderr,
                                    env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}, timeout=15)
        if (root / 'stdout.json').stat().st_size > 16384 or (root / 'stderr.log').stat().st_size > 16384:
            raise ValueError('native probe output exceeded lab limit')
        report = json.loads((root / 'stdout.json').read_text())
        assert report['install_authority'] is False and report['target_assessment'] == 'unknown', (name, report)
        if expected is None:
            assert result.returncode == 0 and report['signature_verified'] is True and report['live'] is True and report['pin_kept'] is True and report['target_not_admitted'] is True, (name, report)
            if name == 'signed-other-platform-content':
                assert report['compatible'] != 'sbk.edge.qemu.ab-model'
            if name == 'signed-storage-support':
                assert report['storage_support'] is True and report['storage_owners'] == 5 and report['startup_readers'] == 7, report
                assert report['manifest_sha256'] == sha(REPO / 'tests/fixtures/update/release-storage-v1.json'), report
        else:
            assert result.returncode == 4 and report['signature_verified'] is False and report['error'] == expected and report['child_exit_code'] == child, (name, report)
        results.append({'case': name, 'bundle_sha256': sha(bundle), 'passed': True, 'native': report})
    report = {'cases': results, 'passed': len(results), 'probe_sha256': sha(args.probe), 'reader_sha256': base['reader']['sha256'],
              'sandbox_sha256': base['sandbox']['sha256'], 'limits': 'Actual native signature/payload/parser/pin integration; no target admission, install or A/B/HIL.'}
    (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({'passed': len(results), 'report': str(output / 'report.json')}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('reader-json', 'probe', 'sandbox', 'lab', 'extra-lab', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    check(parser.parse_args())
