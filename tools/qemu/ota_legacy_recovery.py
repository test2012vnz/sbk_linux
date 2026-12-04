"""Bounded LAB bootstrap for executing frozen legacy Owners, never admission."""
import ast
import gzip
import hashlib
import os
from pathlib import Path
import re
import stat
import tempfile

from ota_uboot_lab import boot_script

MAX_FILES = 64
MAX_ENTRIES = 128
MAX_FILE_BYTES = 6 * 1024 * 1024
MAX_ARCHIVE_BYTES = 8 * 1024 * 1024
MAX_COMPRESSED_BYTES = 4 * 1024 * 1024
INITRD_LEAF = 'legacy-initramfs.cpio.gz'


def integration_closure(starting, repository):
    """Resolve local test imports without executing modules or flattening paths."""
    repository = Path(repository)
    roots = (repository/'tests/integration', repository/'tests/qemu')
    pending = list(starting); found = set()
    require(len(pending) <= 48, 'integration entry-point cap')
    while pending:
        file = pending.pop()
        if file in found: continue
        require(file.parent in roots and file.resolve(strict=True) == file and file.suffix == '.py'
                and 0 < file.stat().st_size <= 512*1024, 'closed integration source')
        found.add(file)
        require(len(found) <= 48, 'integration closure cap')
        tree = ast.parse(file.read_text())
        imports = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import): imports.update(alias.name.split('.')[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom):
                require(node.level == 0, 'relative integration import unsupported')
                if node.module: imports.add(node.module.split('.')[0])
        for name in imports:
            local = [root/(name+'.py') for root in roots if (root/(name+'.py')).exists()]
            require(len(local) <= 1, 'ambiguous integration module '+name)
            if local and local[0] not in found: pending.append(local[0])
    return found


def require(condition, message):
    if not condition: raise ValueError(message)


def member_name(name):
    require(type(name) is str and 0 < len(name) <= 128
            and re.fullmatch(r'[A-Za-z0-9._-]+(?:/[A-Za-z0-9._-]+)*', name) is not None
            and len(name.split('/')) <= 8 and all(part not in ('.', '..') for part in name.split('/')),
            'closed initramfs member path')
    require(name != 'dev/console' and not name.startswith('dev/console/'), 'console is a fixed archive entry')
    return name


def _record(inode, name, mode, data=b'', *, device=(0, 0)):
    encoded = name.encode('ascii') + b'\0'
    fields = (inode, mode, 0, 0, 2 if stat.S_ISDIR(mode) else 1, 0, len(data),
              0, 0, device[0], device[1], len(encoded), 0)
    header = b'070701' + ''.join(f'{value:08x}' for value in fields).encode('ascii')
    result = header + encoded
    result += b'\0' * (-len(result) % 4)
    result += data
    return result + b'\0' * (-len(result) % 4)


def build_initramfs(destination, members, *, executable=frozenset()):
    """Serialize only regular files and fixed directories/console, publish once.

    Archive metadata is not proof of executable ABI or OTA authorization; the
    native runner must separately pin/check the actual ARM64 input closure.
    """
    destination = Path(destination)
    require(destination.is_absolute() and destination.parent.resolve(strict=True) == destination.parent
            and re.fullmatch(r'[A-Za-z0-9._-]{1,96}', destination.name) is not None,
            'resolved initramfs output directory')
    require(type(members) is dict and 0 < len(members) <= MAX_FILES, 'initramfs file count')
    require(type(executable) in (set, frozenset) and executable <= members.keys(), 'initramfs executable set')
    require({'init', 'bin/busybox'} <= members.keys(), 'init and busybox required')
    snapshot = {}
    for name, data in members.items():
        member_name(name)
        require(type(data) is bytes and len(data) <= MAX_FILE_BYTES, 'initramfs member byte cap')
        snapshot[name] = data
    directories = {'dev', 'proc', 'sys', 'newroot'}
    for name in snapshot:
        directories.update(str(parent) for parent in Path(name).parents if str(parent) != '.')
    require(not directories & snapshot.keys(), 'initramfs file/directory collision')
    require(len(directories) + len(snapshot) + 1 <= MAX_ENTRIES, 'initramfs total entry cap')
    require(sum(len(data) for data in snapshot.values()) + MAX_ENTRIES * 256 <= MAX_ARCHIVE_BYTES,
            'initramfs expanded byte cap')
    execute = executable | {'init', 'bin/busybox'}
    parts = []
    for inode, name in enumerate(sorted(directories, key=lambda item: (item.count('/'), item)), 1):
        parts.append(_record(inode, name, stat.S_IFDIR | 0o755))
    inode = len(parts) + 1
    parts.append(_record(inode, 'dev/console', stat.S_IFCHR | 0o600, device=(5, 1)))
    for inode, (name, data) in enumerate(sorted(snapshot.items()), inode + 1):
        parts.append(_record(inode, name, stat.S_IFREG | (0o755 if name in execute else 0o644), data))
    parts.append(_record(len(parts) + 1, 'TRAILER!!!', 0))
    raw = b''.join(parts)
    require(len(raw) <= MAX_ARCHIVE_BYTES, 'initramfs serialized byte cap')
    compressed = gzip.compress(raw, compresslevel=6, mtime=0)
    require(len(compressed) <= MAX_COMPRESSED_BYTES, 'initramfs compressed byte cap')
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(prefix='.' + destination.name + '.', suffix='.next',
                                         dir=destination.parent, delete=False) as stream:
            temporary = Path(stream.name)
            os.fchmod(stream.fileno(), 0o600)
            stream.write(compressed)
            stream.flush()
            os.fsync(stream.fileno())
        os.link(temporary, destination, follow_symlinks=False)
        descriptor = os.open(destination.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
        try: os.fsync(descriptor)
        finally: os.close(descriptor)
    finally:
        if temporary is not None: temporary.unlink()
    return dict(path=str(destination), sha256=hashlib.sha256(compressed).hexdigest(),
                compressed_bytes=len(compressed), expanded_bytes=len(raw), entries=len(parts) - 1,
                production_admission=False)


def legacy_boot_script():
    """A private boot policy overlay; ordinary/default boot script stays intact."""
    original = boot_script(paired_kernel=True, transient_scratch=True)
    anchor = 'booti ${kernel_addr_r} - ${fdtcontroladdr}'
    require(original.count(anchor) == 1, 'paired-kernel boot handoff changed')
    patched = original.replace(anchor, 'booti ${kernel_addr_r} ${ramdisk_addr_r}:${sbk_legacy_bytes} ${fdtcontroladdr}')
    # load changes fileaddr/filesize; restore their original values before any
    # saveenv. Hush locals hold this boot's initrd length, never NOR metadata.
    prologue = ('sbk_legacy_fileaddr=${fileaddr}\nsbk_legacy_filesize=${filesize}\n'
                'if load virtio 0:0 ${ramdisk_addr_r} /' + INITRD_LEAF + '; then\n'
                '  sbk_legacy_bytes=${filesize}\n'
                '  setenv fileaddr ${sbk_legacy_fileaddr}\n'
                '  setenv filesize ${sbk_legacy_filesize}\n')
    return prologue + patched + 'else\n  echo SBK_LEGACY_INITRD_FAILED\n  exit\nfi\n'
