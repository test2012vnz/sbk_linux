#!/usr/bin/env python3
"""Verify signed MODEL bundles against actual LAB files; never install or boot."""
import argparse
import copy
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import subprocess

REPO = Path(__file__).resolve().parents[2]
EXT4_IMAGE_BYTES = 32 * 1024 * 1024


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def native_manager_fixture(source, output, run):
    elf = source.resolve(strict=True)
    with elf.open('rb') as stream:
        header = stream.read(20)
    abi = {'x86_64': (62, 'x86_64-linux-gnu', 'x86-64'), 'aarch64': (183, 'aarch64-linux-gnu', 'armv8-a')}.get(platform.machine())
    if abi is None or len(header) != 20 or header[:6] != b'\x7fELF\x02\x01' or int.from_bytes(header[18:20], 'little') != abi[0]:
        raise ValueError('actual Manager ELF must match the LAB host architecture')
    stripped = output / 'manager-native.elf'
    stripped_without_note = output / 'manager-without-reader-note.elf'
    run('strip-manager', ['strip', '--strip-all', '-o', stripped, elf])
    run('remove-branch-reader-note', ['objcopy', '--remove-section', '.note.sbk.edge.config-branch',
                                     stripped, stripped_without_note])
    return stripped, stripped_without_note, {'abi': abi[1], 'instruction': abi[2], 'source_sha256': sha(elf),
                                             'packaged_sha256': sha(stripped), 'without_note_sha256': sha(stripped_without_note)}


def pack_ext4(image, output, role, payloads, component_file, tools, run):
    tree = output / (role + '-ext4-tree')
    files = tree / 'bin'
    files.mkdir(parents=True)
    for component, payload in payloads.items():
        path = files / component_file(component)
        path.write_bytes(payload)
        if component == 'manager':
            path.chmod(0o700)
    with image.open('xb') as stream:
        stream.truncate(EXT4_IMAGE_BYTES)
    run(role + '-mkfs', [tools['mke2fs'], '-q', '-F', '-t', 'ext4', '-d', tree, image])


