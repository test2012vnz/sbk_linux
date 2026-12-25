"""Runtime checks for seeded lab state and the real SSH daemon."""
import json
from pathlib import Path
import subprocess

from build_bsp import measure, stop_group


def verify_lab(root, target, execute, common, tests, log, lock_fd):
    if not (root / "etc/sbk-edge/lab-network.policy").exists():
        return
    target("/bin/sh", "-c", "install -d -m 0700 /data/os/network-manager/system-connections")
    target("/bin/sh", "/usr/libexec/sbk-edge/lab-network-prepare.sh")
    connections = tests / "data/os/network-manager/system-connections"
    before = {p.name: measure(p) for p in connections.iterdir()}
    if not any(name.endswith(".nmconnection") for name in before):
        raise ValueError("No lab profiles were seeded")
    target("/bin/sh", "/usr/libexec/sbk-edge/lab-network-prepare.sh")
    if {p.name: measure(p) for p in connections.iterdir()} != before:
        raise ValueError("Repeated lab bootstrap changed connection state")
    # New default policy must never replace an existing installation.
    alternate = tests / "custom-data"
    other = alternate / "os/network-manager/system-connections"
    other.mkdir(parents=True, mode=0o700)
    marker = other / "site.nmconnection"
    marker.write_text("existing-site-config\n")
    marker.chmod(0o600)
    execute([*common, "--bind", str(alternate), "/data", "/qemu", "/bin/sh",
             "/usr/libexec/sbk-edge/lab-network-prepare.sh"])
    if marker.read_text() != "existing-site-config\n" or len(list(other.iterdir())) != 1:
        raise ValueError("Existing network configuration was replaced")
    if (tests / "run/sbk-edge-lab/network-ready").exists():
        raise ValueError("Conflicting installation got lab access")
    target("/bin/sh", "/usr/libexec/sbk-edge/lab-network-prepare.sh")
    target("/bin/sh", "-c", "install -d -m 0700 /data/os/ssh /data/maintenance; "
           "printf '%s\\n' 'existing-user-key' > /data/maintenance/authorized_keys")
    target("/bin/sh", "/usr/libexec/sbk-edge/ssh-host-keys.sh")
    target("/bin/sh", "/usr/libexec/sbk-edge/lab-provision-key.sh")
    authorization = tests / "data/os/console-auth/lab-authorized_keys"
    digest = measure(authorization)
    target("/bin/sh", "/usr/libexec/sbk-edge/lab-provision-key.sh")
    if measure(authorization) != digest or (tests / "data/maintenance/authorized_keys").read_text() != "existing-user-key\n":
        raise ValueError("Existing authorization state was changed")
    target("/bin/sh", "/usr/libexec/sbk-edge/lab-ssh-listen.sh")
    # QEMU user-mode rejects NETLINK_NETFILTER. Packet/rule checks use the
    # native nft tool in a separate pinned namespace, then the physical board.
    log.write("ARM nft netlink execution is not covered by QEMU user-mode; see separate packet fixture/board checks.\n")
    target("/usr/bin/NetworkManager", "--print-config") if (root / "usr/bin/NetworkManager").exists() else target("/usr/sbin/NetworkManager", "--print-config")
    empty = tests / "var/empty"
    if not empty.is_dir() or list(empty.iterdir()):
        raise ValueError("Volatile var template lacks empty privsep directory")
    results = {}
    for name, missing in (("missing-privsep", True), ("seeded-var", False)):
        if missing:
            empty.rmdir()
        else:
            empty.mkdir(mode=0o755)
        output = tests / (name + ".log")
        with output.open("w") as capture:
            child = subprocess.Popen(
                [*common, "/qemu", "/bin/sh", "-c",
                 "ip link set lo up; exec /usr/sbin/sshd -D -e -p 22222"],
                stdout=capture, stderr=subprocess.STDOUT, start_new_session=True,
                pass_fds=() if lock_fd is None else (lock_fd,))
            try:
                try:
                    results[name] = child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    results[name] = "listening"
            finally:
                stop_group(child)
        text = output.read_text()
        log.write(name + ": " + text)
        if missing and (results[name] != 255 or "Missing privilege separation directory: /var/empty" not in text):
            raise ValueError("Missing privsep directory no longer exercises the expected failure")
        if not missing and (results[name] != "listening" or "Server listening on" not in text):
            raise ValueError("Daemon did not start with seeded volatile var")
    log.write("Lab bootstrap, existing-config preservation, authorization and daemon startup passed.\n")
    return results
