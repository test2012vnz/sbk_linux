"""Exercise the LAB Runtime service, its adapter and the real supervisor gate."""

from contextlib import ExitStack, contextmanager
import json
import os
from pathlib import Path
import runpy
import socket
import subprocess
import sys
import tempfile
import time
import uuid

JOB = 'b' * 32
OPERATION = 'c' * 32


def now_ms():
    return time.monotonic_ns() // 1_000_000


def packet(peer, value):
    data = json.dumps(value, separators=(',', ':')).encode()
    assert peer.send(data) == len(data)


def receive(peer):
    data = peer.recv(513)
    assert 0 < len(data) <= 512, 'bounded LAB maintenance packet'
    return json.loads(data)


def write(path, content):
    path.write_text(json.dumps(content))
    path.chmod(0o600)


@contextmanager
def runtime_process(binary, key_tool, hardware, profile, parent):
    with tempfile.TemporaryDirectory(prefix='sbk-t11-', dir=parent) as temporary, ExitStack() as stack:
        root = Path(temporary)
        for name in ('runtime-keys', 'manager-keys', 'runtime', 'manager'):
            (root/name).mkdir(mode=0o700)
        runtime_keys, manager_keys = root/'runtime-keys', root/'manager-keys'
        for action, keys in (('keys', runtime_keys), ('telemetry-key', runtime_keys), ('keys', manager_keys)):
            subprocess.run([key_tool, action, keys], check=True, timeout=10, stdout=subprocess.DEVNULL)
        for extension in ('secret', 'public'):
            (manager_keys/f'allowed.{extension}').rename(manager_keys/f'runtime.{extension}')
        write(root/'catalog.json', {'schema_version':1, 'profiles':[
            {'id':'eh12.emu', 'revision':1, 'path':str(profile)}]})
        write(root/'bindings.json', {'schema_version':1, 'rs485':[]})
        write(root/'runtime.json', {'schema_version':1, 'hardware':str(hardware), 'catalog':str(root/'catalog.json'),
              'bindings':str(root/'bindings.json'), 'runtime_endpoint':str(root/'runtime'), 'runtime_keys':str(runtime_keys),
              'manager_endpoint':str(root/'manager'), 'manager_keys':str(manager_keys),
              'ota_control':{'adapter':'seqpacket-lab-v1','device_id':203}})
        owner, child_owner = [stack.enter_context(peer) for peer in socket.socketpair(type=socket.SOCK_SEQPACKET)]
        adapter, child_adapter = [stack.enter_context(peer) for peer in socket.socketpair(type=socket.SOCK_SEQPACKET)]
        for peer in (owner, adapter):
            peer.settimeout(5)
        output = stack.enter_context((root/'stdout').open('w+b'))
        errors = stack.enter_context((root/'stderr').open('w+b'))
        fds = (child_owner.fileno(), child_adapter.fileno())
        child = subprocess.Popen([binary, root/'runtime.json', '--lab-ota-maintenance', *map(str, fds)],
                                 stdout=output, stderr=errors, pass_fds=fds)
        child_owner.close()
        child_adapter.close()
        try:
            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                with (root/'stdout').open('rb') as log:
                    if b'"event":"runtime_service_ready"' in log.read(16384):
                        break
                if child.poll() is not None:
                    raise RuntimeError('Runtime startup rejected: ' + os.pread(errors.fileno(), 2048, 0).decode())
                time.sleep(0.02)
            else:
                raise TimeoutError('Runtime did not report startup')
            yield child, owner, adapter
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)


def submit(adapter, command, *, expired=False):
    packet(adapter, {'op':'submit', 'command':command, 'deadline_ms':now_ms() + (-1 if expired else 2000)})
    return receive(adapter)


def hold(owner, request, expected):
    packet(owner, request)
    assert receive(owner) == dict(request, state=expected)


def exercise(runtime, keys, hardware, profile, supervisor):
    gate_namespace = runpy.run_path(str(supervisor))
    boot = uuid.UUID(Path('/proc/sys/kernel/random/boot_id').read_text().strip()).hex
    with runtime_process(runtime, keys, hardware, profile, '/run') as (child, owner, adapter):
        assert submit(adapter, 1, expired=True) == {'state':'rejected', 'command':1}
        assert submit(adapter, 1) == {'state':'rejected', 'command':1}
        assert submit(adapter, 2) == {'state':'dispatched', 'command':2}
        request = {'op':'hold', 'job':JOB, 'operation':OPERATION, 'boot':boot, 'deadline_ms':now_ms()+1000}
        hold(owner, dict(request, boot='a'*32), 'denied')
        hold(owner, request, 'pending')
        assert receive(adapter) == {'state':'drain', 'command':2}
        hold(owner, dict(request, job='f'*32), 'denied')
        hold(owner, dict(request, operation='e'*32), 'denied')
        packet(adapter, {'op':'complete', 'command':7})
        assert receive(adapter) == {'state':'unknown', 'command':7}
        hold(owner, request, 'pending')
        assert submit(adapter, 3) == {'state':'rejected', 'command':3}
        packet(adapter, {'op':'complete', 'command':2})
        assert receive(adapter) == {'state':'completed', 'command':2}
        hold(owner, request, 'held')
        time.sleep(max(0, request['deadline_ms']-now_ms()+20)/1000)
        hold(owner, request, 'expired')
        hold(owner, dict(request, deadline_ms=now_ms()+1000), 'denied')
        assert submit(adapter, 4) == {'state':'rejected', 'command':4}
        assert child.poll() is None
    for pending in (True, False):
        with runtime_process(runtime, keys, hardware, profile, '/run') as (child, owner, adapter):
            if pending:
                assert submit(adapter, 1) == {'state':'dispatched', 'command':1}
            gate = gate_namespace['RuntimeInstallGate'](os.dup(owner.fileno()), child.pid)
            try:
                try:
                    gate.acquire(JOB, OPERATION, lambda: False)
                except gate_namespace['RuntimeMaintenanceDeferred']:
                    assert pending and not gate.acquired
                else:
                    assert not pending and gate.acquired and not gate.lost()
            finally:
                gate.close()
    print('T11 native: exact completion, wrong peer bindings, expiry, no replay, held and deferred')


if __name__ == '__main__':
    if os.geteuid() != 0:
        sys.exit(77)
    exercise(*map(Path, sys.argv[1:]))
