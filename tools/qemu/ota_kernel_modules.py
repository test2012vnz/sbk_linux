"""Package the locked QEMU kernel's MTD module closure; no host module loading."""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tarfile

REPO = Path(__file__).resolve().parents[2]
MODULE_ID = re.compile(r'[A-Za-z0-9_-]+')


def sha(path):
    with path.open('rb') as source: return hashlib.file_digest(source, 'sha256').hexdigest()


def parse_modinfo(text, release):
    selected = {}
    if len(text) > 256 * 1024: raise ValueError('module metadata size')
    for line in text.splitlines():
        if ']' not in line: continue
        key, equal, value = line.partition(']')[2].strip().partition('=')
        if equal and key in ('name', 'depends', 'vermagic'):
            if key in selected: raise ValueError('duplicate module metadata')
            selected[key] = value
    if selected.keys() != {'name', 'depends', 'vermagic'}: raise ValueError('missing module metadata')
    name, depends, version = (selected[key] for key in ('name', 'depends', 'vermagic'))
    dependencies = depends.split(',') if depends else []
    if not MODULE_ID.fullmatch(name) or len(name) > 64 or len(dependencies) > 32 or len(set(dependencies)) != len(dependencies):
        raise ValueError('module identity/dependency bounds')
    if any(not MODULE_ID.fullmatch(key) or len(key) > 64 for key in dependencies) or not version.startswith(release + ' '):
        raise ValueError('module dependency/kernel mismatch')
    name = name.replace('-', '_'); dependencies = [value.replace('-', '_') for value in dependencies]
    if len(set(dependencies)) != len(dependencies): raise ValueError('duplicate normalized module dependency')
    return name, dependencies


def dependency_order(modules, required):
    result, visiting, complete = [], set(), set()
    if not 0 < len(required) <= 16: raise ValueError('required module bounds')
    def visit(name):
        if name in complete: return
        if name in visiting or name not in modules: raise ValueError('module dependency cycle/missing module: ' + name)
        visiting.add(name)
        for dependency in modules[name]['depends']: visit(dependency)
        visiting.remove(name); complete.add(name); result.append(name)
        if len(result) > 128: raise ValueError('module closure bounds')
    for name in required: visit(name)
    return result


def prepare_mtd(output, package, kernel_release, host):
    policy = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['qemu_linux_mtd_lab']
    if not policy['lab_only'] or kernel_release != policy['kernel_release']: raise ValueError('locked MTD kernel policy')
    private = output / 'mtd-modules'; private.mkdir(mode=0o700)
    snapshot = private / 'input.deb'
    descriptor = os.open(package, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    with os.fdopen(descriptor, 'rb') as source, snapshot.open('xb') as target:
        stamp = os.fstat(source.fileno())
        if not stat.S_ISREG(stamp.st_mode) or stamp.st_nlink != 1 or stamp.st_size != policy['bytes']: raise ValueError('MTD package shape')
        count = 0
        while chunk := source.read(64 * 1024):
            count += len(chunk)
            if count > policy['bytes']: raise ValueError('MTD package grew')
            target.write(chunk)
    if count != policy['bytes'] or sha(snapshot) != policy['sha256']: raise ValueError('MTD package checksum')
    root = private / 'compressed'; root.mkdir(mode=0o700)
    prefix = f'lib/modules/{kernel_release}/kernel/drivers/mtd/'
    child = subprocess.Popen(['dpkg-deb', '--fsys-tarfile', str(snapshot)], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    compressed = []; extracted = 0
    try:
        with tarfile.open(fileobj=child.stdout, mode='r|') as archive:
            for member in archive:
                relative = Path(member.name)
                if relative.is_absolute() or '..' in relative.parts: raise ValueError('module archive path')
                normalized = str(relative)
                if not normalized.startswith(prefix) or not normalized.endswith('.ko.zst'): continue
                extracted += member.size
                if not member.isfile() or not 0 < member.size <= 8 * 1024 * 1024 or extracted > 64 * 1024 * 1024 or len(compressed) >= 256:
                    raise ValueError('module archive bounds')
                target = root / relative; target.parent.mkdir(parents=True, exist_ok=True)
                with archive.extractfile(member) as source, target.open('xb') as destination:
                    shutil.copyfileobj(source, destination, 64 * 1024)
                if target.stat().st_size != member.size: raise ValueError('module archive length')
                compressed.append(target)
        if child.wait(timeout=10): raise ValueError('module package extraction failed')
    finally:
        if child.poll() is None: child.kill()
        child.wait(timeout=3); child.stdout.close(); child.stderr.close()
    executable = host / 'usr/bin/zstd'; readelf = shutil.which('readelf')
    if not executable.is_file() or not readelf: raise ValueError('module preparation tools unavailable')
    binaries = private / 'binaries'; binaries.mkdir(mode=0o700); modules = {}
    for source in compressed:
        destination = binaries / source.name.removesuffix('.zst')
        with destination.open('xb') as stream:
            subprocess.run([str(executable), '-d', '-c', str(source)], stdout=stream, stderr=subprocess.PIPE, check=True, timeout=15)
        if not 20 <= destination.stat().st_size <= 8 * 1024 * 1024: raise ValueError('decompressed module bounds')
        with destination.open('rb') as stream: header = stream.read(20)
        if header[:6] != b'\x7fELF\x02\x01' or header[18:20] != b'\xb7\x00': raise ValueError('module ELF ABI')
        text = subprocess.check_output([readelf, '-p', '.modinfo', str(destination)], env=dict(os.environ, LC_ALL='C'), timeout=10, text=True)
        name, depends = parse_modinfo(text, kernel_release)
        if name in modules: raise ValueError('duplicate module name')
        modules[name] = {'name': name, 'depends': depends, 'file': str(destination), 'sha256': sha(destination)}
    order = dependency_order(modules, policy['required_modules'])
    return {'policy': policy, 'modules': [modules[name] for name in order], 'readelf': str(Path(readelf).resolve()),
        'readelf_sha256': sha(Path(readelf).resolve())}
