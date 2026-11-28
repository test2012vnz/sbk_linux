#!/usr/bin/env bash
set -euo pipefail
umask 077
export LC_ALL=C

case "$(systemd-detect-virt --vm)" in
    kvm|qemu) ;;
    *) printf '%s\n' 'VP01 requires a disposable QEMU Linux guest' >&2; exit 1 ;;
esac
(( EUID == 0 )) || exit 1
[[ -c /dev/ttyS2 ]] || { printf '%s\n' 'VP01 packet evidence serial port is required' >&2; exit 1; }

work=$(mktemp -d /tmp/sbk-vp01-packet.XXXXXXXX)
report="$work/report"
lan="vp01-lan-$$"
site="vp01-site-$$"
hub="vp01-hub-$$"
svc="vp01-svc-$$"
lan_host=198.51.100.10
site_lan=198.51.100.2
site_wan=192.0.2.2
hub_lan=203.0.113.129
hub_wan=192.0.2.1
service_host=203.0.113.145
site_net=198.51.100.0/24
hub_net=203.0.113.128/25
namespaces=()
declare -A daemons=() captures=()

fail() {
    printf 'VP01 packet failed: %s\n' "$*" >&2
    exit 1
}

supervisor_snapshot() {
    ip -br link show
    ip -4 -br address show
    ip -4 route show table main
    ip -6 route show table main | sed -E 's/ expires [[:digit:]]+sec//g'
    ip netns list
    nft --stateless list ruleset
    ip xfrm state list nokeys
    ip xfrm policy list
}

cleanup() {
    local status=$? pid attempt ns
    trap - EXIT
    set +e
    for pid in "${captures[@]}"; do
        if jobs -pr | grep -Fxq "$pid"; then kill -INT "$pid"; fi
    done
    for pid in "${daemons[@]}"; do
        if jobs -pr | grep -Fxq "$pid"; then kill -TERM "$pid"; fi
    done
    for ((attempt=0; attempt<50; ++attempt)); do
        [[ -z $(jobs -pr) ]] && break
        sleep 0.1
    done
    for pid in "${captures[@]}" "${daemons[@]}"; do
        if jobs -pr | grep -Fxq "$pid"; then kill -KILL "$pid"; status=1; fi
        wait "$pid" 2>/dev/null
    done
    for ns in "${namespaces[@]}"; do ip netns del "$ns" || status=1; done
    if [[ -f $report/supervisor-before.log ]]; then
        if supervisor_snapshot >"$report/supervisor-after.log" &&
           cmp -s "$report/supervisor-before.log" "$report/supervisor-after.log"; then
            printf '%s\n' 'VP01 guest supervisor network unchanged'
        else
            diff -u "$report/supervisor-before.log" "$report/supervisor-after.log" >&2
            status=1
        fi
    fi
    if (( status != 0 )); then
        journalctl -k -b --no-pager --grep 'apparmor="DENIED".*(charon|swanctl|tcpdump)' -n 12
    fi
    (
        set -e
        cd -- "$report"
        files=(*)
        sha256sum -- "${files[@]}" >checksums.sha256
        tar -czf - -- "${files[@]}" checksums.sha256 | base64 -w76
    ) >/dev/ttyS2 || status=1
    rm -rf -- "$work"
    exit "$status"
}
mkdir "$report"
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

event() {
    local uptime rest
    read -r uptime rest </proc/uptime
    printf '%s uptime=%ss %s\n' "$(date -u +%FT%T.%3NZ)" "$uptime" "$*" | tee -a "$report/events.log"
}

link_pair() {
    local left=$1 left_if=$2 left_addr=$3 right=$4 right_if=$5 right_addr=$6
    ip -n "$left" link add "$left_if" type veth peer name "$right_if" netns "$right"
    ip -n "$left" addr add "$left_addr" dev "$left_if"
    ip -n "$right" addr add "$right_addr" dev "$right_if"
    ip -n "$left" link set "$left_if" up
    ip -n "$right" link set "$right_if" up
}

