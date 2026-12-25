"""Privileged outer runner mounts a bounded test filesystem; this process owns no mount."""

import errno
import json
import os
import pathlib
import select
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time


LAB = pathlib.Path(sys.argv[1]).resolve(strict=True)
SOURCE_FIXTURES = pathlib.Path(sys.argv[2]).resolve(strict=True)
JOURNAL = pathlib.Path(sys.argv[3]).resolve(strict=True)


def event(process, name, timeout=8):
    if not select.select([process.stdout], [], [], timeout)[0]:
        raise AssertionError(f"missing {name}; process={process.poll()}")
    line = process.stdout.readline()
    if not line:
        raise AssertionError(f"closed before {name}; process={process.poll()}")
    value = json.loads(line)
    if value.get("event") != name:
        raise AssertionError(f"expected {name}, got {value}")
    return value


def send(process, command):
    process.stdin.write(command + "\n")
    process.stdin.flush()


def stop(process):
    if process.poll() is None:
        send(process, "quit")
    if process.wait(timeout=8) != 0:
        raise AssertionError("manager failed")


def fill(fd, directory, reserve_blocks):
    block = os.statvfs(directory).f_frsize
    while True:
        available = os.statvfs(directory).f_bavail
        if available <= reserve_blocks:
            return available, False
        try:
            written = os.write(fd, b"Q" * min(64 * 1024, (available - reserve_blocks) * block))
            if written == 0:
                raise AssertionError("filler write made no progress")
        except OSError as exc:
            if exc.errno != errno.ENOSPC:
                raise
            return os.statvfs(directory).f_bavail, True


def main():
    with tempfile.TemporaryDirectory(prefix="sbk-op02-quota-config-") as work:
        base = pathlib.Path(work)
        endpoint, keys, config, fixtures = (base / name for name in ("ipc", "keys", "config", "fixtures"))
        for path in (endpoint, keys, config, fixtures):
            path.mkdir(mode=0o700)
        if config.stat().st_dev == JOURNAL.stat().st_dev:
            raise AssertionError("config shares quota filesystem")
        for name in ("lab-2eth.hardware.json", "site.json", "network-2eth.json"):
            shutil.copyfile(SOURCE_FIXTURES / name, fixtures / name)
        shutil.copyfile(SOURCE_FIXTURES / "network-v2-2eth.json", fixtures / "network-enabled.json")
        subprocess.run([LAB, "keys", keys], check=True, timeout=5, stdout=subprocess.DEVNULL)
        def start_manager():
            process = subprocess.Popen([LAB, "serve-observability", endpoint, keys, config, fixtures, JOURNAL],
                                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                       text=True)
            try:
                event(process, "listening")
                send(process, "op02-status")
                state = event(process, "op02_status")
                if (state["state"], state["error"]) != (2, 0):
                    raise AssertionError(f"journal did not open: {state}")
                return process, state
            except Exception:
                process.kill()
                process.wait(timeout=5)
                raise

        manager = None
        network = None
        filler = JOURNAL / "quota-filler.fixture"
        try:
            manager, _ = start_manager()
            stop(manager)
            manager = None
            db = JOURNAL / "events.db"
            if not db.is_file():
                raise AssertionError("journal DB missing")
            volume = JOURNAL.stat().st_dev
            fd = os.open(filler, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            try:
                # Keep enough room to open the existing SQLite database first.
                fill(fd, JOURNAL, 128)
                os.fsync(fd)
                manager, ready = start_manager()
                seen = {}
                for suffix in ("", "-wal", "-shm"):
                    item = JOURNAL / ("events.db" + suffix)
                    seen[suffix or "db"] = {"present": item.exists(),
                                             "bytes": item.stat().st_size if item.exists() else 0}
                    if item.exists() and item.stat().st_dev != volume:
                        raise AssertionError(f"SQLite sidecar outside quota volume: {item}")
                free_blocks, enospc = fill(fd, JOURNAL, 0)
                try:
                    os.fsync(fd)
                except OSError as exc:
                    if exc.errno != errno.ENOSPC:
                        raise
            finally:
                os.close(fd)
            stat = os.statvfs(JOURNAL)
            if not enospc and free_blocks != 0:
                raise AssertionError(f"filler did not exhaust quota: {free_blocks}")
            network = subprocess.Popen([LAB, "network", endpoint, keys], stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            event(network, "registered")
            send(manager, "apply")
            if not event(manager, "apply")["accepted"]:
                raise AssertionError("apply not accepted")
            event(network, "receipt")
            send(manager, "status")
            if not event(manager, "status")["applied"]:
                raise AssertionError("apply not observed")
            send(manager, "confirm")
            free_blocks_at_confirm = os.statvfs(JOURNAL).f_bavail
            confirmed = event(manager, "confirm")
            if not confirmed["saved"]:
                raise AssertionError(f"config confirm failed under journal ENOSPC: {confirmed}")
            deadline = time.monotonic() + 5
            status = ready
            while time.monotonic() < deadline:
                send(manager, "op02-status")
                status = event(manager, "op02_status")
                if status["error"] or status["deferred"]:
                    break
                time.sleep(0.02)
            if not status["error"] and not status["deferred"]:
                raise AssertionError(f"journal ignored full volume: {status}")
            send(network, "close")
            event(network, "closed")
            if network.wait(timeout=3) != 0:
                raise AssertionError("network peer failed")
            network = None
            stop(manager)
            manager = None
            filler.unlink()
            with sqlite3.connect(db) as connection:
                integrity = connection.execute("PRAGMA integrity_check").fetchone()[0]
                rows = connection.execute("SELECT seq,code,revision FROM op02_event ORDER BY seq").fetchall()
            if integrity != "ok" or len(rows) > 1:
                raise AssertionError(f"journal reopen inconsistent: {integrity}, {rows}")
            if rows and (rows[0][1] != 5 or rows[0][2] != confirmed["revision"].to_bytes(8, "big")):
                raise AssertionError(f"journal committed wrong event: {rows}")
            reopened = None
            try:
                reopened, after = start_manager()
                stop(reopened)
            finally:
                if reopened is not None and reopened.poll() is None:
                    reopened.kill()
                    reopened.wait(timeout=5)
            print(json.dumps({"quota_bytes": stat.f_blocks * stat.f_frsize,
                              "free_blocks_at_enospc": stat.f_bavail,
                              "free_blocks_at_fill": free_blocks,
                              "free_blocks_at_confirm": free_blocks_at_confirm,
                              "config_device_separate": True, "sqlite_files_before_full": seen,
                              "confirm_saved": confirmed["saved"], "journal_status": status,
                              "integrity_after_release": integrity, "committed_rows": len(rows),
                              "reopen_state": after["state"]}, sort_keys=True))
        finally:
            for process in (network, manager):
                if process is not None and process.poll() is None:
                    process.kill()
                    process.wait(timeout=5)


if __name__ == "__main__":
    main()
