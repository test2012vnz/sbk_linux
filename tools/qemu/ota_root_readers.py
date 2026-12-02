"""Read-only NOR LAB reader declarations; no execution, admission or signature proof."""
import hashlib
import json
import os
from pathlib import Path
import stat
import struct

NOTE_TYPE = 0x53424B52
NOTE_OWNER = b'SBKEDGE\0'
FORMATS = ('sbk.edge.native-health-admission', 'sbk.edge.nor-guard-lab-intent',
           'sbk.edge.nor-guard-lab-receipt', 'sbk.edge.native-health-gc',
           'sbk.edge.nor-guard-lab-no-effect', 'uboot_signed_install')
MAX_DECLARATION = 4096
MAX_NOTES = 65536
MAX_ELF = 128 * 1024 * 1024  # Host debug ELF may be larger than the shipped helper.
HELPER = 'bin/rauc-health-owner-lab'


def _require(condition):
    if not condition:
        raise ValueError('Root journal reader declaration')


def _object(pairs):
    result = {}
    for key, value in pairs:
        _require(key not in result)
        result[key] = value
    return result


def _exact(value, fields):
    _require(type(value) is dict and set(value) == set(fields))


def _range(value):
    _exact(value, ('min', 'max'))
    _require(type(value['min']) is int and type(value['max']) is int
             and 1 <= value['min'] <= value['max'] <= 65535)


def parse_support(raw):
    _require(type(raw) is bytes and 0 < len(raw) <= MAX_DECLARATION and b'\0' not in raw)
    try:
        value = json.loads(raw.decode('utf-8'), object_pairs_hook=_object,
                           parse_constant=lambda _: _require(False))
    except (UnicodeError, ValueError, RecursionError) as error:
        raise ValueError('Root journal reader JSON') from error
    _exact(value, ('format', 'version', 'family', 'formats'))
    _require(value['format'] == 'sbk.edge.qemu.root-journal-support'
             and type(value['version']) is int and value['version'] == 1
             and value['family'] == 'sbk.edge.qemu.nor-journal')
    _require(type(value['formats']) is list and len(value['formats']) == len(FORMATS))
    seen = set()
    for item in value['formats']:
        _exact(item, ('id', 'read', 'write'))
        _require(type(item['id']) is str and item['id'] in FORMATS and item['id'] not in seen)
        seen.add(item['id'])
        _range(item['read'])
        if item['write'] is not None:
            _range(item['write'])
            _require(item['read']['min'] <= item['write']['min'] <= item['write']['max'] <= item['read']['max'])
    return value


def _note(read_at, size, machine):
    def read(offset, count):
        _require(0 <= offset <= size and 0 <= count <= size - offset)
        result = read_at(offset, count)
        _require(len(result) == count)
        return bytes(result)

    header = read(0, 64)
    _require(header[:7] == b'\x7fELF\x02\x01\x01')
    kind, arch, version = struct.unpack_from('<HHI', header, 16)
    _require(kind in (2, 3) and arch in (62, 183) and (machine is None or arch == machine) and version == 1)
    offset = struct.unpack_from('<Q', header, 32)[0]
    ehsize, phsize, count = struct.unpack_from('<HHH', header, 52)
    _require(ehsize == 64 and phsize == 56 and 1 <= count <= 128 and offset >= 64 and offset % 8 == 0)
    headers = read(offset, count * 56)
    found, total = None, 0
    for index in range(count):
        at = index * 56
        if struct.unpack_from('<I', headers, at)[0] != 4:
            continue
        start = struct.unpack_from('<Q', headers, at + 8)[0]
        length = struct.unpack_from('<Q', headers, at + 32)[0]
        _require(length <= MAX_NOTES - total and start % 4 == 0)
        total += length
        segment = read(start, length)
        cursor = 0
        while cursor < length:
            _require(length - cursor >= 12)
            names, body, note_type = struct.unpack_from('<III', segment, cursor)
            padded_name, padded_body = (names + 3) & ~3, (body + 3) & ~3
            _require(padded_name + padded_body <= length - cursor - 12)
            name = cursor + 12
            description = name + padded_name
            if names == 8 and segment[name:name + names] == NOTE_OWNER and note_type == NOTE_TYPE:
                _require(found is None and 0 < body <= MAX_DECLARATION)
                found = segment[description:description + body]
                parse_support(found)
            cursor = description + padded_body
    _require(found is not None)
    return found


def note_from_bytes(data, machine=None):
    _require(isinstance(data, (bytes, bytearray)) and len(data) <= MAX_ELF)
    return _note(lambda offset, count: data[offset:offset + count], len(data), machine)


def _fingerprint(info):
    return (info.st_dev, info.st_ino, info.st_mode, info.st_uid, info.st_gid,
            info.st_nlink, info.st_size, info.st_mtime_ns, info.st_ctime_ns)


def measure(path, machine=183):
    """Hash the same regular file descriptor that supplies the note, without running it.

    This is content measurement only. The caller must authenticate the image and
    its path/slot/ABI binding; a caller-provided file or JSON grants no authority.
    Note reads total <=64 KiB and the whole-file hash streams in 64 KiB chunks.
    """
    path = Path(path)
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        before = os.fstat(fd)
        _require(stat.S_ISREG(before.st_mode) and before.st_nlink == 1 and before.st_mode & 0o111
                 and not before.st_mode & 0o022 and 64 <= before.st_size <= MAX_ELF)
        raw = _note(lambda at, size: os.pread(fd, size, at), before.st_size, machine)
        digest, offset = hashlib.sha256(), 0
        while offset < before.st_size:
            block = os.pread(fd, min(65536, before.st_size - offset), offset)
            _require(block)
            digest.update(block)
            offset += len(block)
        _require(_fingerprint(before) == _fingerprint(os.fstat(fd))
                 == _fingerprint(os.stat(path, follow_symlinks=False)))
        return {'format': 'sbk.edge.qemu.root-reader-artifact', 'version': 1,
                'helper': {'path': HELPER, 'bytes': before.st_size, 'sha256': digest.hexdigest()},
                'note_sha256': hashlib.sha256(raw).hexdigest(), 'support': parse_support(raw)}
    finally:
        os.close(fd)