secure_peer_network() {
    local ns=$1 local_net=$2 remote_net=$3
    ip -n "$ns" link add vpvpn type xfrm dev eth_wan if_id 42
    ip -n "$ns" link set vpvpn up
    ip netns exec "$ns" nft -f - <<EOF
table inet vp01 {
    counter protected_output {}
    counter protected_forward {}
    counter ike_block {}
    chain output {
        type filter hook output priority filter;
        ip daddr $remote_net oifname != "vpvpn" counter name protected_output drop
    }
    chain forward {
        type filter hook forward priority filter; policy drop;
        ip daddr $remote_net oifname != "vpvpn" counter name protected_forward drop
        iifname "eth_lan" oifname "vpvpn" ip saddr $local_net ip daddr $remote_net accept
        iifname "vpvpn" oifname "eth_lan" ip saddr $remote_net ip daddr $local_net accept
    }
    chain input {
        type filter hook input priority filter;
    }
}
EOF
    ip netns exec "$ns" sysctl -qw net.ipv4.ip_forward=1
}

site_protected_route() {
    ip -n "$site" route add "$hub_net" dev vpvpn src "$site_lan"
}

counter_packets() {
    ip netns exec "$1" nft list counter inet vp01 "$2" |
        awk '$1=="packets" && $2 ~ /^[0-9]+$/ { value=$2; found=1 }
             END { if (!found) exit 1; print value }'
}

