"""Drive only the WAN link of the runner's local QEMU through its private QMP socket."""

import json
from contextlib import ExitStack
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import time


def qmp_command(channel, execute, arguments=None):
    request = {"execute": execute, "id": execute}
    if arguments is not None:
        request["arguments"] = arguments
    channel.write(json.dumps(request).encode() + b"\n")
    channel.flush()
    while line := channel.readline():
        reply = json.loads(line)
        if reply.get("id") == execute:
            if "return" not in reply:
                raise RuntimeError(f"QMP {execute} rejected: {reply}")
            return
    raise RuntimeError(f"QMP closed during {execute}")


def stop_group(child):
    if child.poll() is not None:
        return
    os.killpg(child.pid, signal.SIGTERM)
    try:
        child.wait(timeout=2)
    except subprocess.TimeoutExpired:
        os.killpg(child.pid, signal.SIGKILL)
        child.wait(timeout=2)


def main():
    qmp_path, serial_path, evidence_path = sys.argv[1:4]
    command = sys.argv[4:]
    actions = []
    def interrupted(*_):
        raise TimeoutError("QEMU carrier probe interrupted")

    signal.signal(signal.SIGTERM, interrupted)
    with Path(serial_path).open("wb") as serial, Path(evidence_path).open("w") as evidence:
        child = subprocess.Popen(command, stdout=serial, stderr=subprocess.STDOUT, start_new_session=True)
        try:
            with Path(serial_path).open("rb") as output, socket.socket(socket.AF_UNIX) as qmp, ExitStack() as files:
                partial = b""
                while True:
                    fragment = output.readline()
                    if not fragment:
                        if child.poll() is not None:
                            break
                        time.sleep(0.01)
                        continue
                    partial += fragment
                    if not partial.endswith(b"\n"):
                        continue
                    line, partial = partial, b""
                    if line.startswith(b"DIRECT_CARRIER="):
                        action = line.partition(b"=")[2].strip().decode()
                        expected = "down" if not actions else "up"
                        if len(actions) == 2 or action != expected:
                            raise RuntimeError(f"unexpected carrier action: {action}")
                        if not actions:
                            qmp.settimeout(4)
                            qmp.connect(qmp_path)
                            channel = files.enter_context(qmp.makefile("rwb"))
                            if "QMP" not in json.loads(channel.readline()):
                                raise RuntimeError("QMP greeting missing")
                            qmp_command(channel, "qmp_capabilities")
                        qmp_command(channel, "set_link", {"name": "wan_nic", "up": action == "up"})
                        actions.append(action)
                        print(f"WAN carrier set {action}", file=evidence, flush=True)
            if child.returncode == 0 and actions != ["down", "up"]:
                raise RuntimeError("guest did not request both WAN carrier transitions")
            return child.returncode
        finally:
            stop_group(child)


if __name__ == "__main__":
    sys.exit(main())
