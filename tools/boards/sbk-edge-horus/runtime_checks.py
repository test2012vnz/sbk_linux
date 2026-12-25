"""ARM userspace boot/auth regressions. No real board or block device access."""
import os
from pathlib import Path
import pty
import secrets
import select
import stat
import subprocess
import time

from build_bsp import stop_group


def dialogue(command, answers, expected, lock_fd, timeout=35, stop_at_match=False):
    master, slave = pty.openpty()
    child = None
    transcript = bytearray()
    answer_index = 0
    cursor = 0
    try:
        child = subprocess.Popen(command, stdin=slave, stdout=slave, stderr=slave,
                                 start_new_session=True,
                                 pass_fds=() if lock_fd is None else (lock_fd,))
        os.close(slave)
        slave = None
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if select.select([master], [], [], .1)[0]:
                try:
                    block = os.read(master, 4096)
                except OSError:
                    block = b""
                transcript.extend(block)
                if len(transcript) > 131072:
                    raise ValueError("Console fixture output exceeded limit")
            while answer_index < len(answers):
                position = transcript.find(answers[answer_index][0], cursor)
                if position < 0:
                    break
                cursor = position + len(answers[answer_index][0])
                os.write(master, answers[answer_index][1] + b"\n")
                answer_index += 1
            if expected in transcript and stop_at_match and answer_index == len(answers):
                return
            if child.poll() is not None:
                if (child.returncode == 0 and expected in transcript
                        and answer_index == len(answers)):
                    return
                break
        # Do not emit the raw transcript: a broken echo setting might expose input.
        raise ValueError("Console dialogue failed or timed out; private transcript not exported")
    finally:
        if child is not None:
            stop_group(child)
        os.close(master)
        if slave is not None:
            os.close(slave)


def private_command(command, data, lock_fd):
    child = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, start_new_session=True,
                             pass_fds=() if lock_fd is None else (lock_fd,))
    try:
        output, _error = child.communicate(data, timeout=20)
        if child.returncode:
            raise ValueError("Private credential fixture failed")
        return output.strip()
    finally:
        stop_group(child)


