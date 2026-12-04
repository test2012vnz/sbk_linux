"""Bounded private source snapshots for long-running QEMU host harnesses."""
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import re
import shutil
import stat
import zipfile

MAX_FILES = 2048
MAX_TOTAL_BYTES = 32*1024**2
MAX_FILE_BYTES = 6*1024**2
MAX_ZIP_BYTES = 16*1024**2
MAX_MANIFEST_BYTES = 640*1024
MANIFEST = 'SOURCES.sha256'
READY = '.ready.json'
FORMAT = 'sbk.edge.qemu.frozen-harness'


def need(value, message):
    if not value: raise ValueError(message)


def digest(raw): return hashlib.sha256(raw).hexdigest()


def object_pairs(rows):
    result = {}
    for name, value in rows:
        need(name not in result, 'duplicate snapshot metadata field'); result[name] = value
    return result


def hash_regular(path, maximum):
    """Hash large disk files with a bounded buffer and a pinned object/name."""
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        before = os.fstat(fd)
        need(stat.S_ISREG(before.st_mode) and before.st_nlink == 1 and 0 <= before.st_size <= maximum,
             'bounded regular runtime file')
        result = hashlib.sha256(); count = 0
        while True:
            raw = os.read(fd, min(65536, maximum+1-count))
            if not raw: break
            result.update(raw); count += len(raw); need(count <= maximum, 'runtime file grew past cap')
        after, named = os.fstat(fd), os.stat(path, follow_symlinks=False)
        stamp = lambda row: (row.st_dev, row.st_ino, row.st_mode, row.st_size, row.st_nlink,
                             row.st_mtime_ns, row.st_ctime_ns, row.st_uid, row.st_gid)
        need(count == before.st_size and stamp(before) == stamp(after) == stamp(named), 'runtime file changed')
        return result.hexdigest()
    finally: os.close(fd)


def read_regular(path, maximum):
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        before = os.fstat(fd)
        need(stat.S_ISREG(before.st_mode) and before.st_nlink == 1 and 0 <= before.st_size <= maximum,
             'bounded regular snapshot input')
        with os.fdopen(fd, 'rb', closefd=False) as stream: raw = stream.read(maximum+1)
        after, named = os.fstat(fd), os.stat(path, follow_symlinks=False)
        stamp = lambda row: (row.st_dev, row.st_ino, row.st_mode, row.st_size, row.st_nlink,
                             row.st_mtime_ns, row.st_ctime_ns, row.st_uid, row.st_gid)
        need(len(raw) == before.st_size and stamp(before) == stamp(after) == stamp(named), 'snapshot input changed')
        return raw
    finally: os.close(fd)


def safe_name(name):
    need(type(name) is str and 0 < len(name) <= 240 and re.fullmatch('[A-Za-z0-9_./-]+', name) is not None,
         'snapshot relative ASCII name')
    path = PurePosixPath(name)
    need(not path.is_absolute() and str(path) == name and not any(part in ('.', '..') for part in name.split('/'))
         and name not in (MANIFEST, READY), 'snapshot path escape/reserved name')
    return name


def parse_manifest(raw):
    need(0 < len(raw) <= MAX_MANIFEST_BYTES and raw.endswith(b'\n'), 'snapshot manifest bytes')
    rows = raw.decode('ascii').splitlines(); need(0 < len(rows) <= MAX_FILES, 'snapshot file count')
    result = {}
    for row in rows:
        match = re.fullmatch('([0-9a-f]{64})  (.+)', row)
        need(match is not None, 'snapshot manifest row')
        name = safe_name(match[2]); need(name not in result, 'duplicate snapshot name'); result[name] = match[1]
    need(not any(str(parent) in result for name in result for parent in PurePosixPath(name).parents if str(parent) != '.'),
         'snapshot file/directory collision')
    return result


def snapshot(output, repository, files):
    """Capture a fresh manifest/archive, then reserve and publish a ready tree."""
    output, repository = Path(output), Path(repository)
    need(output.is_absolute() and output.resolve() == output and output.is_dir()
         and repository.is_absolute() and repository.resolve() == repository, 'resolved snapshot roots')
    need(not (output/'sources.sha256').exists() and not (output/'source-overlay.zip').exists()
         and not (output/'source-tree').exists(), 'fresh snapshot outputs')
    paths = set(map(Path, files)); need(0 < len(paths) <= MAX_FILES, 'snapshot input file count')
    values = {}; total = 0
    for path in sorted(paths):
        need(path.is_absolute() and path.resolve() == path and path.is_relative_to(repository), 'snapshot source boundary')
        name = safe_name(str(path.relative_to(repository)))
        raw = read_regular(path, MAX_FILE_BYTES); total += len(raw)
        need(total <= MAX_TOTAL_BYTES, 'snapshot total bytes'); values[name] = raw
    manifest = ''.join(digest(raw)+'  '+name+'\n' for name, raw in values.items()).encode('ascii')
    parse_manifest(manifest)
    with (output/'sources.sha256').open('xb') as stream: stream.write(manifest); stream.flush(); os.fsync(stream.fileno())
    archive_path = output/'source-overlay.zip'
    with zipfile.ZipFile(archive_path, 'x', compression=zipfile.ZIP_DEFLATED) as archive:
        for name, raw in values.items(): archive.writestr(name, raw)
        archive.writestr(MANIFEST, manifest)
    need(archive_path.stat().st_size <= MAX_ZIP_BYTES, 'compressed snapshot cap')
    return publish(output)


