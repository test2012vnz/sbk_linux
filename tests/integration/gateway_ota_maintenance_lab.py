"""Use the managed Runtime process to exercise a real LAB transport claim."""

from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import subprocess

from runtime_ota_maintenance_test import packet, receive, runtime_process, submit


def run(command, deployment, mode):
    assert mode in ('pending', 'drained')
    tools = Path('/payload/rl10-ingress-tools')
    with runtime_process(tools/'bin/sbk-edge-runtime-service', '/bin/gateway-key-tool',
                         tools/'configs/lab/lab-1rs485-1eth.hardware.json',
                         '/lab/configs/device-profiles/eh12-emu-v1.json', '/run') as (runtime, owner, adapter):
        assert submit(adapter, 1) == {'state':'dispatched', 'command':1}
        adapter.settimeout(300)

        def drain():
            assert receive(adapter) == {'state':'drain', 'command':1}
            if mode == 'drained':
                packet(adapter, {'op':'complete', 'command':1})
                assert receive(adapter) == {'state':'completed', 'command':1}
            print(json.dumps({'event':'rl10_runtime_transport', 'state':mode, 'command':1}), flush=True)

        with ThreadPoolExecutor(max_workers=1) as pool:
            witness = pool.submit(drain)
            try:
                result = subprocess.run([*command[:4], '--config-cow-maintained-job', deployment, command[-1],
                                        str(owner.fileno()), str(runtime.pid)], pass_fds=(owner.fileno(),), timeout=360)
                assert result.returncode == (75 if mode == 'pending' else 0), 'T11 expected explicit maintenance outcome'
                witness.result(timeout=5)
            finally:
                adapter.shutdown(2)
