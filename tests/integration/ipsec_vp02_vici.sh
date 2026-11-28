# Appended to ipsec_vp01_smoke.sh by the disposable QEMU runner.
# Reuse its private charon instances, veths, XFRM links and cleanup.
vp02_site="$work/site"
vp02_socket="$vp02_site/run/charon.vici"
vp02_config="$vp02_site/swanctl/swanctl.conf"
vp02_original="$work/vp02-original.conf"
cp -- "$vp02_config" "$vp02_original"

cat >"$work/vp02-vici.py" <<'PY'
import errno
import socket
import struct
import sys
from pathlib import Path


def read_exact(conn, size):
    out = bytearray()
    while len(out) < size:
        chunk = conn.recv(size - len(out))
        if not chunk:
            raise RuntimeError("unexpected VICI EOF")
        out.extend(chunk)
    return bytes(out)


def request(conn, name, body=b""):
    packet = bytes([0, len(name)]) + name + body
    conn.sendall(struct.pack("!I", len(packet)) + packet)
    size = struct.unpack("!I", read_exact(conn, 4))[0]
    if not 1 <= size <= 65536:
        raise RuntimeError("VICI reply outside spike budget")
    reply = read_exact(conn, size)
    if reply[0] != 1:
        raise RuntimeError("expected a VICI command response")
    return reply[1:]


mode, path, *args = sys.argv[1:]
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as conn:
    conn.settimeout(8)
    try:
        conn.connect(path)
    except OSError as error:
        if mode == "stale" and error.errno == errno.ECONNREFUSED:
            print("VP02 old socket pathname remained and refused connections")
            sys.exit(0)
        if mode != "denied" or error.errno not in (errno.EACCES, errno.EPERM):
            raise
        print(f"VP02 unauthorized UNIX connect denied errno={error.errno}")
        sys.exit(0)

    if mode == "loaded":
        if request(conn, b"get-conns") != b"\x04\x05conns\x05\x00\x04vp01\x06":
            raise RuntimeError("VICI did not report precisely the owned lab connection")
    elif mode == "empty":
        if request(conn, b"get-conns") != b"\x04\x05conns\x06":
            raise RuntimeError("VICI still owns a connection")
    elif mode == "unload":
        reply = request(conn, b"unload-conn", b"\x03\x04name\x00\x04vp01")
        if reply != b"\x03\x07success\x00\x03yes":
            raise RuntimeError("unload-conn did not confirm success")
    elif mode == "watch":
        if b"\x03\x07version" not in request(conn, b"version"):
            raise RuntimeError("VICI version reply missing")
        Path(args[0]).touch()
        if conn.recv(1) != b"":
            raise RuntimeError("old VICI stream did not close")
        print("VP02 old VICI stream reached EOF")
    else:
        raise RuntimeError("unexpected spike operation or unauthorized socket access")
PY

vp02_vici() {
    local operation=$1
    shift
    python3 "$work/vp02-vici.py" "$operation" "$vp02_socket" "$@"
}

vp02_installed() {
    local output=$1 key spi
    swan "$vp02_site" 5s --list-sas --ike vp01 --raw >"$output"
    grep -Fq 'state=ESTABLISHED' "$output"
    grep -Fq 'state=INSTALLED' "$output"
    grep -Fq 'remote-id=hub.vp01.test' "$output"
    grep -Fq 'local-ts=[198.51.100.0/24]' "$output"
    grep -Fq 'remote-ts=[203.0.113.128/25]' "$output"
    grep -Eq 'if-id-in=(0x)?0*2a([[:space:]}]|$)' "$output"
    grep -Eq 'if-id-out=(0x)?0*2a([[:space:]}]|$)' "$output"
    ip -n "$site" xfrm state list nokeys >"$output.kernel"
    [[ $(grep -c 'proto esp' "$output.kernel") == 2 ]]
    [[ $(grep -c 'if_id 0x2a' "$output.kernel") == 2 ]]
    for key in spi-in spi-out; do
        spi=$(sed -nE "s/.*$key=([[:xdigit:]]{8}).*/\1/p" "$output")
        [[ $spi =~ ^[[:xdigit:]]{8}$ ]]
        grep -Fq "spi 0x$spi" "$output.kernel"
    done
    ip -n "$site" route get 203.0.113.145 from 198.51.100.2 | grep -F 'dev vpvpn'
    ip -n "$site" route get 192.0.2.1 from 192.0.2.2 | grep -F 'dev vpwan'
    ip -n "$site" xfrm policy list >"$output.policies"
    grep -Fq 'src 198.51.100.0/24 dst 203.0.113.128/25' "$output.policies"
    grep -Fq 'src 203.0.113.128/25 dst 198.51.100.0/24' "$output.policies"
}

printf 'VP02 VICI spike kernel %s\n' "$(uname -r)"
apt-cache policy libdavici-dev libdavici1
stat -c 'VP02 socket type=%F uid=%u gid=%g mode=%a' "$vp02_socket"
stat -c 'VP02 socket directory uid=%u gid=%g mode=%a' "$vp02_site/run"
vp02_vici loaded
# Pass code via stdin while running as an unprivileged UID, so the permission
# under test is the socket path rather than the probe script's file mode.
setpriv --reuid=65534 --regid=65534 --clear-groups --no-new-privs python3 - denied "$vp02_socket" <"$work/vp02-vici.py"
vp02_installed "$work/vp02-initial.sas"
cat "$work/vp02-initial.sas" "$work/vp02-initial.sas.kernel" "$work/vp02-initial.sas.policies"
swan "$vp02_site" 5s --list-conns --raw >"$work/vp02-before.conn"
grep -Fq 'gateway.vp01.test' "$work/vp02-before.conn"
grep -Fq 'hub.vp01.test' "$work/vp02-before.conn"
cat "$work/vp02-before.conn"

