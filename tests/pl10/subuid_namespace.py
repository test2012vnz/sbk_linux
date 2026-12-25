"""Run a fixture in an isolated Linux user and network namespace with real per-service IDs."""

import ctypes
import os
import pwd
import signal
import subprocess
import sys


CLONE_NEWUSER = 0x10000000
CLONE_NEWNET = 0x40000000
MINIMUM_RANGE = 24000


def mapping(file, account):
    with open(file, encoding="utf-8") as rows:
        for row in rows:
            owner, start, count = row.rstrip().split(":")
            if owner in (account.pw_name, str(account.pw_uid)) and int(count) >= MINIMUM_RANGE:
                return [start, count]
    raise RuntimeError(f"{file} has no adequate range for {account.pw_name}")


def unshare(flags):
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.unshare(flags) != 0:
        raise OSError(ctypes.get_errno(), "unshare")


def main(args):
    if not args or os.geteuid() == 0:
        raise RuntimeError("run from the unprivileged VMware build account with a fixture command")
    account = pwd.getpwuid(os.getuid())
    uid_start, uid_count = mapping("/etc/subuid", account)
    gid_start, gid_count = mapping("/etc/subgid", account)
    ready_read, ready_write = os.pipe()
    map_read, map_write = os.pipe()
    child = os.fork()
    if child == 0:
        os.close(ready_read)
        os.close(map_write)
        try:
            unshare(CLONE_NEWUSER)
            os.write(ready_write, b"1")
            os.close(ready_write)
            if os.read(map_read, 1) != b"1":
                raise RuntimeError("UID/GID setup failed")
            os.close(map_read)
            os.setgroups([])
            os.setgid(0)
            os.setuid(0)
            unshare(CLONE_NEWNET)
            os.execvp(args[0], args)
        except (OSError, RuntimeError) as error:
            print(str(error), file=sys.stderr, flush=True)
            os._exit(1)
    os.close(ready_write)
    os.close(map_read)
    try:
        if os.read(ready_read, 1) != b"1":
            raise RuntimeError("child user namespace not ready")
        subprocess.run(["newuidmap", str(child), "0", str(account.pw_uid), "1", "1", uid_start, uid_count], check=True, timeout=5)
        subprocess.run(["newgidmap", str(child), "0", str(os.getgid()), "1", "1", gid_start, gid_count], check=True, timeout=5)
        os.write(map_write, b"1")
    except Exception:
        os.kill(child, signal.SIGKILL)
        os.waitpid(child, 0)
        raise
    finally:
        os.close(ready_read)
        os.close(map_write)
    return os.waitstatus_to_exitcode(os.waitpid(child, 0)[1])


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
