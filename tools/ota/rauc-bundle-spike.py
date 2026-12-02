#!/usr/bin/env python3
"""Real RAUC signature/payload spike in a private file-only lab; no installation."""
import argparse
from datetime import datetime, timedelta, timezone
import hashlib
import json
import os
from pathlib import Path
import random
import shutil
import signal
import subprocess
import time

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def spike(tool_json, probe, output):
    os.umask(0o077)
    output = output.resolve()
    if Path('/var/tmp') not in output.parents:
        raise ValueError('spike output must be a fresh private /var/tmp directory')
    output.mkdir(mode=0o700)
    logs = output / 'logs'; logs.mkdir(mode=0o700)
    metadata = json.loads(tool_json.read_text())
    locked = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    if metadata['source'] != locked or sha(metadata['tool']) != metadata['tool_sha256']:
        raise ValueError('RAUC tool/source does not match locked build evidence')
    env = dict(os.environ); env.update(metadata['environment']); env['LC_ALL'] = 'C'; tool = metadata['tool']
    probe = probe.resolve(strict=True)
    cases = {}

    def run(name, args, expected=0, timeout=30):
        # File output avoids an unbounded capture pipe; fixtures are bounded and
        # commands have no remote input. Reject over-limit output before loading.
        out, err = logs / (name + '.stdout'), logs / (name + '.stderr')
        with out.open('xb') as stdout, err.open('xb') as stderr:
            with subprocess.Popen([str(a) for a in args], env=env, cwd=output, stdout=stdout, stderr=stderr, start_new_session=True) as child:
                try:
                    code = child.wait(timeout=timeout)
                except BaseException:
                    os.killpg(child.pid, signal.SIGKILL); child.wait(timeout=3)
                    raise
        if out.stat().st_size > 256 * 1024 or err.stat().st_size > 256 * 1024:
            raise ValueError('spike command output exceeded limit')
        if expected is not None and ((expected == 0 and code != 0) or (expected != 0 and code == 0)):
            raise RuntimeError(f'{name} unexpected returncode {code}; inspect {err}')
        return code, out.read_bytes()

    def rauc(name, command, args, expected=0, config='system.conf'):
        if command not in {'bundle', 'info', 'extract'}:
            raise ValueError('only file bundle/verify/extract commands are authorized')
        if any(str(arg).startswith(flag) for arg in args for flag in ('--no-verify', '--no-check-time', '--trust-environment')):
            raise ValueError('verification bypass is forbidden in this spike')
        return run(name, [tool, '--conf=' + str(output / config), command, *args], expected)

    for name in ('trusted', 'untrusted'):
        run('ca-' + name, ['openssl', 'req', '-new', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2',
            '-keyout', output / (name + '.key'), '-out', output / (name + '.pem'), '-subj', '/CN=sbk-edge-LAB-' + name,
            '-addext', 'basicConstraints=critical,CA:TRUE', '-addext', 'keyUsage=critical,keyCertSign,cRLSign'])
    run('signer-key', ['openssl', 'req', '-new', '-newkey', 'rsa:2048', '-nodes', '-keyout', output / 'signer.key',
        '-out', output / 'signer.csr', '-subj', '/CN=sbk-edge-LAB-signer'])
    extensions = output / 'signer.ext'
    extensions.write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n')
    run('signer-cert', ['openssl', 'x509', '-req', '-in', output / 'signer.csr', '-CA', output / 'trusted.pem',
        '-CAkey', output / 'trusted.key', '-CAcreateserial', '-days', '1', '-extfile', extensions, '-out', output / 'signer.pem'])
    fixture = REPO / 'tests/fixtures/update/release-v1.json'
    product = json.loads(fixture.read_text()); compatible = product['platform']['compatible']
    (output / 'system.conf').write_text('[system]\ncompatible=' + compatible + '\nbootloader=noop\nbundle-formats=verity\n'
        '[keyring]\npath=' + str(output / 'trusted.pem') + '\ncheck-purpose=codesign\nuse-bundle-signing-time=false\n'
        '[slot.rootfs.0]\ndevice=' + str(output / 'never-installed-a.img') + '\ntype=raw\nbootname=a\n'
        '[slot.rootfs.1]\ndevice=' + str(output / 'never-installed-b.img') + '\ntype=raw\nbootname=b\n')
    for name in ('never-installed-a.img', 'never-installed-b.img'):
        (output / name).write_bytes(b'not-a-slot: no install command is run\n')
    slot_hashes = {name: sha(output / name) for name in ('never-installed-a.img', 'never-installed-b.img')}

    def bundle(name, declared_hash=None, board=compatible, cert='signer.pem', key='signer.key', fmt='verity', config='system.conf'):
        source = output / (name + '-content'); source.mkdir(mode=0o700)
        shutil.copyfile(fixture, source / 'sbk-release.json')
        (source / 'rootfs.img').write_bytes(random.Random(104).randbytes(64 * 1024))
        (source / 'manifest.raucm').write_text('[update]\ncompatible=' + board + '\nversion=0.2.0\n'
            '[bundle]\nformat=' + fmt + '\n[image.rootfs]\nfilename=rootfs.img\n'
            '[meta.sbk-edge]\nrelease-manifest-sha256=' + (declared_hash or sha(fixture)) + '\n')
        destination = output / (name + '.raucb')
        rauc(name + '-bundle', 'bundle', ['--cert=' + str(output / cert), '--key=' + str(output / key),
            '--mksquashfs-args=-processors 2', source, destination], config=config)
        return destination

    def info(name, path, keyring='trusted.pem', expected=0):
        code, body = rauc(name, 'info', ['--keyring=' + str(output / keyring), '--output-format=json-2', path], expected)
        return code, json.loads(body) if code == 0 else None

    def rejection_reason(name, required):
        error = (logs / (name + '.stderr')).read_text().lower()
        if not all(text in error for text in required):
            raise AssertionError(name + ' failed for an unexpected reason')

    good = bundle('valid')
    _, signed = info('valid-info', good)
    print(json.dumps({'checkpoint': 'valid-info', 'keys': list(signed)}), flush=True)
    extracted = output / 'valid-extracted'; rauc('valid-extract', 'extract', [good, extracted])
    _, raw = run('valid-product-parser', [probe, extracted / 'sbk-release.json'])
    parsed = json.loads(raw)

    def preflight(signed_info, product_info):
        # Metadata coupling spike, not a production VerifiedBundleView/permit.
        update = signed_info['update']
        meta = signed_info['meta']['sbk-edge']
        return (meta['release-manifest-sha256'] == product_info['sha256'] and update['compatible'] == product_info['compatible'] == compatible
                and update['version'] == product_info['version'])

    if not preflight(signed, parsed) or sha(extracted / 'rootfs.img') != sha(output / 'valid-content/rootfs.img'):
        raise AssertionError('valid verified bundle/product coupling failed')
    cases['valid_signature_payload_cpp_parser'] = True
    info('wrong-ca-info', good, keyring='untrusted.pem', expected=1); cases['wrong_ca_rejected'] = True
    corrupted = output / 'bad-signature.raucb'; body = bytearray(good.read_bytes()); body[-9] ^= 1; corrupted.write_bytes(body)
    info('bad-signature-info', corrupted, expected=1); cases['signature_tamper_rejected'] = True
    unsigned = output / 'no-signature.raucb'; size = int.from_bytes(good.read_bytes()[-8:], 'big'); unsigned.write_bytes(good.read_bytes()[:-8-size] + b'\0' * 8)
    info('unsigned-info', unsigned, expected=1); cases['unsigned_rejected'] = True
    payload = output / 'bad-payload.raucb'; body = bytearray(good.read_bytes()); body[8192] ^= 1; payload.write_bytes(body)
    payload_info_code, _ = info('bad-payload-info', payload, expected=None)
    rauc('bad-payload-extract', 'extract', [payload, output / 'bad-payload-extracted'], expected=1)
    cases['payload_tamper_rejected_by_full_validation'] = True
    wrong_digest = bundle('wrong-product-hash', declared_hash='f' * 64)
    _, wrong = info('wrong-product-hash-info', wrong_digest)
    if preflight(wrong, parsed):
        raise AssertionError('signed wrong product hash was accepted')
    cases['signed_metadata_hash_mismatch_rejected'] = True
    wrong_board = bundle('wrong-compatible', board='sbk.edge.other-board')
    _, wrong = info('wrong-compatible-info', wrong_board)
    if preflight(wrong, parsed):
        raise AssertionError('signed wrong compatible was accepted')
    cases['signed_wrong_platform_rejected_by_product_preflight'] = True
    (output / 'plain.conf').write_text((output / 'system.conf').read_text().replace('bundle-formats=verity', 'bundle-formats=plain'))
    plain = bundle('plain-format', fmt='plain', config='plain.conf')
    info('plain-format-info', plain, expected=1); cases['plain_format_rejected_by_verity_policy'] = True
    (output / 'web.ext').write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\n')
    run('web-cert', ['openssl', 'x509', '-req', '-in', output / 'signer.csr', '-CA', output / 'trusted.pem',
        '-CAkey', output / 'trusted.key', '-CAcreateserial', '-days', '1', '-extfile', output / 'web.ext', '-out', output / 'web.pem'])
    (output / 'web.conf').write_text((output / 'system.conf').read_text().replace('check-purpose=codesign', 'check-purpose=sslserver'))
    web = bundle('wrong-purpose', cert='web.pem', config='web.conf')
    info('wrong-purpose-info', web, expected=1); cases['trusted_ca_wrong_eku_rejected'] = True

    # A real short-lived certificate, no no-check-time/no-verify or clock change.
    (output / 'ca-index').write_text(''); (output / 'ca-serial').write_text('10\n')
    (output / 'ca-newcerts').mkdir()
    (output / 'ca.conf').write_text('[ca]\ndefault_ca=lab\n[lab]\ndatabase=' + str(output / 'ca-index') + '\nserial=' + str(output / 'ca-serial') +
        '\nnew_certs_dir=' + str(output / 'ca-newcerts') + '\ncertificate=' + str(output / 'trusted.pem') + '\nprivate_key=' + str(output / 'trusted.key') +
        '\ndefault_md=sha256\npolicy=policy\nx509_extensions=signer\n[policy]\ncommonName=supplied\n[signer]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n')
    now = datetime.now(timezone.utc); expiry = now + timedelta(seconds=15)
    run('short-cert', ['openssl', 'ca', '-batch', '-config', output / 'ca.conf', '-in', output / 'signer.csr', '-out', output / 'short.pem',
        '-startdate', (now - timedelta(seconds=60)).strftime('%Y%m%d%H%M%SZ'), '-enddate', expiry.strftime('%Y%m%d%H%M%SZ')])
    short = bundle('short-lived', cert='short.pem')
    info('short-valid-info', short)
    while time.time() <= expiry.timestamp() + 1:
        time.sleep(0.25)
    info('expired-info', short, expected=1); cases['expired_cert_rejected_at_current_time'] = True
    for name, required in (
        ('wrong-ca-info', ('signature verification failed', 'local issuer')),
        ('bad-signature-info', ('signature verification failed',)),
        ('unsigned-info', ('signature size is 0',)),
        ('bad-payload-extract', ('bundle payload is corrupted',)),
        ('plain-format-info', ("format 'plain' not allowed",)),
        ('wrong-purpose-info', ('unsuitable certificate purpose',)),
        ('expired-info', ('certificate has expired',)),
    ):
        rejection_reason(name, required)
    if any(sha(output / name) != value for name, value in slot_hashes.items()):
        raise AssertionError('inert slot fixture changed')
    report = {'rauc_version': metadata['version'], 'source': locked, 'tool_sha256': metadata['tool_sha256'], 'cpp_probe_sha256': sha(probe),
        'cases': cases, 'payload_tamper_info_returncode': payload_info_code, 'bundle_sha256': sha(good), 'manifest_sha256': parsed['sha256'],
        'slot_files_unchanged': True, 'limits': 'Real host bundle signature and userspace payload validation; no install/mount/boot/RAUC daemon/target admission.'}
    (output / 'report.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tool-json', type=Path, required=True)
    parser.add_argument('--probe', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    spike(args.tool_json, args.probe, args.output)
