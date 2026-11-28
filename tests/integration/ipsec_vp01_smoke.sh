#!/usr/bin/env bash
set -euo pipefail
umask 077

case "$(systemd-detect-virt --vm)" in
    kvm|qemu) ;;
    *) printf '%s\n' 'VP01 requires a disposable QEMU Linux guest' >&2; exit 1 ;;
esac
(( EUID == 0 )) || exit 1

work=$(mktemp -d /tmp/sbk-vp01-guest.XXXXXXXX)
site="vp01-site-$$"
peer="vp01-peer-$$"
namespaces=()
daemons=()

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
    local status=$? pid tries namespace log
    trap - EXIT
    set +e
    if (( status != 0 )); then
        for log in "$work"/*/charon.log; do
            [[ -f $log ]] && tail -n 45 "$log"
        done
        journalctl -k -b --no-pager --grep 'apparmor="DENIED".*(charon|swanctl)' -n 12
    fi
    for pid in "${daemons[@]}"; do
        if jobs -pr | grep -Fxq "$pid"; then kill -TERM "$pid"; fi
    done
    for ((tries=0; tries<50; ++tries)); do
        [[ -z $(jobs -pr) ]] && break
        sleep 0.1
    done
    for pid in "${daemons[@]}"; do
        if jobs -pr | grep -Fxq "$pid"; then kill -KILL "$pid"; status=1; fi
        wait "$pid" 2>/dev/null
    done
    for namespace in "${namespaces[@]}"; do
        ip netns del "$namespace" || status=1
    done
    if [[ -f $work/before ]]; then
        if supervisor_snapshot >"$work/after" && cmp -s "$work/before" "$work/after"; then
            printf '%s\n' 'VP01 guest supervisor network unchanged'
        else
            printf '%s\n' 'VP01 guest supervisor network differs' >&2
            diff -u "$work/before" "$work/after" >&2
            status=1
        fi
    fi
    rm -rf -- "$work"
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

printf 'VP01 guest kernel %s\n' "$(uname -rm)"
printf 'VP01 guest UTC %s\n' "$(date -u +%FT%TZ)"
dpkg-query -W -f='${Package} ${Version}\n' iproute2 nftables openssl strongswan-charon strongswan-swanctl
modprobe xfrm_interface
supervisor_snapshot >"$work/before"

for namespace in "$site" "$peer"; do
    ip netns add "$namespace"
    namespaces+=("$namespace")
    ip -n "$namespace" link set lo up
done
ip -n "$site" link add vpwan type veth peer name vppeer
ip -n "$site" link set vppeer netns "$peer"
ip -n "$peer" link set vppeer name vpwan

prepare_network() {
    local ns=$1 underlay=$2 local_address=$3 protected=$4
    ip -n "$ns" addr add "$underlay/24" dev vpwan
    ip -n "$ns" link set vpwan up
    ip -n "$ns" addr add "$local_address/32" dev lo
    ip -n "$ns" link add vpvpn type xfrm dev vpwan if_id 42
    ip -n "$ns" link set vpvpn up
    ip netns exec "$ns" nft -f - <<EOF
table inet vp01 {
    chain output {
        type filter hook output priority filter;
        ip daddr $protected oifname != "vpvpn" counter drop
    }
    chain forward {
        type filter hook forward priority filter; policy drop;
    }
}
EOF
    ip -n "$ns" route add "$protected" dev vpvpn src "$local_address"
    ip -n "$ns" -d link show vpvpn
    ip -n "$ns" route get "${5}" from "$local_address" | grep -F 'dev vpvpn'
}
if [[ ${SBK_VP02_BACKEND:-0} != 1 ]]; then
    prepare_network "$site" 192.0.2.2 198.51.100.2 203.0.113.128/25 203.0.113.145
fi
prepare_network "$peer" 192.0.2.1 203.0.113.145 198.51.100.0/24 198.51.100.2
if [[ ${SBK_VP02_BACKEND:-0} != 1 ]]; then
    timeout 8s ip netns exec "$site" ping -n -c 1 -W 3 192.0.2.1
fi

openssl req -new -newkey rsa:2048 -nodes -x509 -sha256 -days 3 \
    -subj /CN=VP01-Lab-CA -keyout "$work/ca.key" -out "$work/ca.crt" \
    -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' >/dev/null 2>&1

prepare_peer() {
    local dir=$1 identity=$2 remote_id=$3 underlay=$4 remote=$5 local_ts=$6 remote_ts=$7
    local unique=${8:-}
    local config="$dir/swanctl"
    mkdir -p "$dir/run" "$config"/{private,x509,x509ca}
    cp "$work/ca.crt" "$config/x509ca/ca.crt"
    openssl req -new -newkey rsa:2048 -nodes -subj "/CN=$identity" \
        -keyout "$config/private/peer.key" -out "$dir/peer.csr" >/dev/null 2>&1
    printf 'subjectAltName=DNS:%s\nkeyUsage=critical,digitalSignature\n' "$identity" >"$dir/extensions"
    openssl x509 -req -sha256 -days 2 -in "$dir/peer.csr" -CA "$work/ca.crt" -CAkey "$work/ca.key" \
        -CAcreateserial -extfile "$dir/extensions" -out "$config/x509/peer.crt"

    cat >"$dir/strongswan.conf" <<'CONF'
charon {
    load_modular = yes
    install_routes = no
    plugins {
        include /etc/strongswan.d/charon/*.conf
        stroke {
            load = no
        }
    }
}
CONF
    if [[ ${SBK_VP02_BACKEND:-0} == 1 ]]; then
        # Net-agent owns protected routes. Charon otherwise adds a policy rule
        # for its routing table at startup even with install_routes disabled.
        cat >>"$dir/strongswan.conf" <<'CONF'
charon {
    routing_table = 0
}
CONF
    fi
    if [[ ${SBK_VP02_AUTH:-0} == 1 ]]; then
        cat >>"$dir/strongswan.conf" <<'CONF'
charon {
    filelog {
        stderr {
            default = 1
            flush_line = yes
        }
    }
}
CONF
    fi
    cat >"$config/swanctl.conf" <<EOF
connections {
    vp01 {
        version = 2
        local_addrs = $underlay
        remote_addrs = $remote
        ${unique:+unique = $unique}
        proposals = aes256gcm16-prfsha256-ecp256
        mobike = no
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
            }
        }
    }
}
EOF
}
prepare_peer "$work/site" gateway.vp01.test hub.vp01.test 192.0.2.2 192.0.2.1 198.51.100.0/24 203.0.113.128/25
prepare_peer "$work/peer" hub.vp01.test gateway.vp01.test 192.0.2.1 "${SBK_VP02_PEER_REMOTE:-192.0.2.2}" \
    203.0.113.128/25 198.51.100.0/24 "${SBK_VP02_PEER_UNIQUE:-}"

swan() {
    local dir=$1 deadline=$2
    shift 2
    timeout "$deadline" unshare --mount --propagation private bash -e -c '
        mount --bind "$1/swanctl" /etc/swanctl
        mount --bind "$1/run" /run
        shift
        exec swanctl "$@" --uri unix:///run/charon.vici
    ' vp01 "$dir" "$@"
}

start_peer() {
    local ns=$1 dir=$2 pid attempt
    ip netns exec "$ns" unshare --mount --propagation private bash -e -c '
        mount --bind "$1/strongswan.conf" /etc/strongswan.conf
        mount --bind "$1/run" /run
        exec /usr/lib/ipsec/charon
    ' vp01 "$dir" >"$dir/charon.log" 2>&1 &
    pid=$!
    last_charon_pid=$pid
    daemons+=("$pid")
    for ((attempt=0; attempt<100; ++attempt)); do
        [[ -S $dir/run/charon.vici ]] && break
        if ! kill -0 "$pid" 2>/dev/null; then
            printf 'VP01 charon exited before opening VICI in %s\n' "$ns" >&2
            return 1
        fi
        sleep 0.1
    done
    [[ -S $dir/run/charon.vici ]]
    if [[ ${SBK_VP02_BACKEND:-0} == 1 && $ns == "$site" ]]; then
        swan "$dir" 10s --load-creds --noprompt
    else
        swan "$dir" 10s --load-all --noprompt | tee "$dir/load.log"
        grep -Fxq "loaded connection 'vp01'" "$dir/load.log"
    fi
}
start_peer "$peer" "$work/peer"
hub_charon_pid=$last_charon_pid
start_peer "$site" "$work/site"
if [[ ${SBK_VP02_BACKEND:-0} != 1 ]]; then
swan "$work/site" 30s --initiate --child protected --timeout 20

for dir in "$work/site" "$work/peer"; do
    swan "$dir" 5s --list-sas >"$dir/sas"
    cat "$dir/sas"
    [[ $(grep -c 'ESTABLISHED, IKEv2' "$dir/sas") == 1 ]]
    [[ $(grep -c 'INSTALLED, TUNNEL' "$dir/sas") == 1 ]]
done

timeout 10s ip netns exec "$site" ping -n -c 2 -W 3 -I 198.51.100.2 203.0.113.145
timeout 10s ip netns exec "$peer" ping -n -c 2 -W 3 -I 203.0.113.145 198.51.100.2
for namespace in "$site" "$peer"; do
    ip -n "$namespace" -s xfrm state list nokeys >"$work/$namespace.xfrm"
    cat "$work/$namespace.xfrm"
    ip -n "$namespace" xfrm policy list
    awk '/proto esp/ { ++esp } /lifetime current:/ { getline; if ($1 + 0 > 0) ++active }
         END { exit !(esp == 2 && active == 2) }' "$work/$namespace.xfrm"
done
printf '%s\n' 'VP01 two peers one CHILD SA bidirectional traffic verified'
fi