def verify_runtime(root, target, execute, common, tests, log, lock_fd):
    config_files = [
        "etc/fstab", "etc/ssh/sshd_config",
        "etc/systemd/system.conf.d/sbk.conf", "etc/systemd/journald.conf.d/sbk.conf",
        "etc/systemd/system/data.mount", "etc/systemd/system/sbk-data.service",
        "etc/systemd/system/sbk-console-enroll.service",
        "etc/systemd/system/serial-getty@.service.d/sbk-console.conf",
        "etc/systemd/system/getty@.service.d/sbk-console.conf",
    ]
    for name in config_files:
        if stat.S_IMODE((root / name).stat().st_mode) != 0o644:
            raise ValueError("Wrong config mode: " + name)
    for path in (root / "usr/libexec/sbk-edge").glob("*.sh"):
        if stat.S_IMODE(path.stat().st_mode) != 0o755:
            raise ValueError("Wrong boot script mode: " + path.name)
    for name, mode in (("passwd", 0o644), ("shadow", 0o600)):
        link = root / "etc" / name
        if not link.is_symlink() or link.readlink() != Path("/data/os/console-auth/" + name):
            raise ValueError("Wrong persistent account mapping: " + name)
        template = root / "usr/share/sbk-edge" / (name + "-template")
        if stat.S_IMODE(template.stat().st_mode) != mode:
            raise ValueError("Wrong account template mode")
    entries = {line.split(":")[0]: line.split(":")
               for line in (root / "usr/share/sbk-edge/passwd-template").read_text().splitlines()}
    if entries["sbk-maint"][2:4] != ["1104", "1104"]:
        raise ValueError("Maintenance UID/GID changed")
    if any(line.split(":")[1] not in ("*", "!", "!*")
           for line in (root / "usr/share/sbk-edge/shadow-template").read_text().splitlines()):
        raise ValueError("An image template contains an unlocked credential")
    target("/bin/sh", "/usr/libexec/sbk-edge/pre-init.sh", "--check-utilities")
    # Fault injection uses a private namespace, no host mount operation. A
    # systemd tripwire must never run when a boot utility is missing.
    tripwire = tests / "systemd-tripwire"
    tripwire.write_text("#!/bin/sh\nprintf bypass > /tmp/boot-bypass\nexit 0\n")
    tripwire.chmod(0o755)
    blocked = [*common, "--ro-bind", str(tripwire), "/usr/lib/systemd/systemd",
               "--setenv", "PATH", "/nonexistent", "/qemu", "/bin/sh",
               "/usr/libexec/sbk-edge/pre-init.sh", "--check-utilities"]
    child = subprocess.Popen(blocked, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             start_new_session=True,
                             pass_fds=() if lock_fd is None else (lock_fd,))
    try:
        time.sleep(.8)
        if child.poll() is not None or (tests / "boot-bypass").exists():
            raise ValueError("Failed pre-init did not block normal boot")
    finally:
        stop_group(child)
    target("/bin/sh", "-c",
           "mkdir -p /data/os; chmod 0755 /data/os; "
           ". /usr/libexec/sbk-edge/auth-state.sh; sbk_auth_prepare")
    data = tests / "data"
    marker = data / "existing-board-data"
    marker.write_text("preserve-existing-userdata\n")
    password = secrets.token_urlsafe(24).encode()
    command = [*common, "--bind", "/dev/pts", "/dev/pts", "/qemu", "/bin/sh",
               "/usr/libexec/sbk-edge/console-enroll.sh"]
    # Empty and mismatched passwords must not complete enrollment. Only the
    # final matching non-empty input may let this service finish.
    dialogue(command,
             [(b"New password:", b""), (b"Retype password:", b""),
              (b"New password:", password), (b"Retype password:", b"mismatch-fixture"),
              (b"New password:", password), (b"Retype password:", password)],
             b"SBK lab console ready.", lock_fd)
    shadow_path = data / "os/console-auth/shadow"
    shadow = shadow_path.read_bytes()
    line = next(line for line in shadow.splitlines() if line.startswith(b"sbk-maint:"))
    stored = line.split(b":")[1]
    salt = stored.split(b"$")[2].decode()
    crypt = [*common, "/qemu", "/bin/busybox", "mkpasswd", "-m", "sha512", "-S", salt, "-s"]
    if private_command(crypt, password + b"\n", lock_fd) != stored:
        raise ValueError("Target password digest did not authenticate the enrollment")
    if private_command(crypt, b"wrong-password-fixture\n", lock_fd) == stored:
        raise ValueError("Wrong password authenticated")
    # Re-initialize/re-run enrollment without credential input: no reset or
    # re-enrollment, and existing userdata must stay byte-for-byte unchanged.
    target("/bin/sh", "-c", ". /usr/libexec/sbk-edge/auth-state.sh; sbk_auth_prepare")
    target("/bin/sh", "/usr/libexec/sbk-edge/console-enroll.sh")
    if shadow_path.read_bytes() != shadow or marker.read_text() != "preserve-existing-userdata\n":
        raise ValueError("Existing state changed during simulated subsequent boot")
    shadow_path.chmod(0o644)
    try:
        try:
            target("/bin/sh", "-c", ". /usr/libexec/sbk-edge/auth-state.sh; sbk_auth_prepare")
        except subprocess.CalledProcessError:
            pass
        else:
            raise ValueError("Unsafe persistent credential mode was accepted")
        if shadow_path.read_bytes() != shadow:
            raise ValueError("Bad state was reset instead of refused")
    finally:
        shadow_path.chmod(0o600)
    # A damaged digest is an invalid state, never an enrolled credential.
    shadow_path.write_bytes(shadow.replace(stored, b"$6$broken$short", 1))
    try:
        try:
            target("/bin/sh", "-c", ". /usr/libexec/sbk-edge/auth-state.sh; sbk_auth_prepare")
        except subprocess.CalledProcessError:
            pass
        else:
            raise ValueError("Malformed persistent password digest was accepted")
        if shadow_path.read_bytes() == shadow:
            raise ValueError("Damaged credential was silently reset")
    finally:
        shadow_path.write_bytes(shadow)
    log.write("ARM boot/auth regressions passed: utilities, blocked failure, enrollment, "
              "empty/mismatch refusal, digest authentication, persistence, userdata sentinel and bad-state refusal.\n")
    log.write("Actual sbk-maint UID 1104 interactive session and systemd/board boot remain target checks.\n")
