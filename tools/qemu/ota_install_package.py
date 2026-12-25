"""Pinned module closure for signed install in the guest, never host modprobe."""
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tarfile
from ota_kernel_modules import REPO, sha, parse_modinfo, dependency_order


def prepare_install_modules(output, packages, release, host, *, ipsec_lab=False):
    policy = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['qemu_linux_install_lab']
    if not policy['lab_only'] or release != policy['kernel_release'] or len(packages) != 2:
        raise ValueError('locked install kernel policy')
    root = output / 'install-modules'; root.mkdir(mode=0o700)
    selected = {'dm-verity.ko.zst', 'dm-bufio.ko.zst', 'reed_solomon.ko.zst', 'rtc-pl031.ko.zst'}
    required = policy['required_modules']
    if ipsec_lab:
        selected |= {'veth.ko.zst', 'xfrm_user.ko.zst', 'xfrm_algo.ko.zst', 'esp4.ko.zst'}
        required = [*required, 'veth', 'xfrm_user', 'esp4']
    compressed, builtins, records = [], set(), []
    for number, (package, locked) in enumerate(zip(packages, policy['packages'], strict=True)):
        snapshot = root / locked['name']
        fd = os.open(package, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
        with os.fdopen(fd, 'rb') as source, snapshot.open('xb') as target:
            stamp = os.fstat(source.fileno())
            if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or stamp.st_size != locked['bytes']:
                raise ValueError('kernel module package shape')
            count = 0
            while chunk := source.read(64 * 1024):
                count += len(chunk)
                if count > locked['bytes']: raise ValueError('kernel package grew')
                target.write(chunk)
        if count != locked['bytes'] or sha(snapshot) != locked['sha256']: raise ValueError('kernel module checksum')
        records.append(locked)
        child = subprocess.Popen(['dpkg-deb', '--fsys-tarfile', str(snapshot)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            with tarfile.open(fileobj=child.stdout, mode='r|') as archive:
                for member in archive:
                    path = Path(member.name)
                    if path.is_absolute() or '..' in path.parts: raise ValueError('kernel archive path')
                    if not str(path).startswith('lib/modules/' + release + '/'): continue
                    if path.name == 'modules.builtin':
                        if not member.isfile() or not 0 < member.size <= 1024 * 1024: raise ValueError('builtin list size')
                        text = archive.extractfile(member).read().decode('ascii')
                        builtins.update(Path(line).name.removesuffix('.ko').replace('-', '_') for line in text.splitlines())
                    elif path.name in selected:
                        if not member.isfile() or not 0 < member.size <= 8 * 1024 * 1024 or len(compressed) >= 8:
                            raise ValueError('module archive bounds')
                        destination = root / (str(number) + '-' + path.name)
                        with archive.extractfile(member) as source, destination.open('xb') as target:
                            shutil.copyfileobj(source, target, 64 * 1024)
                        if destination.stat().st_size != member.size: raise ValueError('module length')
                        compressed.append(destination)
            if child.wait(timeout=10): raise ValueError('kernel archive failed')
        finally:
            if child.poll() is None: child.kill()
            child.wait(timeout=3); child.stdout.close(); child.stderr.close()
    modules = {name: {'name': name, 'depends': [], 'builtin': True} for name in builtins}
    executable = host / 'usr/bin/zstd'; readelf = shutil.which('readelf')
    if not executable.is_file() or not readelf: raise ValueError('module tools unavailable')
    for compressed_file in compressed:
        binary = compressed_file.with_suffix('')
        with binary.open('xb') as stream:
            subprocess.run([str(executable), '-d', '-c', str(compressed_file)], stdout=stream, stderr=subprocess.PIPE, check=True, timeout=15)
        if not 20 <= binary.stat().st_size <= 8 * 1024 * 1024: raise ValueError('module binary size')
        with binary.open('rb') as stream: header = stream.read(20)
        if header[:6] != b'\x7fELF\x02\x01' or header[18:20] != b'\xb7\x00': raise ValueError('module ABI')
        text = subprocess.check_output([readelf, '-p', '.modinfo', str(binary)], text=True, timeout=10, env=dict(os.environ, LC_ALL='C'))
        name, depends = parse_modinfo(text, release)
        if name in modules: raise ValueError('duplicate or builtin module')
        modules[name] = {'name': name, 'depends': depends, 'file': str(binary), 'sha256': sha(binary), 'builtin': False}
    order = dependency_order(modules, required)
    return {'policy': policy, 'modules': [modules[name] for name in order if not modules[name]['builtin']],
            'builtins': [name for name in order if modules[name]['builtin']], 'packages': records}