prepare_peer() {
    local label=$1 identity=$2 remote_id=$3 underlay=$4 remote=$5 local_ts=$6 remote_ts=$7
    local dir="$work/$label" config="$work/$label/swanctl"
    mkdir -p "$dir/run" "$config"/{private,x509,x509ca}
    cp "$work/ca.crt" "$config/x509ca/ca.crt"
    openssl req -new -newkey rsa:2048 -nodes -subj "/CN=$identity" \
        -keyout "$config/private/peer.key" -out "$dir/peer.csr" >/dev/null 2>&1
    printf 'subjectAltName=DNS:%s\nkeyUsage=critical,digitalSignature\n' "$identity" >"$dir/extensions"
    openssl x509 -req -sha256 -days 2 -in "$dir/peer.csr" -CA "$work/ca.crt" -CAkey "$work/ca.key" \
        -CAcreateserial -extfile "$dir/extensions" -out "$config/x509/peer.crt"
    openssl verify -CAfile "$work/ca.crt" -verify_hostname "$identity" "$config/x509/peer.crt"

    cat >"$dir/strongswan.conf" <<'CONF'
charon {
    load_modular = yes
    install_routes = no
    retransmit_timeout = 1
    retransmit_base = 1.5
    retransmit_tries = 2
    plugins {
        include /etc/strongswan.d/charon/*.conf
        stroke {
            load = no
        }
    }
    filelog {
        stderr {
            default = 1
        }
    }
}
CONF
    cat >"$config/swanctl.conf" <<EOF
connections {
    vp01 {
        version = 2
        local_addrs = $underlay
        remote_addrs = $remote
        proposals = aes256gcm16-prfsha256-ecp256
        mobike = no
        dpd_delay = 3s
        keyingtries = 1
        local {
            auth = pubkey
            certs = peer.crt
            id = $identity
        }
        remote {
            auth = pubkey
            id = $remote_id
        }
        children {
            protected {
                mode = tunnel
                local_ts = $local_ts
                remote_ts = $remote_ts
                if_id_in = 42
                if_id_out = 42
                esp_proposals = aes256gcm16
                start_action = none
                dpd_action = clear
            }
        }
    }
}
EOF
}

swan() {
    local label=$1 deadline=$2
    shift 2
    timeout "$deadline" unshare --mount --propagation private bash -e -c '
        mount --bind "$1/swanctl" /etc/swanctl
        mount --bind "$1/run" /run
        shift
        exec swanctl "$@" --uri unix:///run/charon.vici
    ' vp01 "$work/$label" "$@" 2>>"$report/swanctl-$label.log"
}

start_peer() {
    local label=$1 ns=$2 dir="$work/$1" pid attempt
    ip netns exec "$ns" unshare --mount --propagation private bash -e -c '
        mount --bind "$1/strongswan.conf" /etc/strongswan.conf
        mount --bind "$1/run" /run
        exec /usr/lib/ipsec/charon
    ' vp01 "$dir" >>"$report/charon-$label.log" 2>&1 &
    pid=$!
    daemons[$label]=$pid
    for ((attempt=0; attempt<100; ++attempt)); do
        [[ -S $dir/run/charon.vici ]] && break
        kill -0 "$pid" 2>/dev/null || fail "$label charon exited before VICI startup"
        sleep 0.1
    done
    [[ -S $dir/run/charon.vici ]] || fail "$label VICI startup deadline"
    swan "$label" 10s --load-all --noprompt >"$report/load-$label.log"
    grep -Fxq "loaded connection 'vp01'" "$report/load-$label.log" || fail "$label connection was not loaded"
}

stop_peer() {
    local label=$1 signal=$2 pid=${daemons[$1]} attempt code=0
    kill "-$signal" "$pid"
    for ((attempt=0; attempt<50; ++attempt)); do
        if ! jobs -pr | grep -Fxq "$pid"; then break; fi
        sleep 0.1
    done
    if jobs -pr | grep -Fxq "$pid"; then fail "$label charon shutdown deadline"; fi
    wait "$pid" 2>/dev/null || code=$?
    unset 'daemons[$label]'
    if [[ $signal == KILL ]]; then
        [[ $code == 137 ]] || fail "unexpected $label kill status $code"
    else
        [[ $code == 0 ]] || fail "unexpected $label shutdown status $code"
    fi
    rm -f -- "$work/$label/run/charon.pid" "$work/$label/run/charon.vici"
}

start_capture() {
    local capture=$1 ns=$2 interface=$3 attempt pid
    (
        ulimit -f 512
        exec ip netns exec "$ns" tcpdump -nn -Z root -p -U --immediate-mode -s 192 -i "$interface" \
            -w "$report/$capture.pcap" ip
    ) >"$report/$capture.capture.log" 2>&1 &
    pid=$!
    captures[$capture]=$pid
    for ((attempt=0; attempt<100; ++attempt)); do
        if grep -Fq 'listening on ' "$report/$capture.capture.log"; then return; fi
        kill -0 "$pid" 2>/dev/null || fail "$capture tcpdump exited during startup"
        sleep 0.1
    done
    fail "$capture tcpdump startup deadline"
}

stop_capture() {
    local capture=$1 pid=${captures[$1]} attempt
    kill -INT "$pid"
    for ((attempt=0; attempt<50; ++attempt)); do
        if ! jobs -pr | grep -Fxq "$pid"; then break; fi
        sleep 0.1
    done
    if jobs -pr | grep -Fxq "$pid"; then fail "$capture tcpdump shutdown deadline"; fi
    wait "$pid" || fail "$capture tcpdump exited abnormally"
    unset 'captures[$capture]'
    grep -Fxq '0 packets dropped by kernel' "$report/$capture.capture.log" ||
        fail "$capture missing zero-drop capture statistics"
}

count_packets() {
    tcpdump -nn -r "$report/$1.pcap" "$2" 2>/dev/null | awk 'END { print NR }'
}

probe() {
    local ns=$1 source=$2 destination=$3 count=$4
    timeout 7s ip netns exec "$ns" ping -n -c "$count" -W 1 -I "$source" "$destination"
}

expect_blocked() {
    local code=0
    probe "$1" "$2" "$service_host" 1 || code=$?
    [[ $code == 1 ]] || fail "expected no reply from $1/$2, got ping status $code"
}

controls() {
    probe "$site" "$site_wan" "$hub_wan" 1
    probe "$lan" "$lan_host" "$site_lan" 1
}

start_case() {
    event "begin $1"
    start_capture "$1-wan" "$site" eth_wan
}

finish_case() {
    local name=$1 expected_esp=$2 fwd rev clear ike control
    stop_capture "$name-wan"
    fwd=$(count_packets "$name-wan" "ip proto 50 and src host $site_wan and dst host $hub_wan")
    rev=$(count_packets "$name-wan" "ip proto 50 and src host $hub_wan and dst host $site_wan")
    clear=$(count_packets "$name-wan" "net $site_net or net $hub_net")
    ike=$(count_packets "$name-wan" "udp and (port 500 or port 4500)")
    control=$(count_packets "$name-wan" "icmp and ((icmp[icmptype] = icmp-echo and src host $site_wan and dst host $hub_wan) or (icmp[icmptype] = icmp-echoreply and src host $hub_wan and dst host $site_wan))")
    [[ $clear == 0 && $control == 2 ]] || fail "$name plaintext=$clear WAN control=$control"
    case "$expected_esp" in
        yes) (( fwd >= 4 && rev >= 4 )) || fail "$name missing bidirectional ESP" ;;
        no) [[ $fwd == 0 && $rev == 0 ]] || fail "$name unexpected ESP" ;;
        transient) (( fwd >= 1 && rev == 0 )) || fail "$name did not observe the one-way ESP while the local SA was installed" ;;
    esac
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$fwd" "$rev" "$clear" "$ike" "$control" |
        tee -a "$report/summary.tsv"
    event "pass $name"
}

require_no_child() {
    local ns=$1 state
    state=$(ip -n "$ns" xfrm state list nokeys)
    [[ -z $state ]] || fail "$ns still has XFRM states"
}

require_peer_sa() {
    local phase=$1 label=$2 identity=$3 remote=$4 local_ts=$5 remote_ts=$6
    local log="$report/$phase-$label-sas.log"
    swan "$label" 5s --list-sas >"$log"
    [[ $(grep -c 'ESTABLISHED, IKEv2' "$log") == 1 ]] || fail "$phase $label IKE count"
    [[ $(grep -c 'INSTALLED, TUNNEL, ESP:AES_GCM_16-256' "$log") == 1 ]] || fail "$phase $label CHILD count"
    grep -Fq "local  '$identity'" "$log" && grep -Fq "remote '$remote'" "$log" &&
        grep -Fq "local  $local_ts" "$log" && grep -Fq "remote $remote_ts" "$log" ||
        fail "$phase $label identity or traffic selector"
}

check_tunnel() {
    local name=$1 ns capture
    start_case "$name"
    capture="$name-service"
    start_capture "$capture" "$svc" eth_lan
    swan site 22s --initiate --child protected --timeout 20 >"$report/$name-initiate.log"
    require_peer_sa "$name" site gateway.vp01.test hub.vp01.test "$site_net" "$hub_net"
    require_peer_sa "$name" hub hub.vp01.test gateway.vp01.test "$hub_net" "$site_net"
    ip -n "$site" route get "$service_host" from "$lan_host" iif eth_lan |
        tee "$report/$name-route.log" | grep -Fq 'dev vpvpn'
    probe "$lan" "$lan_host" "$service_host" 2
    probe "$svc" "$service_host" "$lan_host" 2
    for ns in "$site" "$hub"; do
        ip -n "$ns" -s xfrm state list nokeys >"$report/$name-$ns-xfrm.log"
        ip -n "$ns" xfrm policy list >"$report/$name-$ns-policy.log"
        awk '/proto esp/ { ++esp } /lifetime current:/ { getline; if ($1 + 0 > 0) ++active }
             END { exit !(esp == 2 && active == 2) }' "$report/$name-$ns-xfrm.log" ||
            fail "$name $ns missing ESP state counters"
    done
    stop_capture "$capture"
    [[ $(count_packets "$capture" "icmp[icmptype] = icmp-echo and src host $lan_host and dst host $service_host") == 2 ]] ||
        fail "$name service did not receive original LAN source"
    [[ $(count_packets "$capture" "icmp[icmptype] = icmp-echo and src host $service_host and dst host $lan_host") == 2 ]] ||
        fail "$name service capture did not see reverse requests"
    controls
    finish_case "$name" yes
}

printf 'case\tesp_site_to_hub\tesp_hub_to_site\tplaintext\tike_udp\twan_control\n' >"$report/summary.tsv"
{
    uname -rm
    date -u +%FT%TZ
    dpkg-query -W -f='${Package} ${Version}\n' iproute2 nftables openssl strongswan-charon strongswan-swanctl tcpdump
} | tee "$report/versions.log"
modprobe xfrm_interface
supervisor_snapshot >"$report/supervisor-before.log"
for ns in "$lan" "$site" "$hub" "$svc"; do
    ip netns add "$ns"
    namespaces+=("$ns")
    ip -n "$ns" link set lo up
done
link_pair "$lan" eth_lan "$lan_host/24" "$site" eth_lan "$site_lan/24"
link_pair "$site" eth_wan "$site_wan/24" "$hub" eth_wan "$hub_wan/24"
link_pair "$hub" eth_lan "$hub_lan/25" "$svc" eth_lan "$service_host/25"
ip -n "$lan" route add default via "$site_lan" dev eth_lan
ip -n "$svc" route add default via "$hub_lan" dev eth_lan
ip -n "$site" route add default via "$hub_wan" dev eth_wan
ip -n "$hub" route add default via "$site_wan" dev eth_wan
secure_peer_network "$site" "$site_net" "$hub_net"
secure_peer_network "$hub" "$hub_net" "$site_net"
site_protected_route
ip -n "$hub" route add "$site_net" dev vpvpn src "$hub_lan"

start_case boot-no-sa
require_no_child "$site"
require_no_child "$hub"
expect_blocked "$site" "$site_lan"
expect_blocked "$lan" "$lan_host"
controls
finish_case boot-no-sa no

openssl req -new -newkey rsa:2048 -nodes -x509 -sha256 -days 3 \
    -subj /CN=VP01-Lab-CA -keyout "$work/ca.key" -out "$work/ca.crt" \
    -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' >/dev/null 2>&1
prepare_peer site gateway.vp01.test hub.vp01.test "$site_wan" "$hub_wan" "$site_net" "$hub_net"
prepare_peer hub hub.vp01.test gateway.vp01.test "$hub_wan" "$site_wan" "$hub_net" "$site_net"
start_peer hub "$hub"
start_peer site "$site"
check_tunnel tunnel-up

start_case route-loss
ip -n "$site" route del "$hub_net" dev vpvpn
require_peer_sa route-loss site gateway.vp01.test hub.vp01.test "$site_net" "$hub_net"
{
    ip -n "$site" route get "$service_host" from "$site_lan"
    ip -n "$site" route get "$service_host" from "$lan_host" iif eth_lan
} >"$report/route-loss-route.log"
[[ $(grep -Fc "via $hub_wan dev eth_wan" "$report/route-loss-route.log") == 2 ]] ||
    fail 'route-loss did not select WAN default for both paths'
output_before=$(counter_packets "$site" protected_output)
forward_before=$(counter_packets "$site" protected_forward)
expect_blocked "$site" "$site_lan"
expect_blocked "$lan" "$lan_host"
output_after=$(counter_packets "$site" protected_output)
forward_after=$(counter_packets "$site" protected_forward)
printf 'output %s -> %s\nforward %s -> %s\n' "$output_before" "$output_after" "$forward_before" "$forward_after" |
    tee "$report/route-loss-counters.log"
(( output_after > output_before && forward_after > forward_before )) || fail 'WAN guards did not drop both probes'
controls
finish_case route-loss no
site_protected_route

start_case peer-loss
stop_peer hub KILL
ip -n "$hub" xfrm state flush
ip -n "$hub" xfrm policy flush
event 'hub stopped and hub XFRM state flushed'
require_peer_sa peer-loss-transient site gateway.vp01.test hub.vp01.test "$site_net" "$hub_net"
expect_blocked "$lan" "$lan_host"
event 'first protected LAN probe had no reply'
deadline=$(( SECONDS + 20 ))
while :; do
    swan site 4s --list-sas >"$report/peer-loss-last-sas.log"
    states=$(ip -n "$site" xfrm state list nokeys)
    if [[ -z $states && ! -s $report/peer-loss-last-sas.log ]]; then break; fi
    (( SECONDS < deadline )) || fail 'DPD did not remove the site SA within its lab deadline'
    sleep 0.2
done
event 'site IKE and CHILD SA disappeared after DPD'
expect_blocked "$site" "$site_lan"
expect_blocked "$lan" "$lan_host"
controls
finish_case peer-loss transient

start_peer hub "$hub"
start_case ike-blocked
ip netns exec "$hub" nft -f - <<'EOF'
add rule inet vp01 input iifname "eth_wan" udp dport { 500, 4500 } counter name ike_block drop
EOF
initiate_status=0
swan site 12s --initiate --child protected --timeout 10 >"$report/ike-blocked-initiate.log" || initiate_status=$?
[[ $initiate_status == 1 ]] || fail "blocked IKE expected a negotiated failure, got status $initiate_status"
grep -Fq 'initiate failed:' "$report/swanctl-site.log" || fail 'blocked IKE has no initiation failure diagnostic'
blocked=$(counter_packets "$hub" ike_block)
(( blocked >= 2 && blocked <= 3 )) || fail "blocked IKE retry count $blocked"
event "IKE block matched $blocked requests"
ip netns exec "$hub" nft flush chain inet vp01 input
require_no_child "$site"
require_no_child "$hub"
expect_blocked "$site" "$site_lan"
expect_blocked "$lan" "$lan_host"
controls
finish_case ike-blocked no
[[ $(count_packets ike-blocked-wan "udp dst port 500 and src host $site_wan and dst host $hub_wan") == "$blocked" ]] ||
    fail 'WAN capture disagrees with the IKE drop counter'

start_case charon-restart
stop_peer site TERM
start_peer site "$site"
require_no_child "$site"
expect_blocked "$site" "$site_lan"
expect_blocked "$lan" "$lan_host"
controls
finish_case charon-restart no

check_tunnel reconnect
printf '%s\n' 'VP01 packet matrix verified'
