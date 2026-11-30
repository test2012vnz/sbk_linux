# Appended to the VP01 smoke in the disposable QEMU guest.
[[ ${SBK_VP03_CREDENTIAL_LAB:-0} == 1 && $EUID == 0 && $work == /tmp/sbk-vp01-guest.???????? ]]
vp03_site="$work/site"
vp03_hub="$work/peer"
vp03_socket="$vp03_site/run/charon.vici"
vp03_site_pid=$last_charon_pid
vp03_hub_pid=$hub_charon_pid
vp03_probe_path=/var/tmp/sbk-vp02/vp03-probe

vp03_fail() {
    printf 'VP03 fixture failed phase=%s\n' "$1" >&2
    exit 1
}

vp03_probe() {
    exec ip netns exec "$site" env LD_LIBRARY_PATH=/var/tmp/sbk-vp02 "$vp03_probe_path" "$1" "$work"
}

vp03_peer_identity() {
    local pid=$1
    [[ $(stat -c '%u:%g:%a' "$vp03_site/run") == 0:0:700 ]]
    [[ $(stat -c '%u:%g:%a' "$vp03_socket") == 0:0:770 ]]
    python3 - "$vp03_socket" "$pid" "$site" <<'PY'
import os
import socket
import struct
import sys

path, pid, netns = sys.argv[1:]
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
    client.settimeout(3)
    client.connect(path)
    expected = int(pid), 0, 0
    credentials = struct.unpack("3i", client.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
    if credentials != expected:
        raise SystemExit("VP03 peer credentials did not match the fixture daemon")
    peer = os.stat(f"/proc/{pid}/ns/net")
    target = os.stat(f"/run/netns/{netns}")
    if (peer.st_dev, peer.st_ino) != (target.st_dev, target.st_ino):
        raise SystemExit("VP03 peer is outside the fixture namespace")
PY
}

vp03_peer_identity "$vp03_site_pid"
setpriv --reuid 65534 --regid 65534 --clear-groups --no-new-privs python3 - "$vp03_socket" <<'PY'
import errno
import socket
import sys

with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
    client.settimeout(3)
    try:
        client.connect(sys.argv[1])
    except OSError as error:
        if error.errno in (errno.EACCES, errno.EPERM):
            print(f"VP03 socket root peer and namespace verified, UID 65534 denied errno={error.errno}")
            raise SystemExit(0)
    raise SystemExit("VP03 socket admission did not refuse the independent UID")
PY

openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out "$work/vp03-probe.key" >/dev/null 2>&1
openssl pkcs8 -topk8 -nocrypt -in "$work/vp03-probe.key" -outform DER -out "$work/vp03-probe.key.der"
openssl req -new -key "$work/vp03-probe.key" -subj /CN=vp03-gateway.local -out "$work/vp03-probe.csr"
printf 'subjectAltName=DNS:vp03-gateway.local\nkeyUsage=critical,digitalSignature\n' >"$work/vp03-probe.ext"
openssl x509 -req -sha256 -days 1 -in "$work/vp03-probe.csr" -CA "$work/ca.crt" -CAkey "$work/ca.key" \
    -set_serial 1203 -extfile "$work/vp03-probe.ext" -outform DER -out "$work/vp03-probe.crt.der" >/dev/null 2>&1
chmod 0600 "$work/vp03-probe.key.der" "$work/vp03-probe.crt.der"
key_bytes=$(wc -c <"$work/vp03-probe.key.der")
(( key_bytes > 1024 && key_bytes <= 32 * 1024 )) || vp03_fail rsa-key-size
install -d -m 0700 "$work/vpn-store"
printf 'VP03 staged RSA PKCS8 DER bytes=%s, stored under private test root\n' "$key_bytes"
(vp03_probe cycle)
swan "$vp03_site" 6s --list-certs --type x509 --flag none >"$work/vp03-certs-before"
grep -Fq 'CN=vp03-gateway.local' "$work/vp03-certs-before"
printf '%s\n' 'VP03 certificate remained visible after its private key was unloaded'

vp03_hold() {
    ip netns exec "$site" nft -f - <<'NFT'
table inet vp03_hold {
    chain output {
        type filter hook output priority -10;
        ip daddr 203.0.113.128/25 counter drop
    }
}
NFT
}

vp03_guard_hits() {
    ip netns exec "$site" nft list chain inet vp03_hold output |
        awk '/ counter packets / { for (i=1; i<NF; ++i) if ($i=="packets") { print $(i+1); ++found } }
             END { if (found!=1) exit 1 }'
}

vp03_assert_blocked() {
    local before after rc=0
    before=$(vp03_guard_hits)
    timeout 6s ip netns exec "$site" ping -n -c 1 -W 2 -I 198.51.100.2 203.0.113.145 >/dev/null || rc=$?
    [[ $rc == 1 ]] || vp03_fail protected-ping-should-fail
    after=$(vp03_guard_hits)
    (( after > before )) || vp03_fail guard-counter
}

vp03_stop_daemon() {
    local pid=$1 dir=$2 limit=$((SECONDS + 10))
    kill -TERM "$pid"
    while jobs -pr | grep -Fxq "$pid"; do
        (( SECONDS < limit )) || vp03_fail daemon-stop
        sleep 0.05
    done
    wait "$pid"
    if [[ -S $dir/run/charon.vici ]]; then rm -- "$dir/run/charon.vici"; fi
}

vp03_start_site_empty() {
    local limit=$((SECONDS + 12))
    ip netns exec "$site" unshare --mount --propagation private bash -e -c '
        mount --bind "$1/strongswan.conf" /etc/strongswan.conf
        mount --bind "$1/run" /run
        exec /usr/lib/ipsec/charon
    ' vp03 "$vp03_site" >"$vp03_site/charon.log" 2>&1 &
    vp03_site_pid=$!
    daemons+=("$vp03_site_pid")
    until [[ -S $vp03_socket ]]; do
        (( SECONDS < limit )) && kill -0 "$vp03_site_pid" 2>/dev/null || vp03_fail empty-daemon-start
        sleep 0.05
    done
    vp03_peer_identity "$vp03_site_pid"
}

# Unloading a key left the certificate behind. Keep the protected guard
# closed while obtaining an empty daemon and a new process epoch.
vp03_hold
vp03_assert_blocked
(vp03_probe epoch) >"$work/vp03-epoch.log" &
vp03_watcher=$!
daemons+=("$vp03_watcher")
vp03_deadline=$((SECONDS + 8))
until grep -Fxq 'VP03 epoch watcher ready' "$work/vp03-epoch.log"; do
    (( SECONDS < vp03_deadline )) && kill -0 "$vp03_watcher" 2>/dev/null || vp03_fail epoch-watcher
    sleep 0.05
done
vp03_stop_daemon "$vp03_site_pid" "$vp03_site"
vp03_start_site_empty
: >"$work/vp03-resume"
wait "$vp03_watcher"
grep -Fx 'VP03 old daemon fenced, new epoch has empty VICI inventory' "$work/vp03-epoch.log"
swan "$vp03_site" 6s --list-certs >"$work/vp03-certs-after"
[[ ! -s $work/vp03-certs-after ]]
vp03_assert_blocked
printf '%s\n' 'VP03 restart removed certificate residue with the protected guard closed'

vp03_crls="$work/vp03-crl"
mkdir -m 0700 "$vp03_crls" "$vp03_site/swanctl/x509crl"
: >"$vp03_crls/index"
printf '1000\n' >"$vp03_crls/serial"
printf '1000\n' >"$vp03_crls/crlnumber"
cat >"$vp03_crls/ca.conf" <<EOF
[ ca ]
default_ca = fixture
[ fixture ]
database = $vp03_crls/index
serial = $vp03_crls/serial
crlnumber = $vp03_crls/crlnumber
certificate = $work/ca.crt
private_key = $work/ca.key
default_md = sha256
default_crl_days = 1
crl_extensions = crl_ext
[ crl_ext ]
authorityKeyIdentifier = keyid:always
EOF
vp03_make_crl() {
    local name=$1 start=$2 end=$3
    openssl ca -batch -config "$vp03_crls/ca.conf" -gencrl \
        -crl_lastupdate "$(date -u -d "$start" +%Y%m%d%H%M%SZ)" \
        -crl_nextupdate "$(date -u -d "$end" +%Y%m%d%H%M%SZ)" \
        -out "$vp03_crls/$name.crl" >"$work/vp03-openssl.log" 2>&1
    openssl crl -in "$vp03_crls/$name.crl" -CAfile "$work/ca.crt" -noout \
        >>"$work/vp03-openssl.log" 2>&1
}
vp03_make_crl fresh '1 hour ago' '1 day'
vp03_make_crl expired '2 days ago' '1 day ago'
openssl ca -batch -config "$vp03_crls/ca.conf" -revoke "$vp03_hub/swanctl/x509/peer.crt" \
    -crl_reason keyCompromise >>"$work/vp03-openssl.log" 2>&1
vp03_make_crl revoked '1 hour ago' '1 day'

sed -i '/^        remote {$/a\            revocation = strict' "$vp03_site/swanctl/swanctl.conf"
sed -i '/^        mobike = no$/a\        send_cert = always' "$vp03_hub/swanctl/swanctl.conf"

vp03_capture() {
    local label=$1 limit=$((SECONDS + 6))
    ip netns exec "$site" tcpdump -nn -Z root -p -U --immediate-mode -s 160 -i vpwan \
        -w "$work/vp03-$label.pcap" ip >"$work/vp03-capture.log" 2>&1 &
    vp03_capture_pid=$!
    daemons+=("$vp03_capture_pid")
    until grep -Fq 'listening on ' "$work/vp03-capture.log"; do
        (( SECONDS < limit )) && kill -0 "$vp03_capture_pid" 2>/dev/null || vp03_fail capture-start
        sleep 0.05
    done
}

vp03_stop_capture() {
    local limit=$((SECONDS + 5))
    kill -INT "$vp03_capture_pid"
    while jobs -pr | grep -Fxq "$vp03_capture_pid"; do
        (( SECONDS < limit )) || vp03_fail capture-stop
        sleep 0.05
    done
    wait "$vp03_capture_pid"
    grep -Fxq '0 packets dropped by kernel' "$work/vp03-capture.log"
}

vp03_packets() {
    tcpdump -nn -r "$work/vp03-$1.pcap" "$2" 2>/dev/null | awk 'END { print NR + 0 }'
}

vp03_strict_case() {
    local label=$1 outcome=$2 reason=$3 status=0 label_file="$vp03_site/swanctl/x509crl/current.crl"
    local ike esp_out esp_in plaintext site_child hub_child
    if [[ $label == fresh ]]; then
        # The empty daemon from the epoch test has not seen any credentials yet.
        vp03_assert_blocked
    else
        vp03_stop_daemon "$vp03_site_pid" "$vp03_site"
    fi
    vp03_stop_daemon "$vp03_hub_pid" "$vp03_hub"
    if [[ -f $label_file ]]; then rm -- "$label_file"; fi
    if [[ $label != missing ]]; then install -m 0600 "$vp03_crls/$label.crl" "$label_file"; fi
    start_peer "$peer" "$vp03_hub"
    vp03_hub_pid=$last_charon_pid
    if [[ $label != fresh ]]; then vp03_start_site_empty; fi
    swan "$vp03_site" 10s --load-all --noprompt >"$work/vp03-site-load.log"
    grep -Fxq "loaded connection 'vp01'" "$work/vp03-site-load.log"
    swan "$vp03_site" 6s --list-certs --type x509_crl >"$work/vp03-crl-inventory"
    if [[ $label == missing ]]; then
        [[ ! -s $work/vp03-crl-inventory ]]
    else
        grep -Fq 'List of X.509 CRLs' "$work/vp03-crl-inventory"
        grep -Fq 'CN=VP01-Lab-CA' "$work/vp03-crl-inventory"
    fi
    vp03_capture "$label"
    swan "$vp03_site" 24s --initiate --child protected --timeout 18 >"$work/vp03-initiate.log" 2>&1 || status=$?
    swan "$vp03_site" 6s --list-sas --ike vp01 --raw >"$work/vp03-site-sa"
    swan "$vp03_hub" 6s --list-sas --ike vp01 --raw >"$work/vp03-hub-sa"
    site_child=$(awk '/state=INSTALLED/ { ++n } END {print n + 0}' "$work/vp03-site-sa")
    hub_child=$(awk '/state=INSTALLED/ { ++n } END {print n + 0}' "$work/vp03-hub-sa")
    grep -Fq "$reason" "$vp03_site/charon.log" || vp03_fail "$label-auth-diagnostic"
    if [[ $outcome == allow ]]; then
        [[ $status == 0 && $site_child == 1 && $hub_child == 1 ]]
        grep -Fq 'remote-id=hub.vp01.test' "$work/vp03-site-sa"
        grep -Fq 'remote-id=gateway.vp01.test' "$work/vp03-hub-sa"
        ip netns exec "$site" nft delete table inet vp03_hold
        timeout 8s ip netns exec "$site" ping -n -c 2 -W 2 -I 198.51.100.2 203.0.113.145 >/dev/null
        timeout 8s ip netns exec "$peer" ping -n -c 2 -W 2 -I 203.0.113.145 198.51.100.2 >/dev/null
        vp03_hold
    else
        [[ $status == 1 && $site_child == 0 ]]
        [[ -z $(ip -n "$site" xfrm state list nokeys) ]]
        vp03_assert_blocked
    fi
    vp03_stop_capture
    ike=$(vp03_packets "$label" 'udp and (port 500 or port 4500)')
    esp_out=$(vp03_packets "$label" 'ip proto 50 and src host 192.0.2.2 and dst host 192.0.2.1')
    esp_in=$(vp03_packets "$label" 'ip proto 50 and src host 192.0.2.1 and dst host 192.0.2.2')
    plaintext=$(vp03_packets "$label" 'net 198.51.100.0/24 or net 203.0.113.128/25')
    (( ike > 0 && plaintext == 0 ))
    if [[ $outcome == allow ]]; then (( esp_out > 0 && esp_in > 0 )); else (( esp_out == 0 && esp_in == 0 )); fi
    printf 'VP03 strict case=%s outcome=%s site_child=%s peer_child=%s ike=%s esp_out=%s esp_in=%s plaintext=%s kernel_drop=0\n' \
        "$label" "$outcome" "$site_child" "$hub_child" "$ike" "$esp_out" "$esp_in" "$plaintext"
}

vp03_strict_case fresh allow 'certificate status is good'
vp03_strict_case missing deny 'certificate status is not available'
vp03_strict_case expired deny 'certificate status is unknown, crl is stale'
vp03_strict_case revoked deny 'certificate was revoked'
printf '%s\n' 'VP03 credential and strict CRL checkpoint verified'
