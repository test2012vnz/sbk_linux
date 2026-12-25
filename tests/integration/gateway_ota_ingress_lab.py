"""Exercise the real ARM64 OTA transports across an in-flight QEMU reset."""
from contextlib import contextmanager
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import signal
import ssl
import subprocess
import sys
import tempfile
import threading
import time


PAYLOAD = Path('/payload')
TOOLS = PAYLOAD / 'rl10-ingress-tools'
STATE = Path('/state/rl10-ingress')
JOB = 'b' * 32
PREFIX_BYTES = 65536


def need(value, message):
    if not value:
        raise ValueError(message)


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def durable(path):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def emit(event, **fields):
    print(json.dumps(dict(event=event, **fields), separators=(',', ':')), flush=True)


def stable_nor_digest():
    raw = subprocess.check_output(['/bin/fw_printenv', '-c', '/etc/fw_env.config', '-l', '/run'], timeout=5)
    need(len(raw) < 16384, 'bounded NOR environment readback')
    pairs = [line.split('=', 1) for line in raw.decode('ascii').splitlines()]
    environment = dict(pairs)
    need(len(pairs) == len(environment) and environment['BOOT_B_LEFT'] == '0', 'source-only NOR state')
    del environment['BOOT_A_LEFT']
    canonical = json.dumps(environment, sort_keys=True, separators=(',', ':')).encode()
    return hashlib.sha256(canonical).hexdigest()


