#!/usr/bin/env python3
"""Bounded host release-reader pipeline. Read evidence, never install authority."""
import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import resource
import selectors
import signal
import stat
import subprocess
import tempfile
import time

REPO = Path(__file__).resolve().parents[2]
MANIFEST_LIMIT = 128 * 1024
BUNDLE_LIMIT = 512 * 1024 * 1024
HORUS_BENCH = 'sbk.edge.horus-r1.ota-bench'
LIBC = ctypes.CDLL(None, use_errno=True)


class Rejected(ValueError):
    pass


def sha_path(path):
    digest = hashlib.sha256()
    with Path(path).open('rb') as stream:
        for block in iter(lambda: stream.read(64 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def bounded_run(args, environment, deadline, limit, pass_fds=()):
    """Drain both pipes concurrently, enforce limits before retaining each block."""
    def child_limits():
        if LIBC.prctl(38, 1, 0, 0, 0):  # PR_SET_NO_NEW_PRIVS
            raise OSError(ctypes.get_errno(), 'no_new_privs')
        resource.setrlimit(resource.RLIMIT_AS, (96 * 1024 * 1024,) * 2)
        resource.setrlimit(resource.RLIMIT_CPU, (15, 15))
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))

    if time.monotonic() >= deadline:
        raise Rejected('deadline')
    # This host tool is deliberately single-threaded; no preexec hook in services.
    child = subprocess.Popen([str(a) for a in args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, env=environment, pass_fds=pass_fds,
                             start_new_session=True, preexec_fn=child_limits)
    output = [bytearray(), bytearray()]
    try:
        with selectors.DefaultSelector() as selector:
            for index, stream in enumerate((child.stdout, child.stderr)):
                selector.register(stream, selectors.EVENT_READ, index)
            while selector.get_map():
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise Rejected('deadline')
                for key, _ in selector.select(min(remaining, 0.1)):
                    block = os.read(key.fileobj.fileno(), 8192)
                    if not block:
                        selector.unregister(key.fileobj)
                    elif len(output[key.data]) + len(block) > (limit if key.data == 0 else 16 * 1024):
                        raise Rejected('child_output_limit')
                    else:
                        output[key.data].extend(block)
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise Rejected('deadline')
        try:
            code = child.wait(timeout=remaining)
        except subprocess.TimeoutExpired as error:
            raise Rejected('deadline') from error
        if code:
            # Raw child error text can contain signed/caller strings; do not echo.
            raise Rejected('child_exit_' + str(code))
        return bytes(output[0])
    finally:
        try:
            os.killpg(child.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        child.wait(timeout=3)
        child.stdout.close(); child.stderr.close()


def identity(fd):
    st = os.fstat(fd)
    return (st.st_dev, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns, st.st_mode, st.st_nlink, st.st_uid)


def open_private(path, maximum):
    fd = os.open(path, os.O_RDONLY | os.O_CLOEXEC | os.O_NOFOLLOW | os.O_NONBLOCK)
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode) or st.st_uid != os.geteuid() or st.st_nlink != 1 or st.st_mode & 0o077 or not 0 < st.st_size <= maximum:
            raise Rejected('input_policy')
        return fd
    except BaseException:
        os.close(fd)
        raise


def sha_fd(fd, deadline):
    digest = hashlib.sha256(); offset = 0
    while True:
        if time.monotonic() >= deadline:
            raise Rejected('deadline')
        block = os.pread(fd, 64 * 1024, offset)
        if not block:
            return digest.hexdigest()
        digest.update(block); offset += len(block)
        if offset > BUNDLE_LIMIT:
            raise Rejected('input_grew')


def unique_json(data):
    def pairs(values):
        result = {}
        for name, value in values:
            if name in result:
                raise Rejected('duplicate_child_json')
            result[name] = value
        return result
    return json.loads(data, object_pairs_hook=pairs)


def verify(reader_json, probe, unsquashfs, bundle_path, keyring_path, expected_compatible, timeout=30):
    if not 0 < timeout <= 60 or not re.fullmatch(r'[a-z0-9][a-z0-9_.-]{0,63}', expected_compatible):
        raise Rejected('reader_policy')
    deadline = time.monotonic() + timeout
    metadata = unique_json(Path(reader_json).read_bytes())
    locked = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['rauc']
    if metadata['source'] != locked or sha_path(metadata['reader']) != metadata['reader_sha256'] or sha_path(REPO / 'tools/ota/rauc-verify-reader.c') != metadata['bridge_source_sha256']:
        raise Rejected('reader_provenance')
    # These executable paths/keyring are trusted lab operator inputs, never bundle metadata.
    probe = Path(probe).resolve(strict=True); unsquashfs = Path(unsquashfs).resolve(strict=True)
    environment = {'PATH': '/usr/bin:/bin', 'LANG': 'C', 'LC_ALL': 'C'}
    environment['LD_LIBRARY_PATH'] = metadata['environment']['LD_LIBRARY_PATH']
    bundle_fd = open_private(bundle_path, BUNDLE_LIMIT)
    try:
        key_fd = open_private(keyring_path, 64 * 1024)
        try:
            before, key_before = identity(bundle_fd), identity(key_fd)
            bundle_hash, key_hash = sha_fd(bundle_fd, deadline), sha_fd(key_fd, deadline)
            signed = unique_json(bounded_run([metadata['reader'], bundle_fd, key_fd], environment, deadline, 4096, (bundle_fd, key_fd)))
            fields = {'protocol', 'manifest_sha256', 'rauc_manifest_sha256', 'compatible', 'version', 'valid_from_utc_ms', 'valid_until_utc_ms'}
            horus = signed.get('compatible') == HORUS_BENCH
            payload_fields = {'target_bootname', 'fit_sha256', 'fit_bytes', 'rootfs_sha256', 'rootfs_bytes'} if horus else set()
            if set(signed) != fields | payload_fields or signed['protocol'] != ('sbk.edge.rauc-reader.v3' if horus else 'sbk.edge.rauc-reader.v2'):
                raise Rejected('reader_protocol')
            if horus and (signed['target_bootname'] not in ('A', 'B') or any(
                    type(signed[name + '_bytes']) is not int or not 0 < signed[name + '_bytes'] <= limit * 1024 * 1024 or
                    not isinstance(signed[name + '_sha256'], str) or not re.fullmatch('[0-9a-f]{64}', signed[name + '_sha256'])
                    for name, limit in (('fit', 24), ('rootfs', 32)))):
                raise Rejected('reader_protocol')
            if any(type(signed[name]) is not int for name in ('valid_from_utc_ms', 'valid_until_utc_ms')) or not signed['valid_from_utc_ms'] <= time.time_ns() // 1000000 < signed['valid_until_utc_ms']:
                raise Rejected('certificate_time')
            for name in ('manifest_sha256', 'rauc_manifest_sha256'):
                if not isinstance(signed[name], str) or not re.fullmatch('[0-9a-f]{64}', signed[name]):
                    raise Rejected('signed_hash')
            if signed['compatible'] != expected_compatible:
                raise Rejected('platform_mismatch')
            product = bounded_run([unsquashfs, '-cat', '-strict-errors', '-no-progress', '-no-wildcards',
                                   '-p', '1', '-da', '4', '-fr', '4', '/proc/self/fd/' + str(bundle_fd), 'sbk-release.json'],
                                  environment, deadline, MANIFEST_LIMIT, (bundle_fd,))
            if hashlib.sha256(product).hexdigest() != signed['manifest_sha256']:
                raise Rejected('product_hash_mismatch')
            with tempfile.TemporaryDirectory(prefix='sbk-release-read-', dir='/var/tmp') as temporary:
                path = Path(temporary) / 'manifest.json'
                descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                with os.fdopen(descriptor, 'wb') as stream:
                    stream.write(product)
                parsed = unique_json(bounded_run([probe, path], environment, deadline, 4096))
            if parsed.get('metadata_only') is not True or any(parsed.get(key) != signed[signed_key] for key, signed_key in
                    (('sha256', 'manifest_sha256'), ('compatible', 'compatible'), ('version', 'version'))):
                raise Rejected('product_metadata_mismatch')
            final_hash, final_key_hash = sha_fd(bundle_fd, deadline), sha_fd(key_fd, deadline)
            if (before != identity(bundle_fd) or key_before != identity(key_fd) or
                    bundle_hash != final_hash or key_hash != final_key_hash):
                raise Rejected('input_changed')
            probe_hash, squash_hash = sha_path(probe), sha_path(unsquashfs)
            if time.monotonic() >= deadline:
                raise Rejected('deadline')
            if not signed['valid_from_utc_ms'] <= time.time_ns() // 1000000 < signed['valid_until_utc_ms']:
                raise Rejected('certificate_time')
            return {'protocol': 'sbk.edge.release-read-evidence.v1', 'metadata_only': True,
                    'bundle_sha256': bundle_hash, 'bundle_bytes': before[2], 'keyring_sha256': key_hash,
                    'rauc_manifest_sha256': signed['rauc_manifest_sha256'], 'product': parsed,
                    'reader_sha256': metadata['reader_sha256'], 'probe_sha256': probe_hash,
                    'unsquashfs_sha256': squash_hash, 'install_authority': False,
                    **({'horus_payloads': {name: signed[name] for name in sorted(payload_fields)}} if horus else {})}
        finally:
            os.close(key_fd)
    finally:
        os.close(bundle_fd)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('reader-json', 'probe', 'unsquashfs', 'bundle', 'keyring'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--compatible', required=True)
    parser.add_argument('--timeout', type=float, default=30)
    args = parser.parse_args()
    try:
        print(json.dumps(verify(args.reader_json, args.probe, args.unsquashfs, args.bundle, args.keyring, args.compatible, args.timeout), sort_keys=True))
    except (ValueError, OSError, KeyError, TypeError) as error:
        print(json.dumps({'rejected': str(error) if isinstance(error, Rejected) else 'input_or_tool_error'}))
        raise SystemExit(2)