def publish(output):
    output = Path(output)
    need(output.is_absolute() and output.resolve() == output and output.is_dir(), 'resolved private snapshot output')
    manifest = read_regular(output/'sources.sha256', MAX_MANIFEST_BYTES); expected = parse_manifest(manifest)
    raw_zip = read_regular(output/'source-overlay.zip', MAX_ZIP_BYTES)
    inputs = read_regular(output/'inputs.json', 1024*1024)
    with zipfile.ZipFile(io.BytesIO(raw_zip)) as archive:
        rows = archive.infolist(); names = [row.filename for row in rows]
        need(len(rows) == len(expected)+1 and len(set(names)) == len(rows)
             and set(names) == set(expected) | {MANIFEST}, 'closed snapshot archive')
        need(sum(row.file_size for row in rows) <= MAX_TOTAL_BYTES+MAX_MANIFEST_BYTES, 'expanded snapshot cap')
        for row in rows:
            kind = stat.S_IFMT(row.external_attr >> 16)
            need(kind in (0, stat.S_IFREG) and not row.is_dir() and not row.flag_bits & 1
                 and row.compress_type in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED)
                 and row.file_size <= (MAX_MANIFEST_BYTES if row.filename == MANIFEST else MAX_FILE_BYTES),
                 'snapshot archive member type/size')
        need(archive.read(MANIFEST) == manifest, 'archive manifest binding')
        target = output/'source-tree'
        target.mkdir(mode=0o700)  # Exclusive reservation: never replace an existing directory or symlink.
        identity = target.stat(); ready = False
        try:
            for name, value in expected.items():
                raw = archive.read(name); need(digest(raw) == value, 'snapshot member hash')
                path = target/name; path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
                with path.open('xb') as stream: stream.write(raw); stream.flush(); os.fsync(stream.fileno())
                path.chmod(0o400)
            with (target/MANIFEST).open('xb') as stream:
                stream.write(manifest); stream.flush(); os.fsync(stream.fileno())
            marker = dict(format=FORMAT, version=1, manifest_sha256=digest(manifest), archive_sha256=digest(raw_zip),
                          inputs_sha256=digest(inputs))
            # Fsync data and directory entries before publishing the ready marker.
            directories = [target]+[path for path in target.rglob('*') if path.is_dir()]
            for directory in sorted(directories, key=lambda path: len(path.parts), reverse=True):
                fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
                try: os.fsync(fd)
                finally: os.close(fd)
            with (target/READY).open('x') as stream:
                stream.write(json.dumps(marker, sort_keys=True)+'\n'); stream.flush(); os.fsync(stream.fileno())
            fd = os.open(target, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
            try: os.fsync(fd)
            finally: os.close(fd)
            ready = True
            return marker
        finally:
            if not ready:
                current = target.lstat()
                need(stat.S_ISDIR(current.st_mode) and (current.st_dev, current.st_ino) == (identity.st_dev, identity.st_ino)
                     and target.resolve().parent == output and shutil.rmtree.avoids_symlink_attacks, 'snapshot cleanup boundary')
                shutil.rmtree(target)


def verify(output):
    output = Path(output); target = output/'source-tree'
    need(output.is_absolute() and output.resolve() == output and target.resolve().parent == output
         and target.is_dir() and not target.is_symlink(), 'frozen snapshot root')
    raw = read_regular(output/'sources.sha256', MAX_MANIFEST_BYTES); expected = parse_manifest(raw)
    need(read_regular(target/MANIFEST, MAX_MANIFEST_BYTES) == raw, 'frozen manifest changed')
    marker = json.loads(read_regular(target/READY, 1024), object_pairs_hook=object_pairs)
    need(type(marker) is dict and set(marker) == {'format', 'version', 'manifest_sha256', 'archive_sha256', 'inputs_sha256'}
         and marker['format'] == FORMAT and type(marker['version']) is int and marker['version'] == 1
         and marker['manifest_sha256'] == digest(raw)
         and marker['archive_sha256'] == digest(read_regular(output/'source-overlay.zip', MAX_ZIP_BYTES))
         and marker['inputs_sha256'] == digest(read_regular(output/'inputs.json', 1024*1024)), 'snapshot seal changed')
    expected_dirs = {str(parent) for name in expected for parent in PurePosixPath(name).parents if str(parent) != '.'}
    found = set()
    for path in target.rglob('*'):
        name = str(path.relative_to(target)); attributes = path.lstat()
        if stat.S_ISDIR(attributes.st_mode): need(name in expected_dirs, 'unlisted snapshot directory'); continue
        need(name in expected or name in (MANIFEST, READY), 'unlisted snapshot file')
        need(stat.S_ISREG(attributes.st_mode) and attributes.st_nlink == 1, 'frozen file type/link')
        if name in expected:
            need(digest(read_regular(path, MAX_FILE_BYTES)) == expected[name], 'frozen file changed'); found.add(name)
    need(found == set(expected), 'missing frozen source')
    return marker
