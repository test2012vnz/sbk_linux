"""Expose verified Root receipts to the read-only OTA Web status path in LAB."""

import fcntl
import json
import os
from pathlib import Path
import signal
import stat
import subprocess
import tempfile

from gateway_ota_reporting_lab import ROOT, health_event, hex_id, install_event, strict_json

STAGING = Path('/state/rl10-ingress/stage')
RESULTS = ROOT/'web-ota-results'
TOOLS = Path('/payload/rl10-ingress-tools')
DEVICE = 'a' * 32


def publish(root, artifact, receipt, installed):
    assert os.geteuid() == 0 and artifact['job'] == receipt['job'] == installed['job']
    binding = f"{artifact['job']} {artifact['sha256']} {artifact['bytes']}"
    prefix = 'sbk.ota.root-receipt.v1 '
    content = f"{prefix}{receipt['phase']} {binding} {receipt['proof_sha256']}\n"
    initial = f"{prefix}installed {binding} {installed['proof_sha256']}\n"
    root.mkdir(mode=0o700, exist_ok=True)
    info = root.lstat()
    assert stat.S_ISDIR(info.st_mode) and info.st_uid == 0 and stat.S_IMODE(info.st_mode) == 0o700
    lock = os.open(root/'owner.lock', os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    with os.fdopen(lock, 'r+b') as owner:
        info = os.fstat(owner.fileno())
        assert (stat.S_ISREG(info.st_mode) and info.st_uid == 0 and info.st_nlink == 1 and info.st_size == 0
                and stat.S_IMODE(info.st_mode) == 0o600)
        fcntl.flock(owner, fcntl.LOCK_EX | fcntl.LOCK_NB)
        path = root/'result.state'
        try:
            fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
        except FileNotFoundError:
            previous = None
        else:
            with os.fdopen(fd, 'rb') as record:
                info = os.fstat(record.fileno())
                assert stat.S_ISREG(info.st_mode) and info.st_uid == 0 and info.st_nlink == 1 and info.st_size <= 256
                previous = record.read(257).decode('ascii')
        if previous == content:
            return
        confirmed = f"{prefix}confirmed {binding} "
        after_confirm = (receipt['phase'] == 'rolled_back' and previous is not None and
                         previous.startswith(confirmed) and previous.endswith('\n') and
                         hex_id(previous[len(confirmed):-1], 64))
        assert after_confirm or previous == (None if receipt['phase'] == 'installed' else initial), 'Root receipt predecessor mismatch'
        fd, scratch = tempfile.mkstemp(prefix='result-', dir=root)
        try:
            with os.fdopen(fd, 'w', encoding='ascii') as record:
                record.write(content)
                record.flush()
                os.fsync(record.fileno())
            os.replace(scratch, path)
        finally:
            Path(scratch).unlink(missing_ok=True)
        directory = os.open(root, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)


def verify_and_publish(proof=None, *, fallback=False):
    release = strict_json(Path('/payload/releases.json').read_bytes())['releases']['B1']
    installed = install_event(ROOT, DEVICE, release)
    artifact = strict_json((STAGING/'ready/identity.json').read_bytes())
    assert artifact == {'format':'sbk.edge.staged-artifact.v1', 'job':installed['job'],
                        'sha256':release['bundle_sha256'], 'bytes':release['bundle_bytes']}
    receipt = installed if proof is None else health_event(ROOT, DEVICE, installed, proof,
                                                           'rolled_back' if fallback else 'confirmed')
    publish(RESULTS, artifact, receipt, installed)
    return receipt


def web_read(receipt, boot):
    overrides = {'PATH':str(TOOLS/'bin') + os.pathsep + os.environ['PATH'],
                 'LD_LIBRARY_PATH':f'{TOOLS}/lib:/lib:/usr/lib/aarch64-linux-gnu',
                 'OPENSSL_CONF':str(TOOLS/'openssl.cnf')}
    previous = {key:os.environ.get(key) for key in overrides}
    os.environ.update(overrides)
    try:
        read_receipt_through_web(receipt, boot)
    finally:
        for key, value in previous.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value


def read_receipt_through_web(receipt, boot):
    import sys
    sys.path.insert(0, str(TOOLS/'pl10'))
    from https_test import Gateway

    name = 'sbk-rl10-receipt-read'
    updater = TOOLS/'bin/sbk-edge-ota-transfer'
    with tempfile.TemporaryDirectory(prefix='rl10-web-read-', dir='/tmp') as root:
        cwd = Path.cwd()
        os.chdir(root)
        try:
            with subprocess.Popen([updater, '--track', 'listen', STAGING, name, str(os.getuid()), RESULTS],
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True) as child:
                try:
                    assert child.stdout.readline().strip() == 'listening'
                    gateway = Gateway(root, TOOLS/'bin/sbk-edge-manager-web', TOOLS/'bin/sbk-edge-ipc-lab', TOOLS,
                                      'lab-1rs485-1eth', ttl=90, idle=60,
                                      ota_endpoint={'socket':name,'uid':os.getuid()}, host='127.0.0.1', ingress_only=True)
                    try:
                        admin = gateway.login('admin')
                        route = '/api/v1/ota/status'
                        code, headers, body = gateway.request(route, cookie=admin, headers={'X-OTA-Job':receipt['job']})
                        assert (code, body, headers.get('cache-control')) == (200, {'state':receipt['phase']}, 'no-store')
                        assert gateway.request(route, cookie=admin, headers={'X-OTA-Job':'f'*32})[0] == 404
                    finally:
                        gateway.close()
                finally:
                    if child.poll() is None:
                        child.send_signal(signal.SIGTERM)
                    assert child.wait(timeout=10) == 0
        finally:
            os.chdir(cwd)
    print(json.dumps({'event':'rl10_web_root_receipt', 'state':receipt['phase'], 'job':receipt['job'],
                      'boot':boot, 'receipt_sha256':receipt['proof_sha256']}), flush=True)
