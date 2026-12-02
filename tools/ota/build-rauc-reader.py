#!/usr/bin/env python3
"""Build the read-only private-API bridge against an existing pinned host RAUC."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def build(tool_json, output):
    tool_json = tool_json.resolve(strict=True)
    metadata = json.loads(tool_json.read_text())
    lock = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    if metadata['source'] != lock or sha(metadata['tool']) != metadata['tool_sha256'] or sha(metadata['source_archive']) != lock['sha256']:
        raise ValueError('RAUC source/tool differs from pinned provenance')
    output = output.resolve()
    if Path('/var/tmp') not in output.parents:
        raise ValueError('output must be a new /var/tmp lab directory')
    output.mkdir(mode=0o700)
    prefix = tool_json.parent
    source = prefix / 'sources' / ('rauc-' + lock['commit'])
    upstream_build = Path(metadata['tool']).parent
    library = upstream_build / 'librauc.a'
    bridge = REPO / 'tools/ota/rauc-verify-reader.c'
    library_hash = sha(library)
    environment = dict(os.environ); environment.update(metadata['environment']); environment['LC_ALL'] = 'C'
    packages = ['gio-unix-2.0', 'json-glib-1.0', 'openssl']
    cflags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', *packages], env=environment, text=True, timeout=10))
    link = shlex.split(subprocess.check_output(['pkg-config', '--libs', *packages], env=environment, text=True, timeout=10))
    # Private pkg-config sysroot is for GLib only; OpenSSL dev is supplied by host.
    cflags = [flag for flag in cflags if not flag.endswith('/deps/usr/include')]
    command = ['cc', '-std=gnu11', '-D_GNU_SOURCE', '-D_FILE_OFFSET_BITS=64', '-O2', '-Wall', '-Wextra', '-Werror',
               '-ffunction-sections', '-fdata-sections', '-include', str(upstream_build / 'config.h'),
               '-I' + str(upstream_build), '-I' + str(source / 'include'), *cflags,
               str(bridge), str(library), '-Wl,--gc-sections', *link, '-o', str(output / 'sbk-edge-rauc-reader')]
    with (output / 'build.log').open('xb') as log:
        subprocess.run(command, env=environment, stdout=log, stderr=subprocess.STDOUT, timeout=60, check=True)
    if sha(library) != library_hash:
        raise ValueError('RAUC library changed during bridge build')
    result = {'source': lock, 'tool_json': str(tool_json), 'tool_sha256': metadata['tool_sha256'],
              'library_sha256': library_hash, 'bridge_source_sha256': sha(bridge), 'command': command,
              'reader': str(output / 'sbk-edge-rauc-reader'), 'reader_sha256': sha(output / 'sbk-edge-rauc-reader'),
              'environment': metadata['environment'], 'host_only': True}
    (output / 'reader.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({'reader': result['reader'], 'metadata': str(output / 'reader.json')}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tool-json', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    build(args.tool_json, args.output)