@contextmanager
def https_source(gateway, bundle, cut):
    requests = []
    stop = threading.Event()

    class Source(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            if self.path != '/bundle' or self.headers.get('Range') is not None:
                self.send_error(400)
                return
            requests.append(self.headers.get('Range'))
            self.send_response(200)
            self.send_header('Content-Length', str(bundle.stat().st_size))
            self.end_headers()
            with bundle.open('rb') as data:
                if cut:
                    self.wfile.write(data.read(PREFIX_BYTES))
                    self.wfile.flush()
                    stop.wait(15)
                else:
                    shutil.copyfileobj(data, self.wfile, PREFIX_BYTES)

    with ThreadingHTTPServer(('127.0.0.1', 0), Source) as server:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(gateway.root / 'tls.pem', gateway.root / 'tls.key')
        server.socket = context.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            yield f'https://127.0.0.1:{server.server_port}/bundle\n', requests
        finally:
            stop.set()
            server.shutdown()
            thread.join(timeout=5)


def check_partial(staging, bundle, scope, still_live):
    partial = staging / 'incoming/artifact.raucb'
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline and still_live():
        if partial.is_file() and partial.stat().st_size == PREFIX_BYTES:
            break
        time.sleep(0.02)
    need(partial.is_file() and partial.stat().st_size == PREFIX_BYTES and not (staging / 'ready').exists(),
         'partial staged bytes before reset')
    with bundle.open('rb') as data:
        need(partial.read_bytes() == data.read(PREFIX_BYTES), 'partial bundle prefix differs')
    for path in (partial, partial.parent, staging):
        durable(path)
    need(still_live(), 'transmission stopped before reset witness')
    emit('rl10_ingress_partial', **scope, received_bytes=PREFIX_BYTES, ready=False)
    time.sleep(12)
    raise TimeoutError('expected QMP reset')


def web_upload_chunks(stream, staging, scope):
    sent = 0
    while chunk := stream.read(PREFIX_BYTES):
        sent += len(chunk)
        yield chunk
        # Bound in-flight data independently of guest TCG scheduling and the
        # updater's per-write backpressure budget. The body still uses HTTP/TLS.
        deadline = time.monotonic() + 4
        observed = 0
        while time.monotonic() < deadline:
            for directory in ('incoming', 'ready'):
                try:
                    observed = max(observed, (staging / directory / 'artifact.raucb').stat().st_size)
                except FileNotFoundError:
                    continue
            if observed >= sent:
                break
            time.sleep(0.005)
        else:
            emit('rl10_ingress_web_progress_error', boot=scope['boot'], sent_bytes=sent, staged_bytes=observed)
            raise TimeoutError('guest staging stopped making progress during Web retry')


def check_web_status(gateway, session, scope, expected):
    status, headers, body = gateway.request('/api/v1/ota/status', cookie=session, headers={'X-OTA-Job': JOB})
    need(status == 200 and headers.get('cache-control') == 'no-store' and body == {'state': expected},
         'authenticated Web status must match the durable transfer state')
    emit('rl10_ingress_web_status', boot=scope['boot'], job=JOB, status=status, state=expected)


def web_transfer(gateway, updater, staging, bundle, scope, cut, *, recovered=True):
    name = 'sbk-rl10-ingress-lab'
    with subprocess.Popen([updater, '--track', 'listen', staging, name, str(os.getuid())],
                          stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True) as backend:
        try:
            need(backend.stdout.readline().strip() == 'listening', 'guest updater listener unavailable')
            gateway = gateway({'socket': name, 'uid': os.getuid()})
            try:
                started = time.monotonic()
                try:
                    admin = gateway.login('admin')
                except AssertionError as error:
                    detail = error.args[0] if error.args and isinstance(error.args[0], tuple) else ()
                    code = detail[0] if len(detail) == 2 and type(detail[0]) is int else 0
                    body = detail[1] if code and isinstance(detail[1], dict) else {}
                    reason = body.get('error', {}).get('code')
                    if reason not in ('request_deadline', 'invalid_credentials', 'bad_request', 'origin_forbidden', 'internal_error'):
                        reason = 'unavailable'
                    emit('rl10_ingress_web_login_error', status=code, reason=reason,
                         elapsed_ms=round((time.monotonic()-started)*1000))
                    raise
                emit('rl10_ingress_web_login', status=200, elapsed_ms=round((time.monotonic()-started)*1000),
                     boot=scope['boot'])
                if not cut and recovered:
                    check_web_status(gateway, admin, scope, 'transfer_interrupted')
                headers = {'Origin': gateway.origin, 'Content-Type': 'application/octet-stream', 'Cookie': admin,
                           'X-OTA-Job': JOB, 'X-OTA-Sha256': scope['bundle_sha256'],
                           'Content-Length': str(scope['bundle_bytes'])}
                peer = http.client.HTTPSConnection(gateway.host, gateway.port, context=gateway.context, timeout=60)
                try:
                    with bundle.open('rb') as data:
                        body = data.read(PREFIX_BYTES) if cut else web_upload_chunks(data, staging, scope)
                        peer.request('POST', '/api/v1/ota/upload', body, headers)
                        if cut:
                            check_partial(staging, bundle, scope, lambda: backend.poll() is None)
                    response = peer.getresponse()
                    presented = response.read(4096)
                    if response.status != 201:
                        try:
                            state = json.loads(presented).get('state')
                        except (ValueError, AttributeError):
                            state = None
                        allowed = ('transfer_interrupted', 'transfer_deadline', 'commit_indeterminate',
                                   'updater_unavailable', 'hash_mismatch', 'no_space', 'busy', 'bad_request')
                        emit('rl10_ingress_web_upload_error', status=response.status, boot=scope['boot'],
                             state=state if state in allowed else 'other')
                    need(response.status == 201 and json.loads(presented) == {'state': 'staged'}, 'complete upload not staged')
                finally:
                    peer.close()
                if not cut:
                    check_web_status(gateway, admin, scope, 'staged')
            finally:
                gateway.close()
        finally:
            if backend.poll() is None:
                backend.send_signal(signal.SIGTERM)
            need(backend.wait(timeout=10) == 0, 'guest updater listener did not exit cleanly')


def download(gateway, updater, staging, bundle, scope, cut):
    gateway = gateway(None)
    try:
        with https_source(gateway, bundle, cut) as (url, requests):
            args = [updater, '--track', 'fetch', staging, JOB, scope['bundle_sha256'],
                    str(scope['bundle_bytes']), gateway.root / 'ca.pem']
            with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.PIPE, text=True) as child:
                try:
                    child.stdin.write(url)
                    child.stdin.close()
                    if cut:
                        check_partial(staging, bundle, scope, lambda: child.poll() is None)
                    need(child.wait(timeout=120) == 0 and child.stderr.read(256).strip() == 'staged',
                         'complete HTTPS download not staged')
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait(timeout=10)
            need(requests == [None], 'exactly one full-body HTTPS request required')
    finally:
        gateway.close()


def ingress_inputs(observed):
    config = json.loads((PAYLOAD / 'rl10-ingress.json').read_bytes())
    route = config['route']
    need(os.geteuid() == 0 and os.uname().machine == 'aarch64' and observed['slot'] == 'A' and
         route in ('https', 'web'), 'explicit signed-source ARM64 LAB required')
    boot = observed['boot'].replace('-', '')
    bundle = PAYLOAD / 'B1.raucb'
    digest = sha(bundle)
    environment = stable_nor_digest()
    need(digest == config['bundle_sha256'] and bundle.stat().st_size == config['bundle_bytes'], 'known signed B1 bytes')
    for path, expected in config['files'].items():
        relative = Path(path)
        need(not relative.is_absolute() and '..' not in relative.parts and sha(TOOLS / relative) == expected,
             'ARM64 lab tool or fixture changed')
    os.environ['PATH'] = str(TOOLS / 'bin') + os.pathsep + os.environ['PATH']
    os.environ['LD_LIBRARY_PATH'] = f'{TOOLS}/lib:/lib:/usr/lib/aarch64-linux-gnu'
    os.environ['OPENSSL_CONF'] = str(TOOLS / 'openssl.cnf')
    sys.path.insert(0, str(TOOLS / 'pl10'))
    from https_test import Gateway

    scope = dict(route=route, boot=boot, job=JOB, bundle_sha256=digest,
                 bundle_bytes=bundle.stat().st_size, env_sha256=environment)
    return Gateway, bundle, scope


