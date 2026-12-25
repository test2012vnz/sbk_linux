#!/bin/sh
# Provision ephemeral test identities on the model only. Firmware units own the services.
set -eu
fixture=/run/horus-vmware
alarm=/data/horus-mx05
web=/data/horus-web
runtime=/data/horus-ota/credentials/runtime
supervisor=sbk-horus-ota-supervisor.service

failure() {
    if test "$?" = 0; then return; fi
    systemctl --failed --no-pager || :
    journalctl -b -u sbk-horus-mx05.service -u sbk-horus-web.service -u "$supervisor" -n 35 --no-pager || :
    printf 'HORUS_MX05_FIXTURE_FAILED\n'
}
trap failure EXIT

nmcli device set eth1 managed no
ip link set eth1 up
ip -4 address replace 10.0.3.15/24 dev eth1

mmc_identity=$(awk '$5 == "/data" {print $3}' /proc/self/mountinfo)
sys_partition=$(readlink -f "/sys/dev/block/$mmc_identity")
test "$(cat "$sys_partition/partition")" = 8
test "$(cat "$sys_partition/../device/type")" = MMC
partuuid=$(/usr/sbin/blkid -s PARTUUID -o value "/dev/${sys_partition##*/}")
if test ! -e "$alarm/manager.json"; then
    test ! -e "$alarm"
    test ! -e "$web"
    umask 077
    keys=$(mktemp -d "$fixture/mx05-keys.XXXXXX")
    /usr/bin/sbk-edge-manager-config-lab horus-curve-keys "$keys"
    install -d -m 0750 -o 0 -g 1105 "$alarm"
    install -d -m 0700 -o 1105 -g 1105 "$alarm/store" "$alarm/keys"
    install -d -m 0700 -o 1104 -g 1104 "$web"
    install -m 0600 -o 1102 -g 1102 "$keys/monitor.public" "$runtime/mx05-alarm.public"
    install -m 0600 -o 1105 -g 1105 "$keys/monitor.secret" "$alarm/keys/telemetry.secret"
    install -m 0600 -o 1105 -g 1105 "$keys/monitor.public" "$alarm/keys/telemetry.public"
    install -m 0600 -o 1105 -g 1105 "$keys/manager.secret" "$alarm/keys/server.secret"
    install -m 0600 -o 1105 -g 1105 "$keys/connector-to-runtime.public" "$alarm/keys/web.public"
    install -m 0600 -o 1105 -g 1105 /data/horus-ota/credentials/connector/server.public "$alarm/keys/runtime.public"
    install -m 0600 -o 1104 -g 1104 "$keys/connector-to-runtime.secret" "$web/alarm.secret"
    install -m 0600 -o 1104 -g 1104 "$keys/connector-to-runtime.public" "$web/alarm.public"
    install -m 0600 -o 1104 -g 1104 "$keys/manager.public" "$web/alarm-server.public"
    for name in users.json tls.key; do
        install -m 0600 -o 1104 -g 1104 "$fixture/bundles/mx05/$name" "$web/$name"
    done
    install -m 0644 -o 1104 -g 1104 "$fixture/bundles/mx05/tls.pem" "$web/tls.pem"
    printf '%s\n' "$partuuid" > "$alarm/userdata.partuuid"
    chmod 0400 "$alarm/userdata.partuuid"
    /usr/bin/python3 -I -B - "$alarm" "$web" <<'PY'
import json
import os
from pathlib import Path
import sys

alarm, web = map(Path, sys.argv[1:])
endpoint = "/run/sbk-horus-mx05/ipc"
keys = alarm / "keys"
def publish(file, value, uid, gid, mode):
    with file.open("x") as stream:
        json.dump(value, stream)
        os.fchown(stream.fileno(), uid, gid)
        os.fchmod(stream.fileno(), mode)

publish(alarm / "manager.json", {"schema_version": 1,
    "mx05": {"store": str(alarm / "store/alarms.db"), "web_actors": {"admin": 23, "second": 12},
        "telemetry": {"endpoint_directory": "/run/horus/ota/ipc/runtime", "secret_key_file": str(keys / "telemetry.secret"),
            "public_key_file": str(keys / "telemetry.public"), "server_key_file": str(keys / "runtime.public")}},
    "ipc": {"endpoint_directory": endpoint, "secret_key_file": str(keys / "server.secret"),
        "web_public_key_file": str(keys / "web.public")}}, 0, 1105, 0o640)
publish(web / "settings.json", {"schema_version": 1, "listen_port": 443,
    "lan": {"address": "10.0.3.15", "interface": "eth1"}, "origin": "https://10.0.3.15",
    "session_ttl_seconds": 900, "session_idle_seconds": 300, "tls_cert_file": str(web / "tls.pem"),
    "tls_key_file": str(web / "tls.key"), "auth_file": str(web / "users.json"),
    "ota_upload": {"socket": "/run/horus/web-ota/ingress.sock", "uid": 0},
    "mx05": {"endpoint_directory": endpoint, "secret_key_file": str(web / "alarm.secret"),
        "public_key_file": str(web / "alarm.public"), "server_key_file": str(web / "alarm-server.public")}},
    1104, 1104, 0o600)
PY
    rm -rf -- "$keys"
    sync
    systemctl restart "$supervisor"
    systemctl start sbk-horus-mx05.service
fi
systemctl start sbk-horus-web.service
printf 'HORUS_MX05_BOOT %s %s %s\n' "$(cat /proc/sys/kernel/random/boot_id)" "$partuuid" "$mmc_identity"
control_port=$(cat "$fixture/bundles/mx05/control-port")
while :; do
    awk '/^MemTotal:/{t=$2}/^MemAvailable:/{a=$2}/^SwapTotal:/{print "HORUS_MX05_RAM",t,a,$2}' /proc/meminfo
    if /usr/bin/python3 -I -B - "$control_port" <<'PY'
import socket
import sys

try:
    with socket.create_connection((b"10.0.3.2", int(sys.argv[1])), timeout=1) as connection:
        connection.sendall(b"GET /state HTTP/1.0\r\nHost: 10.0.3.2\r\n\r\n")
        response = connection.makefile("rb")
        ok = response.readline(128).startswith(b"HTTP/1.0 200 ")
        for _ in range(16):
            if response.readline(256) == b"\r\n":
                sys.exit(0 if ok and response.read(16) == b"poweroff" else 1)
    sys.exit(1)
except OSError:
    sys.exit(1)
PY
    then
        printf 'HORUS_MX05_CLEAN_SHUTDOWN\n'
        systemctl --no-block poweroff
        exit 0
    fi
    sleep 2
done
