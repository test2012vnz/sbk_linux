#!/usr/bin/env python3
"""Root provisioning for an explicitly selected development deployment tree."""

import fcntl
import json
import os
from pathlib import Path
import stat
import sys
import uuid
from contextlib import contextmanager


def require(value):
    if not value:
        raise ValueError("invalid provisioning input or existing deployment")


def read(path, limit=1024 * 1024):
    descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
    with os.fdopen(descriptor, "rb") as stream:
        info = os.fstat(stream.fileno())
        require(stat.S_ISREG(info.st_mode) and info.st_nlink == 1)
        data = stream.read(limit + 1)
    require(len(data) <= limit)
    return data


def sync(path):
    descriptor = os.open(path, os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def metadata(path, uid, gid, mode, directory=False):
    info = path.lstat()
    require((stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode) and info.st_nlink == 1)
            and info.st_uid == uid and info.st_gid == gid and stat.S_IMODE(info.st_mode) == mode)


@contextmanager
def parent_directory(root, relative):
    descriptor = os.open(root, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        for component in relative.parts:
            following = os.open(component, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC, dir_fd=descriptor)
            os.close(descriptor)
            descriptor = following
        yield descriptor
    finally:
        os.close(descriptor)


def recover_temporary(parent, name, uid):
    temporary = name + ".provision-new"
    try:
        info = os.stat(temporary, dir_fd=parent, follow_symlinks=False)
    except FileNotFoundError:
        return
    require(stat.S_ISREG(info.st_mode) and info.st_uid in (0, uid) and info.st_nlink <= 2)
    if info.st_nlink == 2:
        published = os.stat(name, dir_fd=parent, follow_symlinks=False)
        require(published.st_ino == info.st_ino and published.st_dev == info.st_dev)
    os.unlink(temporary, dir_fd=parent)
    os.fsync(parent)


def create(parent, name, data, uid, gid, mode):
    temporary = name + ".provision-new"
    descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600, dir_fd=parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fchown(stream.fileno(), uid, gid)
            os.fchmod(stream.fileno(), mode)
            os.fsync(stream.fileno())
        # link is no-replace; a concurrent file can never be overwritten.
        os.link(temporary, name, src_dir_fd=parent, dst_dir_fd=parent, follow_symlinks=False)
        os.unlink(temporary, dir_fd=parent)
        os.fsync(parent)
    finally:
        try:
            os.unlink(temporary, dir_fd=parent)
        except FileNotFoundError:
            pass


def provision(manifest):
    require(os.geteuid() == 0 and type(manifest.get("schema_version")) is int and manifest["schema_version"] == 1)
    root = Path(manifest["root"])
    require(root.is_absolute() and root != Path("/") and root == Path(os.path.normpath(root)))
    # Reject symlinks in every ancestor before touching the deployment.
    for parent in (*reversed(root.parents), root):
        require(stat.S_ISDIR(parent.lstat().st_mode) and not parent.is_symlink())
    metadata(root, 0, 0, 0o755, True)
    lock = os.open(root / ".provision.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC, 0o600)
    try:
        metadata(root / ".provision.lock", 0, 0, 0o600)
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        entries = manifest["entries"]
        require(isinstance(entries, list) and len(entries) <= 128)
        seen = set()
        for entry in entries:
            relative = Path(entry["path"])
            require(not relative.is_absolute() and relative.parts and str(relative) == entry["path"] and
                    all(part not in (".", "..") for part in relative.parts) and not relative.name.endswith(".provision-new"))
            require(str(relative) not in seen and relative.parts[0] not in (".provision.lock", "identity.json"))
            seen.add(str(relative))
            uid, gid, mode = (entry[key] for key in ("uid", "gid", "mode"))
            require(all(type(value) is int and 0 <= value <= 2147483647 for value in (uid, gid)))
            with parent_directory(root, relative.parent) as parent:
                path = Path(f"/proc/self/fd/{parent}") / relative.name
                if entry["kind"] == "directory":
                    require(mode in (0o700, 0o750, 0o755))
                    if not path.exists():
                        os.mkdir(relative.name, mode=0o700, dir_fd=parent)
                        directory = os.open(relative.name, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC, dir_fd=parent)
                        try:
                            os.fchown(directory, uid, gid)
                            os.fchmod(directory, mode)
                            os.fsync(directory)
                        finally:
                            os.close(directory)
                        os.fsync(parent)
                    metadata(path, uid, gid, mode, True)
                else:
                    require(entry["kind"] == "file" and mode in (0o600, 0o640, 0o644))
                    require(entry["policy"] in ("preserve", "immutable"))
                    data = read(Path(entry["source"]))
                    recover_temporary(parent, relative.name, uid)
                    if not path.exists():
                        create(parent, relative.name, data, uid, gid, mode)
                    metadata(path, uid, gid, mode)
                    existing = read(path)
                    if entry["policy"] == "immutable":
                        require(existing == data)
        with parent_directory(root, Path(".")) as parent:
            identity = Path(f"/proc/self/fd/{parent}/identity.json")
            recover_temporary(parent, "identity.json", 0)
            if not identity.exists():
                create(parent, "identity.json", (json.dumps({"schema_version": 1, "device_id": uuid.uuid4().hex}) + "\n").encode(), 0, 0, 0o600)
            metadata(identity, 0, 0, 0o600)
            value = json.loads(read(identity, 256))
        require(value["schema_version"] == 1 and uuid.UUID(hex=value["device_id"]).hex == value["device_id"] and int(value["device_id"], 16) != 0)
        return {"event": "provisioned", "schema_version": 1}
    finally:
        os.close(lock)


if __name__ == "__main__":
    try:
        require(len(sys.argv) == 2)
        print(json.dumps(provision(json.loads(read(Path(sys.argv[1]), 64 * 1024)))))
    except (OSError, ValueError, KeyError, TypeError):
        sys.exit("Provisioning failed; deployment remains unavailable until reviewed/recovered")