def receive_for_install(scenario, observed):
    Gateway, bundle, scope = ingress_inputs(observed)
    route = scope['route']
    need(scenario == {'mode': 'rl10-ingress-apply', 'route': route}, 'explicit staged install mode')
    STATE.mkdir(mode=0o700)
    staging = STATE / 'stage'
    staging.mkdir(mode=0o700)
    staging.with_name(staging.name + '.transfer').mkdir(mode=0o700)
    updater = TOOLS / 'bin/sbk-edge-ota-transfer'
    with tempfile.TemporaryDirectory(prefix='rl10-guest-install-', dir='/tmp') as temporary:
        def gateway(endpoint):
            return Gateway(temporary, TOOLS / 'bin/sbk-edge-manager-web', TOOLS / 'bin/sbk-edge-ipc-lab',
                           TOOLS, 'lab-1rs485-1eth', ttl=90, idle=60, ota_endpoint=endpoint,
                           host='127.0.0.1', ingress_only=True)

        current = Path.cwd()
        os.chdir(temporary)
        try:
            if route == 'web':
                web_transfer(gateway, updater, staging, bundle, scope, False, recovered=False)
            else:
                download(gateway, updater, staging, bundle, scope, False)
        finally:
            os.chdir(current)
    emit('rl10_ingress_for_install', **scope)
    return staging, TOOLS / 'bin/require-ready'


def run(scenario, observed):
    Gateway, bundle, scope = ingress_inputs(observed)
    route, boot, digest = scope['route'], scope['boot'], scope['bundle_sha256']
    need(scenario == {'mode': 'rl10-ingress-reset', 'route': route}, 'explicit T04 reset mode')
    first_boot = STATE / 'first-boot'
    staging = STATE / 'stage'
    updater = TOOLS / 'bin/sbk-edge-ota-transfer'

    def status():
        result = subprocess.run([updater, '--track', 'status', staging, JOB], capture_output=True, text=True, timeout=15)
        return result.stderr.strip()

    cut = not first_boot.exists()
    if cut:
        STATE.mkdir(mode=0o700)
        staging.mkdir(mode=0o700)
        staging.with_name(staging.name + '.transfer').mkdir(mode=0o700)
        first_boot.write_text(boot + '\n')
        for path in (first_boot, STATE, STATE.parent):
            durable(path)
        # Finish factory fixture provisioning before creating any OTA writer.
        # The reset below must interrupt receipt of the bundle only.
        os.sync()
    else:
        need(first_boot.read_text().strip() != boot and (staging / 'incoming/artifact.raucb').is_file() and
             not (staging / 'ready').exists(), 'actual reboot of an incomplete attempt required')
        need(status() == 'transfer_interrupted' and status() == 'transfer_interrupted' and
             {entry.name for entry in staging.iterdir()} == {'owner.lock'}, 'old attempt not durably interrupted')

    with tempfile.TemporaryDirectory(prefix='rl10-guest-web-', dir='/tmp') as temporary:
        def gateway(endpoint):
            return Gateway(temporary, TOOLS / 'bin/sbk-edge-manager-web', TOOLS / 'bin/sbk-edge-ipc-lab',
                           TOOLS, 'lab-1rs485-1eth', ttl=90, idle=60, ota_endpoint=endpoint,
                           host='127.0.0.1', ingress_only=True)

        transport = download if route == 'https' else web_transfer
        current = Path.cwd()
        os.chdir(temporary)
        try:
            transport(gateway, updater, staging, bundle, scope, cut)
        finally:
            os.chdir(current)

    artifact = staging / 'ready/artifact.raucb'
    need(not cut and status() == 'staged' and artifact.stat().st_size == scope['bundle_bytes'] and sha(artifact) == digest,
         'retry did not stage the exact previously verified signed bundle')
    emit('rl10_ingress_recovered', **scope, interrupted_state='transfer_interrupted',
         partial_removed=True, retry_exact=True, retry_offset=0)
