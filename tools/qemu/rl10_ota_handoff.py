"""Pin an RL10 native staged artifact until the QEMU handoff copy is complete."""
from contextlib import ExitStack
import fcntl
import hashlib
import json
import os
import stat


def stamp(info):
    return (info.st_dev, info.st_ino, info.st_mode, info.st_uid, info.st_nlink, info.st_size,
            info.st_ctime_ns, info.st_mtime_ns)


def copy_ready(root, destination, release):
    if root.name not in ('https', 'web') or root.resolve() != root:
        raise ValueError('private RL10 HTTPS or Web staging path required')
    expected = {'format': 'sbk.edge.staged-artifact.v1', 'job': 'b' * 32,
                'sha256': release['bundle_sha256'], 'bytes': release['bundle_bytes']}
    canonical = (json.dumps(expected, sort_keys=True, separators=(',', ':')) + '\n').encode()
    if not 1 <= expected['bytes'] <= 64 * 1024 * 1024:
        raise ValueError('bounded signed B1 candidate required')
    opens = os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK
    with ExitStack() as stack:
        def owned_open(path, mode, parent=None, *, directory=False):
            fd = os.open(path, opens | (os.O_DIRECTORY if directory else 0), dir_fd=parent)
            stack.callback(os.close, fd)
            info = os.fstat(fd)
            if (stat.S_IMODE(info.st_mode) != mode or info.st_uid != os.geteuid() or
                    (not directory and (not stat.S_ISREG(info.st_mode) or info.st_nlink != 1))):
                raise ValueError('staging owner, file type or mode differs')
            return fd, info

        root_fd, _ = owned_open(root, 0o700, directory=True)
        lock, lock_info = owned_open('owner.lock', 0o600, root_fd)
        if lock_info.st_size != 0:
            raise ValueError('staging lock differs')
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        ready, _ = owned_open('ready', 0o700, root_fd, directory=True)
        if set(os.listdir(root_fd)) != {'owner.lock', 'ready'} or set(os.listdir(ready)) != {'identity.json', 'artifact.raucb'}:
            raise ValueError('expected exactly one committed staging artifact')
        metadata, meta_info = owned_open('identity.json', 0o600, ready)
        payload, payload_info = owned_open('artifact.raucb', 0o400, ready)
        if (meta_info.st_size != len(canonical) or os.read(metadata, len(canonical) + 1) != canonical or
                payload_info.st_size != expected['bytes']):
            raise ValueError('ready identity differs from the signed release')
        digest = hashlib.sha256()
        copied = 0
        created = False
        try:
            with destination.open('xb') as out:
                created = True
                while chunk := os.read(payload, 65536):
                    copied += len(chunk)
                    if copied > expected['bytes']:
                        raise ValueError('staged artifact grew during handoff')
                    out.write(chunk)
                    digest.update(chunk)
                if copied != expected['bytes'] or digest.hexdigest() != expected['sha256']:
                    raise ValueError('staged bytes differ from the signed release')
                out.flush()
                os.fsync(out.fileno())
            for fd, parent, path in ((root_fd, None, root), (lock, root_fd, 'owner.lock'),
                    (ready, root_fd, 'ready'), (metadata, ready, 'identity.json'), (payload, ready, 'artifact.raucb')):
                if stamp(os.fstat(fd)) != stamp(os.stat(path, dir_fd=parent, follow_symlinks=False)):
                    raise ValueError('protected staging name changed during handoff')
            if any(stamp(os.fstat(fd)) != stamp(before) for fd, before in ((metadata, meta_info), (payload, payload_info))):
                raise ValueError('protected staging content changed during handoff')
        except BaseException:
            if created:
                destination.unlink()
            raise
    return {'transport': root.name, 'identity': expected, 'pinned_staged_bytes': True}