def read_bundle_ext4(bundle, image, output, role, components, component_file, tools, unsquashfs, run):
    extracted = output / (role + '-ext4-readback')
    run(role + '-unpack', [unsquashfs, '-strict-errors', '-no-progress', '-processors', '2',
                           '-d', extracted, bundle, 'rootfs.img'])
    recovered = extracted / 'rootfs.img'
    image_sha = sha(image)
    if recovered.stat().st_size != EXT4_IMAGE_BYTES or sha(recovered) != image_sha:
        raise ValueError(f'{role} signed rootfs payload differs from the prepared ext4 image')
    run(role + '-fsck', [tools['e2fsck'], '-f', '-n', recovered])
    run(role + '-read-files', [tools['debugfs'], '-R', 'rdump /bin .', recovered], cwd=extracted)
    if sha(recovered) != image_sha:
        raise ValueError(f'{role} ext4 readback modified the image')
    files = extracted / 'bin'
    if {path.name for path in files.iterdir()} != {component_file(item['id']) for item in components}:
        raise ValueError(f'{role} ext4 file set differs from the signed manifest')
    payloads = {}
    for item in components:
        path = files / component_file(item['id'])
        if path.is_symlink() or not path.is_file() or sha(path) != item['sha256']:
            raise ValueError(f"{role} ext4 component {item['id']} differs from the signed manifest")
        payloads[item['id']] = path.read_bytes()
    if (files / component_file('manager')).stat().st_mode & 0o7777 != 0o700:
        raise ValueError(f'{role} ext4 Manager file permissions changed')
    return payloads, {'bytes': EXT4_IMAGE_BYTES, 'sha256': image_sha,
                      'components': {item['id']: item['sha256'] for item in components}}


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
    squashfs_tools = Path('/usr/bin')
    if args.squashfs_tools:
        squashfs_tools = args.squashfs_tools.resolve(strict=True)
        environment['PATH'] = str(squashfs_tools) + os.pathsep + environment['PATH']
    ext4_tools = {}
    if args.ext4_rootfs:
        for name in ('mke2fs', 'e2fsck', 'debugfs'):
            path = shutil.which(name, path=environment['PATH'])
            if not path:
                raise ValueError(f'{name} required for ext4 fixture')
            ext4_tools[name] = Path(path).resolve(strict=True)

    def run(name, argv, env=environment, expected=0, cwd=None):
        with (output / (name + '.stdout')).open('xb') as stdout, (output / (name + '.stderr')).open('xb') as stderr:
            result = subprocess.run([str(item) for item in argv], cwd=cwd, stdout=stdout, stderr=stderr, env=env, timeout=30)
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
    ext4_images = {}
    manager_fixture = native_manager_fixture(args.manager_elf, output, run) if args.manager_elf else None

    def component_file(component):
        return 'sbk-edge-manager-config-lab' if manager_fixture and component == 'manager' else component

    bundle_roles = ('candidate', 'current', 'fallback')
    if manager_fixture:
        bundle_roles += ('fallback-without-reader',)
    for role in bundle_roles:
        content = output / (role + '-content'); content.mkdir(mode=0o700)
        product = json.loads((REPO / 'tests/fixtures/update/release-storage-v1.json').read_text())
        product['release_id'] = 'sbk-edge-linux.c4d2-' + role
        product['build_id'] = 'c4d2-model-not-an-image'
        if manager_fixture:
            product['platform'].update(abi=manager_fixture[2]['abi'], instruction=manager_fixture[2]['instruction'])
        payloads[role] = {}
        for component in product['components']:
            payload = (component['id'] + '-' + role + '\n').encode() + b'x' * 65553
            if manager_fixture and component['id'] == 'manager':
                manager, without_reader, _ = manager_fixture
                payload = (without_reader if role == 'fallback-without-reader' else manager).read_bytes()
            component['sha256'] = hashlib.sha256(payload).hexdigest()
            payloads[role][component['id']] = payload
        product_path = content / 'sbk-release.json'
        product_path.write_text(json.dumps(product, indent=2) + '\n')
        image = content / 'rootfs.img'
        if ext4_tools:
            pack_ext4(image, output, role, payloads[role], component_file, ext4_tools, run)
        else:
            image.write_bytes(b'MODEL-NOT-AN-IMAGE\n' + product_path.read_bytes() + random.Random(104).randbytes(64 * 1024))
        (content / 'manifest.raucm').write_text('[update]\ncompatible=sbk.edge.qemu.ab-model\nversion=0.2.0\n[bundle]\nformat=verity\n'
            '[image.rootfs]\nfilename=rootfs.img\n[meta.sbk-edge]\nrelease-manifest-sha256=' + sha(product_path) + '\n')
        bundle = output / (role + '.raucb')
        run(role + '-bundle', [tool['tool'], '--conf=' + str(output / 'system.conf'), 'bundle', '--cert=' + str(output / 'signer.pem'),
            '--key=' + str(output / 'signer.key'), '--mksquashfs-args=-processors 2', content, bundle])
        if ext4_tools:
            payloads[role], ext4_images[role] = read_bundle_ext4(bundle, image, output, role, product['components'],
                                                                component_file, ext4_tools, squashfs_tools / 'unsquashfs', run)
        products[role], bundles[role] = product, bundle

    def file(path):
        return {'path': str(path), 'sha256': sha(path)}

    base = {'reader': file(Path(reader['reader'])), 'sandbox': file(args.sandbox), 'unsquashfs': file(squashfs_tools / 'unsquashfs'),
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
    if manager_fixture:
        base['require_manager_readers'] = True
        cases.append(('signed-fallback-without-reader', 'manager_reader', 18, None))
    if ext4_images:
        base['ext4_image_fixture'] = True
    if args.installed_slot_v2:
        base['installed_slot_fixture'] = True
        cases = [('valid-signed-pair', None, None, 1), ('wrong-manifest-binding', 'pair', 14, None),
                 ('wrong-bundle-binding', 'pair', 8, None), ('shared-component-tree', 'pair', 2, None),
                 ('signed-fallback-without-reader', 'manager_reader', 18, None)]
    platform_document = json.loads((REPO / 'tests/fixtures/update/platform-deployment-v1.json').read_text())
    if manager_fixture:
        platform_document['platform'].update(abi=manager_fixture[2]['abi'], instruction=manager_fixture[2]['instruction'])

    results = []
    for number, (name, phase, error, decision) in enumerate(cases, 1):
        lab = output / name; lab.mkdir(mode=0o700)
        config = copy.deepcopy(base); config['lab_root'] = str(lab)
        assigned = {'candidate': 'candidate', 'current': 'current', 'fallback': 'fallback'}
        if name == 'signed-fallback-without-reader':
            assigned['fallback'] = 'fallback-without-reader'
        for index, role in enumerate(('candidate', 'current', 'fallback')):
            (lab / ('stage-' + role)).mkdir(mode=0o700)
            bundle = bundles[assigned[role]]
            config[role] = {'bundle': str(bundle), 'expected': {'job': f'{number * 3 + index:032x}',
                'sha256': sha(bundle), 'bytes': bundle.stat().st_size}}
        if manager_fixture:
            (lab / 'platform.json').write_text(json.dumps(platform_document))
        else:
            shutil.copyfile(REPO / 'tests/fixtures/update/platform-deployment-v1.json', lab / 'platform.json')
        records = {}
        if args.installed_slot_v2:
            (lab / 'records').mkdir(mode=0o700)
        for role, slot in [('current', 'rootfs-a'), ('fallback', 'rootfs-b')]:
            bundle_role = assigned[role]
            tree = lab / role; tree.mkdir(mode=0o700); (tree / 'bin').mkdir(mode=0o700)
            mappings = []
            for component, payload in payloads[bundle_role].items():
                path = tree / 'bin' / component_file(component)
                path.write_bytes(payload)
                if manager_fixture and component == 'manager':
                    path.chmod(0o700)
                mappings.append({'id': component, 'path': 'bin/' + path.name})
            records[role] = {'format': 'sbk.edge.installed-release', 'format_version': 1, 'revision': '1', 'role': role, 'slot': slot,
                'release_id': products[bundle_role]['release_id'], 'manifest_sha256': sha(output / (bundle_role + '-content/sbk-release.json')),
                'bundle_sha256': sha(bundles[bundle_role]), 'components': mappings}
            if args.installed_slot_v2:
                configured = config[role]['expected']
                records[role].pop('role')
                records[role].update(format_version=2, install_generation='0', install_operation_id=None, job_id=None,
                                     archive_job=configured['job'], bundle_bytes=str(configured['bytes']))
                config[role]['installed'] = {'slot': slot, 'manifest_sha256': records[role]['manifest_sha256']}
        first = component_file(next(iter(payloads['current'])))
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
        for role, record in records.items():
            target = lab / 'records' / (record['slot'] + '.json') if args.installed_slot_v2 else lab / role / 'record.json'
            target.write_text(json.dumps(record))
        if name == 'root-symlink':
            (lab / 'fallback').rename(lab / 'original-fallback'); (lab / 'fallback').symlink_to(lab / 'original-fallback', target_is_directory=True)
        if name == 'shared-component-tree':
            (lab / 'fallback').rename(lab / 'original-fallback'); (lab / 'fallback').symlink_to(lab / 'current', target_is_directory=True)
        request = lab / 'request.json'; request.write_text(json.dumps(config))
        raw = run(name, [args.probe, request], env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}, expected=4 if phase else 0)
        result = json.loads(raw)
        assert result['install_authority'] is False and result['target_assessment'] == 'unknown' and result['requirements_fixture'] is True, result
        if phase:
            assert result['phase'] == phase and result['error'] == error, (name, result)
            if phase == 'manager_reader':
                assert result['pair_verified'] and result['signature_verified'], result
                assert result['manager_readers'] == {'current': True, 'fallback': False}, result
        else:
            assert result['pair_verified'] and result['signature_verified'] and result['live'] and result['storage_decision'] == decision, (name, result)
            assert result['current_release'] != result['fallback_release'], result
            if manager_fixture:
                assert result['manager_readers'] == {'current': True, 'fallback': True}, result
            if args.installed_slot_v2:
                assert result['same_records_after_role_reversal'], result
        results.append({'case': name, 'passed': True, 'native': result})
    report = {'passed': len(results), 'cases': results, 'probe_sha256': sha(args.probe), 'reader_sha256': reader['reader_sha256'],
        'tool_sha256': tool['tool_sha256'], 'sandbox_sha256': sha(args.sandbox), 'bundles': {role: sha(path) for role, path in bundles.items()},
        'limits': ['Actual cryptographic bundle verification and matching installed-tree bytes; MODEL is not a bootable image.',
                   'Storage/startup requirements are synthetic fixtures, not actual owner catalog or persisted-startup proof.',
                   'No actual running PIDs/rootfs/verity/slot/boot/A-B/install/HIL evidence.']}
    if manager_fixture:
        report['native_manager'] = manager_fixture[2]
    if args.squashfs_tools:
        report['squashfs_tools'] = {name: sha(squashfs_tools / name) for name in ('mksquashfs', 'unsquashfs')}
    if ext4_images:
        report['ext4_rootfs'] = {'tools': {name: sha(path) for name, path in ext4_tools.items()}, 'images': ext4_images}
    (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({'passed': len(results), 'report': str(output / 'report.json')}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('reader-json', 'probe', 'sandbox', 'output'): parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--manager-elf', type=Path, help='Use an actual native Manager ELF and exercise the signed branch-reader gate')
    parser.add_argument('--squashfs-tools', type=Path, help='Directory containing isolated mksquashfs and unsquashfs binaries')
    parser.add_argument('--ext4-rootfs', action='store_true', help='Sign and read back private ext4 fixture images')
    parser.add_argument('--installed-slot-v2', action='store_true', help='Verify external references and reverse physical slot roles')
    args = parser.parse_args()
    if args.ext4_rootfs and not args.manager_elf:
        parser.error('--ext4-rootfs requires --manager-elf')
    if args.installed_slot_v2 and not args.manager_elf:
        parser.error('--installed-slot-v2 requires --manager-elf')
    check(args)
