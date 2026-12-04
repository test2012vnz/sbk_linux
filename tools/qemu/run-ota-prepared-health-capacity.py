#!/usr/bin/env python3
"""Run a fresh normal/cold-boot health-storage cohort from sealed sources."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import sys
import time


def check_execution_root(source, output, isolated, bytecode_disabled):
    if (not isolated or not bytecode_disabled or not output.is_absolute() or output.resolve()!=output
            or output.parent!=Path('/var/tmp') or re.fullmatch('sbk-edge-[A-Za-z0-9_.-]+',output.name) is None
            or source.resolve().parents[2]!=output/'source-tree'):
        raise ValueError('isolated Python and exact prepared health source-tree required')


def check_prepared_mode(output, prepared):
    if (prepared.get('generation_health_capacity') is not True or prepared.get('generation_fallback',False) is not False
            or prepared.get('generation_preconfirm',False) is not False or any(output.glob('generation-boot-*.json'))
            or (output/'report.json').exists() or (output/'frozen-execution.json').exists()):
        raise ValueError('fresh prepared standard health-capacity cohort required; never resume a failed run')


def load(path, name):
    spec=importlib.util.spec_from_file_location(name,path);module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
    return module


def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--output',type=Path,required=True)
    args=parser.parse_args();output=args.output;source=Path(__file__).resolve()
    check_execution_root(source,output,sys.flags.isolated,sys.dont_write_bytecode)
    sys.path.insert(0,str(source.parent))
    from ota_frozen_harness import verify,read_regular,hash_regular,object_pairs
    seal=verify(output);prepared=json.loads(read_regular(output/'inputs.json',1024*1024),object_pairs_hook=object_pairs)
    check_prepared_mode(output,prepared)
    validator=load(source.with_name('run-ota-prepared-fallback.py'),'sealed_generation_validator')
    qemu_root,runtime=validator.validate_prepared(output,prepared,hash_regular)
    prepared['environment']=dict(os.environ,LD_LIBRARY_PATH=str(qemu_root/'usr/lib/x86_64-linux-gnu')+':'+str(qemu_root/'lib/x86_64-linux-gnu'))
    driver=load(source.with_name('run-ota-signed-install-lab.py'),'sealed_health_driver')
    from ota_generation_lab import finish_sequence
    with (output/'frozen-execution.json').open('x') as stream:
        stream.write(json.dumps(dict(format='sbk.edge.qemu.frozen-execution',version=1,seal=seal,python=sys.version,
            interpreter=sys.executable,source_root=str(output/'source-tree'),runtime_sha256=runtime,
            health_capacity_scope='normal_install_confirm_cold_boot'))+'\n');stream.flush();os.fsync(stream.fileno())
    def exercise(*positional,**keywords):
        verify(output)
        if any(hash_regular(Path(name),128*1024**2)!=value for name,value in runtime.items()):
            raise ValueError('frozen QEMU/firmware runtime changed')
        return driver.exercise(*positional,**keywords)
    finish_sequence(output,prepared,exercise,started=time.monotonic());verify(output)
    return 0


if __name__=='__main__': sys.exit(main())