# Change only the configured IKE proposal inside this lab peer, then restore it.
sed 's/proposals = aes256gcm16-prfsha256-ecp256/proposals = aes128gcm16-prfsha256-ecp256/' "$vp02_original" >"$vp02_config"
grep -Fq 'proposals = aes128gcm16-prfsha256-ecp256' "$vp02_config"
swan "$vp02_site" 10s --load-conns
swan "$vp02_site" 5s --list-conns --raw >"$work/vp02-changed.conn"
cmp -s "$work/vp02-before.conn" "$work/vp02-changed.conn"
printf '%s\n' 'VP02 list-conns unchanged after changing the configured IKE proposal'

vp02_vici unload
vp02_vici empty
vp02_installed "$work/vp02-unloaded.sas"
printf '%s\n' 'VP02 unload-conn removed the definition while leaving the installed CHILD SA'
cp -- "$vp02_original" "$vp02_config"
swan "$vp02_site" 10s --load-conns
vp02_vici loaded

swan "$vp02_site" 5s --terminate --ike vp01 --timeout 3
[[ -z $(ip -n "$site" xfrm state list nokeys) ]]
ip netns exec "$peer" nft -f - <<'NFT'
table inet vp02_spike {
    chain input {
        type filter hook input priority filter; policy accept;
        iifname "vpwan" udp dport { 500, 4500 } counter drop
    }
}
NFT
vp02_exit=0
vp02_started=$SECONDS
swan "$vp02_site" 8s --initiate --child protected --timeout 1 --raw >"$work/vp02-timeout.log" || vp02_exit=$?
cat "$work/vp02-timeout.log"
[[ $vp02_exit != 124 ]]
grep -Fq 'success=no' "$work/vp02-timeout.log"
printf 'VP02 initiate returned success=no cli_exit=%s elapsed_s=%s\n' "$vp02_exit" "$((SECONDS - vp02_started))"
swan "$vp02_site" 4s --list-sas --ike vp01 --raw >"$work/vp02-after-timeout.sas"
grep -Fq 'state=CONNECTING' "$work/vp02-after-timeout.sas"
[[ -z $(ip -n "$site" xfrm state list nokeys) ]]
cat "$work/vp02-after-timeout.sas"
ip netns exec "$peer" nft list chain inet vp02_spike input | grep -E 'counter packets [1-9][0-9]* bytes'
ip netns exec "$peer" nft delete table inet vp02_spike
vp02_late_deadline=$((SECONDS + 18))
until swan "$vp02_site" 3s --list-sas --ike vp01 --raw >"$work/vp02-late.sas" &&
    grep -Fq 'state=INSTALLED' "$work/vp02-late.sas"; do
    (( SECONDS < vp02_late_deadline ))
    sleep 0.2
done
vp02_installed "$work/vp02-late.sas"
printf '%s\n' 'VP02 original attempt installed CHILD SA after the client deadline without a second initiate'

vp02_vici watch "$work/vp02-watch-ready" &
vp02_watcher=$!
daemons+=("$vp02_watcher")
for ((vp02_i=0; vp02_i<50; ++vp02_i)); do
    [[ -f $work/vp02-watch-ready ]] && break
    kill -0 "$vp02_watcher"
    sleep 0.1
done
[[ -f $work/vp02-watch-ready ]]
vp02_old_site=${daemons[1]}
kill -TERM "$vp02_old_site"
wait "$vp02_watcher"
wait "$vp02_old_site" || { status=$?; printf 'VP02 old charon exit=%s\n' "$status" >&2; exit "$status"; }
if [[ -S $vp02_socket ]]; then
    vp02_vici stale
    rm -- "$vp02_socket"
fi

# Start the new process without loading the old desired connection.
ip netns exec "$site" unshare --mount --propagation private bash -e -c '
    mount --bind "$1/strongswan.conf" /etc/strongswan.conf
    mount --bind "$1/run" /run
    exec /usr/lib/ipsec/charon
' vp02 "$vp02_site" >>"$vp02_site/charon.log" 2>&1 &
vp02_new_site=$!
daemons+=("$vp02_new_site")
for ((vp02_i=0; vp02_i<100; ++vp02_i)); do
    [[ -S $vp02_socket ]] && break
    kill -0 "$vp02_new_site"
    sleep 0.1
done
vp02_vici empty
printf '%s\n' 'VP02 fresh VICI stream reported an empty connection inventory'
swan "$vp02_site" 5s --list-sas --ike vp01 --raw >"$work/vp02-restart.sas"
! grep -Fq 'list-sa event' "$work/vp02-restart.sas"
[[ -z $(ip -n "$site" xfrm state list nokeys) ]]
swan "$vp02_site" 10s --load-all --noprompt | grep -F "loaded connection 'vp01'"
vp02_vici loaded
swan "$vp02_site" 24s --initiate --child protected --timeout 20
vp02_installed "$work/vp02-recovered.sas"
cat "$work/vp02-recovered.sas"
timeout 8s ip netns exec "$site" ping -n -c 1 -W 3 -I 198.51.100.2 203.0.113.145
printf '%s\n' 'VP02 VICI spike verified'
