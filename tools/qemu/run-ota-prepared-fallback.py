#!/usr/bin/env python3
"""Run one fresh post-confirm cohort from its private, sealed host sources."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import stat
import sys
import time


DISK_BYTES = {'boot': 16*1024**2, 'A': 256*1024**2, 'B': 256*1024**2,
              'journal': 64*1024**2, 'payload': 512*1024**2}


def validate_prepared(output, prepared, hash_file):
    """Reject host devices/aliases before QEMU receives any writable path."""
    if [row['name'] for row in prepared['disks']] != list(DISK_BYTES): raise ValueError('fixed prepared disk topology')
    writable = {'A', 'B', 'journal'}
    for row in prepared['disks']:
        path = Path(row['file']); attributes = path.lstat()
        if (path.resolve() != path or path.parent != output or re.fullmatch('[A-Za-z0-9_.-]+', path.name) is None
                or not stat.S_ISREG(attributes.st_mode) or attributes.st_nlink != 1
                or attributes.st_size != DISK_BYTES[row['name']]
                or type(row.get('readonly', True)) is not bool or row.get('readonly', True) != (row['name'] not in writable)):
            raise ValueError('regular private prepared disk/size/mode required')
    envstore = Path(prepared['envstore']); attributes = envstore.lstat()
    if (envstore.resolve() != envstore or envstore.parent != output or re.fullmatch('[A-Za-z0-9_.-]+', envstore.name) is None
            or not stat.S_ISREG(attributes.st_mode)
            or attributes.st_nlink != 1 or attributes.st_size != 64*1024**2):
        raise ValueError('regular private NOR image required')
    qemu = Path(prepared['qemu']); qemu_root = qemu.parents[2]
    if qemu_root.resolve().parent != output or qemu_root.name != 'host': raise ValueError('prepared private QEMU runtime')
    runtime = {str(qemu): hash_file(qemu, 128*1024**2),
               prepared['firmware']: hash_file(Path(prepared['firmware']), 64*1024**2)}
    if runtime[prepared['firmware']] != prepared['firmware_sha256']: raise ValueError('prepared firmware changed')
    for row in prepared['disks']:
        if hash_file(Path(row['file']), DISK_BYTES[row['name']]) != row['initial_sha256']:
            raise ValueError('prepared initial disk changed')
    return qemu_root, runtime


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args(); output = args.output
    if (not sys.flags.isolated or not sys.dont_write_bytecode or not output.is_absolute()
            or output.resolve() != output or output.parent != Path('/var/tmp')
            or re.fullmatch('sbk-edge-[A-Za-z0-9_.-]+', output.name) is None
            or Path(__file__).resolve().parents[2] != output/'source-tree'):
        raise ValueError('isolated Python and the exact prepared source-tree are required')
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from ota_frozen_harness import verify, read_regular, hash_regular, object_pairs
    seal = verify(output)
    prepared = json.loads(read_regular(output/'inputs.json', 1024*1024), object_pairs_hook=object_pairs)
    if (prepared.get('generation_fallback') is not True or prepared.get('generation_preconfirm', False) is not False
            or any(output.glob('fallback-boot-*.json')) or (output/'report.json').exists()):
        raise ValueError('fresh prepared post-confirm cohort required; never resume a failed run')
    # The ordinary prepare() records exactly these two QEMU runtime roots.
    qemu_root, runtime = validate_prepared(output, prepared, hash_regular)
    prepared['environment'] = dict(os.environ, LD_LIBRARY_PATH=str(qemu_root/'usr/lib/x86_64-linux-gnu')+':'+str(qemu_root/'lib/x86_64-linux-gnu'))
    driver_path = Path(__file__).resolve().with_name('run-ota-signed-install-lab.py')
    spec = importlib.util.spec_from_file_location('frozen_signed_driver', driver_path)
    driver = importlib.util.module_from_spec(spec); spec.loader.exec_module(driver)
    from ota_generation_fallback import finish_sequence
    with (output/'frozen-execution.json').open('x') as stream:
        stream.write(json.dumps(dict(format='sbk.edge.qemu.frozen-execution', version=1, seal=seal,
            python=sys.version, interpreter=sys.executable, source_root=str(output/'source-tree'), runtime_sha256=runtime))+'\n')
        stream.flush(); os.fsync(stream.fileno())
    def exercise(*positional, **keywords):
        verify(output)
        if any(hash_regular(Path(name), 128*1024**2) != value for name, value in runtime.items()):
            raise ValueError('frozen QEMU/firmware runtime changed')
        return driver.exercise(*positional, **keywords)
    started = time.monotonic()
    finish_sequence(output, prepared, exercise, started=started)
    verify(output)
    return 0


if __name__ == '__main__': sys.exit(main())
