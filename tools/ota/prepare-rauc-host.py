#!/usr/bin/env python3
"""Build locked RAUC bundle tools in a fresh isolated prefix; no system install."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tarfile
import urllib.request

REPO = Path(__file__).resolve().parents[2]


def sha(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    return digest.hexdigest()


def prepare(output):
    output = output.resolve()
    if not (Path('/var/tmp') in output.parents or (REPO / 'build').resolve() in output.parents):
        raise ValueError('output must be a fresh lab directory under /var/tmp or repository build')
    output.mkdir(mode=0o700)  # No recursive delete, reuse or overwrite of another build.
    lock = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    cache = REPO / '.cache/dependencies' / ('rauc-' + lock['version'] + '.tar.gz')
    if not cache.exists():
        temporary = output / 'source.download'
        with urllib.request.urlopen(lock['url'], timeout=60) as source, temporary.open('xb') as destination:
            total = 0
            while chunk := source.read(1024 * 1024):
                total += len(chunk)
                if total > 32 * 1024 * 1024:
                    raise ValueError('RAUC source archive exceeds tool limit')
                destination.write(chunk)
        if sha(temporary) != lock['sha256']:
            raise ValueError('RAUC source checksum mismatch')
        cache.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(temporary, cache)
    if sha(cache) != lock['sha256']:
        raise ValueError('RAUC source checksum mismatch')
    sources, debs, root, build = (output / name for name in ('sources', 'debs', 'deps', 'build'))
    for path in (sources, debs, root):
        path.mkdir(mode=0o700)
    with tarfile.open(cache, 'r:gz') as archive:
        members = archive.getmembers()
        if len(members) > 5000 or sum(m.size for m in members) > 64 * 1024 * 1024:
            raise ValueError('RAUC source extraction limit')
        archive.extractall(sources, members=members, filter='data')
    source = sources / ('rauc-' + lock['commit'])
    if not source.is_dir():
        raise ValueError('unexpected RAUC source root')
    logs = output / 'logs'; logs.mkdir(mode=0o700)
    env = dict(os.environ)

    def run(name, args, *, cwd=output, environment=None, timeout=180):
        with (logs / (name + '.log')).open('wb') as log:
            with subprocess.Popen([str(a) for a in args], cwd=cwd, env=environment or env,
                                  stdout=log, stderr=subprocess.STDOUT, start_new_session=True) as child:
                try:
                    code = child.wait(timeout=timeout)
                except BaseException:
                    os.killpg(child.pid, signal.SIGKILL); child.wait(timeout=3)
                    raise
        if code:
            raise RuntimeError(f'{name} failed ({code}); inspect {logs / (name + ".log")}')

    # apt-get download verifies archive hashes from the configured package index.
    # dpkg-deb extracts files only; no maintainer scripts/accounts/services run.
    packages = ['meson', 'python3-packaging', 'python3-pyparsing', 'libglib2.0-dev', 'libglib2.0-dev-bin', 'libglib2.0-0t64',
                'libjson-glib-dev', 'libjson-glib-1.0-0', 'libffi-dev', 'libffi8', 'libpcre2-dev', 'libpcre2-8-0', 'zlib1g-dev', 'zlib1g',
                'libmount-dev', 'libmount1', 'libblkid-dev', 'libblkid1', 'libselinux1-dev', 'libselinux1', 'libsepol-dev', 'libsepol2']
    run('download-dependencies', ['apt-get', 'download', *packages], cwd=debs)
    provenance = []
    for package in sorted(debs.glob('*.deb')):
        fields = subprocess.check_output(['dpkg-deb', '-f', str(package), 'Package', 'Version', 'Architecture'], text=True, timeout=10)
        provenance.append({'file': package.name, 'sha256': sha(package), 'fields': fields.strip()})
        run('extract-' + package.name, ['dpkg-deb', '-x', package, root])
    multiarch = subprocess.check_output(['cc', '-print-multiarch'], text=True, timeout=10).strip()
    if not multiarch or any(c not in 'abcdefghijklmnopqrstuvwxyz0123456789_-' for c in multiarch):
        raise ValueError('unsupported host compiler multiarch')
    env['PATH'] = str(root / 'usr/bin') + os.pathsep + env.get('PATH', '')
    env['PYTHONPATH'] = os.pathsep.join([str(root / 'usr/lib/python3/dist-packages'), str(root / 'usr/share/glib-2.0'), env.get('PYTHONPATH', '')])
    env['PKG_CONFIG_SYSROOT_DIR'] = str(root)
    env['PKG_CONFIG_PATH'] = os.pathsep.join([str(root / 'usr/lib' / multiarch / 'pkgconfig'), str(root / 'usr/lib/pkgconfig'), str(root / 'usr/share/pkgconfig')])
    env['LD_LIBRARY_PATH'] = str(root / 'usr/lib' / multiarch)
    options = ['--buildtype=release', '--wrap-mode=nodownload', '-Dservice=false', '-Dnetwork=false', '-Dstreaming=false',
               '-Dgpt=disabled', '-Dcomposefs=disabled', '-Dtests=false', '-Dhtmldocs=false', '-Dmanpages=false',
               '-Dpkcs11_engine=false', '-Dcreate=true', '-Djson=enabled']
    meson = root / 'usr/bin/meson'
    run('configure', [meson, 'setup', build, source, '--prefix=' + str(output / 'install'), *options], environment=env)
    run('build', ['ninja', '-C', build, '-j2'], environment=env)
    tool = build / 'rauc'
    version = subprocess.check_output([tool, '--version'], env=env, text=True, timeout=10).strip()
    if not version.startswith('rauc ' + lock['version']):
        raise ValueError('built RAUC version differs from lock')
    metadata = {'source': lock, 'source_archive': str(cache), 'packages': provenance, 'options': options,
                'tool': str(tool), 'tool_sha256': sha(tool), 'version': version,
                'environment': {name: env[name] for name in ('PATH', 'PYTHONPATH', 'PKG_CONFIG_SYSROOT_DIR', 'PKG_CONFIG_PATH', 'LD_LIBRARY_PATH')},
                'limits': 'Host bundle tools only; service/network/streaming disabled; not target daemon or install evidence.'}
    (output / 'rauc-tool.json').write_text(json.dumps(metadata, indent=2) + '\n')
    print(json.dumps({'version': version, 'tool': str(tool), 'metadata': str(output / 'rauc-tool.json')}))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    prepare(parser.parse_args().output)
