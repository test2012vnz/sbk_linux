# Sourced after the common VP02 guest link setup.
payload=/var/tmp/sbk-vp02
report=${SBK_VP02_REPORT:-$work/report}
lan="vp02-lan-$$"
mkdir -p -m 0700 "$report" "$work/ipc" "$work/keys" "$work/config"
config_root=${SBK_VP02_CONFIG_ROOT:-$work/config}
ip netns add "$lan"
namespaces+=("$lan")
ip -n "$site" link add lanrelay type veth peer name lanhost netns "$lan"
ip -n "$site" link set lanrelay up
ip -n "$lan" address add 198.51.100.10/24 dev lanhost
ip -n "$lan" link set lanhost up
ip -n "$lan" route add default via 198.51.100.2
ip -n "$peer" address add 203.0.113.11/32 dev vpwan
for direction in 'lanpeer lanrelay' 'lanrelay lanpeer'; do
    read -r from to <<<"$direction"
    ip netns exec "$site" tc qdisc add dev "$from" ingress
    ip netns exec "$site" tc filter add dev "$from" ingress matchall action mirred egress redirect dev "$to"
done

python3 - "$payload" "${SBK_VP02_DHCP:-0}" <<'PY'
from pathlib import Path
import json
import sys
root = Path(sys.argv[1])
enabled_path = root / 'network-enabled.json'
disabled = json.loads(enabled_path.read_text())
if sys.argv[2] == '1':
    next(p for p in disabled['ethernet'] if p['role'] == 'wan')['ipv4'] = {'mode': 'dhcp'}
    enabled_path.write_text(json.dumps(disabled))
disabled['ipsec']['enabled'] = False
disabled['firewall']['vpn_acl'] = []
(root / 'network-disabled.json').write_text(json.dumps(disabled))
PY
"$payload/manager" keys "$work/keys"
ip netns exec "$site" python3 -m http.server --bind 0.0.0.0 8443 >"$work/site-server.log" 2>&1 &
daemons+=("$!")
ip netns exec "$peer" python3 -m http.server --bind 0.0.0.0 18443 >"$work/peer-server.log" 2>&1 &
daemons+=("$!")

json_check() {
    python3 -c 'import json,sys
j=json.load(sys.stdin)
for term in sys.argv[1:]:
    key, value = term.split("=", 1)
    assert str(j.get(key)).lower() == value.lower(), j' "$@"
}

manager_event() {
    IFS= read -r -t 10 manager_last <&"$manager_out" || return 1
    printf '%s\n' "$manager_last" | tee -a "$report/${manager_log:-manager.log}"
    json_check "$@" <<<"$manager_last"
}

start_apply() {
    local end=$((SECONDS + 8))
    while (( SECONDS < end )); do
        manager_command apply event=apply
        if [[ $manager_last == *'"accepted":true'* ]]; then return 0; fi
        # OwnerOutcome::unavailable or busy can occur while the transport reopens.
        if [[ $manager_last != *'"retryable":true'* ]]; then return 1; fi
        sleep 0.2
    done
    return 1
}

manager_command() {
    local command=$1
    shift
    printf '%s\n' "$command" >&"$manager_in"
    manager_event "$@"
}

start_manager() {
    coproc VP02_MANAGER { exec ip netns exec "$site" "$payload/manager" serve-v2 "$work/ipc" "$work/keys" "$config_root" "$payload"; }
    manager_pid=$VP02_MANAGER_PID
    daemons+=("$manager_pid")
    exec {manager_out}<&"${VP02_MANAGER[0]}" {manager_in}>&"${VP02_MANAGER[1]}"
    manager_event event=listening
}

stop_manager() {
    printf 'quit\n' >&"$manager_in"
    wait "$manager_pid"
    exec {manager_out}<&- {manager_in}>&-
}

wait_agent() {
    local message=$1 end=$((SECONDS + 12))
    until grep -Fxq "$message" "$agent_log"; do
        kill -0 "$agent_pid" && (( SECONDS < end )) || return 1
        sleep 0.1
    done
}

apply_after_restart() {
    local revision=$1 marker="VP02 revision applied $1" before attempt end
    before=$(grep -Fxc "$marker" "$agent_log" || true)
    for attempt in 1 2 3; do
        start_apply
        end=$((SECONDS + 8))
        while (( SECONDS < end )); do
            if (( $(grep -Fxc "$marker" "$agent_log" || true) > before )); then return 0; fi
            kill -0 "$agent_pid" || return 1
            sleep 0.1
        done
        # Registration can invalidate a delivery admitted to the old session.
        # Start another attempt only after Manager reports no active or applied work.
        manager_command status event=status "revision=$revision" applying=false applied=false
        printf 'VP02 restart apply attempt %s ended without an applied receipt\n' "$attempt" | tee -a "$report/restart-attempts.log"
    done
    return 1
}

start_agent() {
    local -a supervisor_launch=()
    if [[ ${SBK_VP02_DHCP:-0} != 1 && ${SBK_VP02_REBOOT:-0} != 1 && ${SBK_VP02_AUTH:-0} != 1 ]]; then
        supervisor_launch=(setsid)
    fi
    agent_log="$report/agent-$1.log"
    : >"$agent_log"
    "${supervisor_launch[@]}" ip netns exec "$site" env LD_LIBRARY_PATH="$payload" "$payload/backend" \
        "$payload/lab-2eth.hardware.json" "$supervisor_device" "$supervisor_inode" "$tag" \
        "$work/site/run/charon.vici" "$(command -v nft)" "/run/netns/$peer" "$peer_index" \
        "${dhcp_client:-/usr/bin/false}" "${dhcp_hook:-/usr/bin/false}" "$work/resolver" "$work/site/swanctl/x509/peer.crt" \
        "$work/site/swanctl/x509ca/ca.crt" "$work/commands" "$work/ipc" "$work/keys" > >(tee "$agent_log") 2>&1 &
    agent_pid=$!
    daemons+=("$agent_pid")
    wait_agent 'VP02 IPC registered'
}

stop_agent() {
    touch "$work/commands/stop"
    wait "$agent_pid"
    rm -- "$work/commands/stop"
    ip netns exec "$site" nft list chain inet sbk_nt03_filter output | grep -F 'ip daddr 203.0.113.128/25 drop'
}

probe() {
    timeout 3s ip netns exec "$1" ping -n -c 1 -W 1 -I "$2" "${3:-203.0.113.145}"
}

protected_up() {
    local end=$((SECONDS + 8))
    until probe "$site" 198.51.100.2 && probe "$lan" 198.51.100.10; do
        kill -0 "$agent_pid" && (( SECONDS < end )) || return 1
    done
}

blocked() {
    local status=0
    probe "$@" || status=$?
    [[ $status == 1 ]]
}

lan_control() {
    timeout 3s ip netns exec "$lan" python3 -c 'import socket; socket.create_connection(("198.51.100.2",8443),1).close()'
}

wait_lan_control() {
    local end=$((SECONDS + 6))
    until lan_control; do
        kill -0 "$agent_pid" && (( SECONDS < end )) || return 1
        sleep 0.1
    done
}

wait_without_firewall_rule() {
    local pattern=$1 rules end=$((SECONDS + 6))
    while (( SECONDS < end )); do
        rules=$(ip netns exec "$site" nft list table inet sbk_nt03_filter) || return 1
        if [[ $rules == *'ip daddr 203.0.113.128/25 drop'* && $rules != *"$pattern"* ]]; then return 0; fi
        kill -0 "$agent_pid" || return 1
        sleep 0.1
    done
    return 1
}

controls() {
    lan_control &&
    timeout 3s ip netns exec "$site" python3 -c 'import socket; socket.create_connection(("192.0.2.1",18443),1).close()' &&
    timeout 3s ip netns exec "$lan" python3 -c 'import socket; socket.create_connection(("203.0.113.11",18443),1).close()'
}

start_capture() {
    local name=$1 end=$((SECONDS + 5))
    (
        ulimit -f 128
        exec ip netns exec "$site" tcpdump -nn -Z root -p -U --immediate-mode -s 192 -i labeth0 -w "$report/$name.pcap" ip
    ) >"$report/$name.capture.log" 2>&1 &
    capture_pid=$!
    daemons+=("$capture_pid")
    until grep -Fqs 'listening on ' "$report/$name.capture.log"; do
        if ! kill -0 "$capture_pid" 2>/dev/null || (( SECONDS >= end )); then
            cat "$report/$name.capture.log" >&2
            return 1
        fi
        sleep 0.1
    done
}

pcap_count() {
    local observed
    if ! observed=$(set -o pipefail; tcpdump -nn -r "$report/$1.pcap" "$2" 2>/dev/null | awk 'END {print NR}'); then
        printf 'VP02 cannot read packet capture %s\n' "$1" >&2
        return 1
    fi
    printf '%s\n' "$observed"
}

finish_capture() {
    local name=$1 expected_esp=$2 wan=${3:-192.0.2.2} expected_control=${4:-yes} end=$((SECONDS + 5))
    kill -INT "$capture_pid"
    while jobs -pr | grep -Fxq "$capture_pid"; do
        (( SECONDS < end )) || return 1
        sleep 0.1
    done
    wait "$capture_pid"
    grep -Fxq '0 packets dropped by kernel' "$report/$name.capture.log"
    local sent received plaintext control seen captured esp
    local protected_filter='net 198.51.100.0/24 or net 203.0.113.128/25'
    if [[ $name == expanded-guard || $name == ack-permanently-lost ]]; then
        protected_filter+=' or net 203.0.113.64/26'
    fi
    sent=$(pcap_count "$name" "ip proto 50 and src host $wan and dst host 192.0.2.1") || return 1
    received=$(pcap_count "$name" "ip proto 50 and src host 192.0.2.1 and dst host $wan") || return 1
    plaintext=$(pcap_count "$name" "$protected_filter") || return 1
    control=$(pcap_count "$name" 'tcp and port 18443') || return 1
    seen=$(pcap_count "$name" 'ip') || return 1
    captured=$(awk '/ packets? captured$/ {print $1}' "$report/$name.capture.log")
    if [[ $seen != "$captured" || $plaintext != 0 ]]; then
        printf '%s capture mismatch, pcap=%s counter=%s plaintext=%s\n' "$name" "$seen" "$captured" "$plaintext" >&2
        return 1
    fi
    (( seen < 512 ))
    if [[ $expected_control == yes ]]; then (( control >= 2 )); else (( control == 0 )); fi
    if [[ $expected_esp == yes ]]; then
        (( sent >= 2 && received >= 2 )) || return 1
    else
        esp=$(pcap_count "$name" 'ip proto 50') || return 1
        (( esp == 0 )) || return 1
    fi
    printf '%s\t%s\t%s\t%s\t%s\n' "$name" "$sent" "$received" "$plaintext" "$control" | tee -a "$report/summary.tsv"
}

export_packet_evidence() {
    (cd "$report" && sha256sum -- *.pcap *.log summary.tsv > checksums.sha256 &&
        tar -czf - -- *.pcap *.log summary.tsv checksums.sha256) | base64 -w0 >/dev/ttyS2
    printf '\n' >/dev/ttyS2
}

if [[ ${SBK_VP02_DHCP:-0} != 1 && ${SBK_VP02_REBOOT:-0} != 1 && ${SBK_VP02_AUTH:-0} != 1 ]]; then
set -E
trap 'printf "VP02 recovery fixture failed at line %s (%s)\n" "$LINENO" "$BASH_COMMAND" >&2' ERR
for phase in slow-write slow-ack; do
    gate_ns="vp02-gate-$phase-$$"
    ip netns add "$gate_ns"
    namespaces+=("$gate_ns")
    ip -n "$gate_ns" link set lo up
    gate_helper="$work/nft-$phase"
    gate_log="$report/gate-$phase.log"
    {
        printf '#!/bin/bash\nset -euo pipefail\nphase=%q\nnft=%q\nlog=%q\n' "$phase" "$(command -v nft)" "$gate_log"
        cat <<'NFT_GATE'
if [[ $1 != -f ]]; then exec "$nft" "$@"; fi
batch=$(cat)
if [[ $batch == *'add element inet sbk_nt03_filter live_marks'* ]]; then
    printf '%s\n' 'grant write requested' >>"$log"
    if [[ $phase == slow-write ]]; then sleep 0.7; fi
    "$nft" -f - <<<"$batch"
    printf '%s\n' 'grant committed by nft' >>"$log"
    if [[ $phase == slow-ack ]]; then sleep 0.7; fi
    exit 0
fi
if [[ $phase == slow-ack && $batch == 'flush set inet sbk_nt03_filter live_marks' ]]; then
    printf '%s\n' 'cleanup unavailable' >>"$log"
    exit 1
fi
exec "$nft" -f - <<<"$batch"
NFT_GATE
    } >"$gate_helper"
    chmod 0700 "$gate_helper"
    ip netns exec "$gate_ns" env LD_LIBRARY_PATH="$payload" "$payload/backend" gate-horizon \
        "$supervisor_device" "$supervisor_inode" "$gate_helper" "$phase" | tee -a "$gate_log"
    grep -Fx 'grant write requested' "$gate_log"
    if [[ $phase == slow-ack ]]; then
        grep -Fx 'grant committed by nft' "$gate_log"
        grep -Fx 'cleanup unavailable' "$gate_log"
    elif grep -Fq 'grant committed by nft' "$gate_log"; then exit 1; fi
done
printf 'case\tesp_out\tesp_in\tprotected_plaintext\twan_control\n' >"$report/summary.tsv"
start_manager
start_agent original
manager_command status event=status revision=1 confirmed_revision=0 applied=false
[[ -z $(ip -n "$site" -4 route show table main) && -z $(ip -n "$site" xfrm state list nokeys) ]]
start_apply
wait_agent 'VP02 revision applied 1'
protected_up
manager_command confirm event=confirm saved=true revision=1
manager_command status event=status revision=1 applied=true confirmed_revision=1
start_capture tunnel-up
protected_up
controls
finish_capture tunnel-up yes

start_capture route-loss
ip -n "$site" route del 203.0.113.128/25 dev sbk-vp02-vpn
ip -n "$site" route get 203.0.113.145 from 198.51.100.2 | grep -F 'dev labeth0'
ip -n "$site" route get 203.0.113.145 from 198.51.100.10 iif labeth1 | grep -F 'dev labeth0'
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
controls
finish_capture route-loss no
ip -n "$site" route add 203.0.113.128/25 dev sbk-vp02-vpn src 198.51.100.2 proto static scope link
protected_up

# A more-specific competing route leaves the owned VPN route installed.
ip -n "$site" route add 203.0.113.145/32 via 192.0.2.1 dev labeth0
wait_without_firewall_rule sbk-vp02-vpn
start_capture route-competition
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
controls
finish_capture route-competition no
ip -n "$site" route del 203.0.113.145/32 via 192.0.2.1 dev labeth0
protected_up

ip -n "$site" rule add pref 100 iif labeth1 lookup main
wait_without_firewall_rule sbk-vp02-vpn
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
controls
ip -n "$site" rule del pref 100 iif labeth1 lookup main
protected_up

# Keep WAN link identity and reachability while changing its configured address.
ip -n "$site" address add 192.0.2.3/24 dev labeth0
wait_without_firewall_rule 18443
lan_control
if timeout 3s ip netns exec "$site" python3 -c 'import socket; socket.create_connection(("192.0.2.1",18443),1).close()'; then exit 1; fi
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
ip -n "$site" address del 192.0.2.3/24 dev labeth0
protected_up
controls

manager_command save-disabled event=save saved=true revision=2
start_apply
wait_agent 'VP02 revision applied 2'
manager_command status event=status revision=2 applied=true confirmed_revision=1
start_capture disabled
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
controls
finish_capture disabled no

cp -- "$payload/network-enabled.json" "$work/network-before-candidate.json"
python3 - "$payload/network-enabled.json" <<'PY'
from pathlib import Path
import json
import sys
path = Path(sys.argv[1])
candidate = json.loads(path.read_text())
next(p for p in candidate['ethernet'] if p['role'] == 'lan')['ipv4']['address'] = '198.51.100.3'
next(rule for rule in candidate['firewall']['vpn_acl'] if rule['direction'] == 'gateway_output')['source'] = '198.51.100.3/32'
path.write_text(json.dumps(candidate))
PY
manager_command save-candidate event=save saved=true revision=3
cp -- "$work/network-before-candidate.json" "$payload/network-enabled.json"
start_apply
wait_agent 'VP02 revision failed 3'
manager_command status event=status revision=3 failed=true confirmed_revision=1
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
ip -n "$site" -4 -o address show dev labeth1 | grep -F 'inet 198.51.100.2/24'
wait_lan_control
wait_without_firewall_rule 18443
# Continue after the initial authorisation horizon to prove the LAN-only refresh.
sleep 4
wait_lan_control
stop_agent
stop_manager

start_manager
manager_command status event=status revision=3 applied=false confirmed_revision=1
manager_command recover event=recover saved=true revision=4
manager_command status event=status revision=4 applied=false confirmed_revision=1 'site_name=VP02 current site'
start_agent restarted
start_apply
wait_agent 'VP02 revision applied 4'
protected_up
manager_command confirm event=confirm saved=true revision=4
manager_command status event=status revision=4 applied=true confirmed_revision=4
start_capture recovered
protected_up
controls
finish_capture recovered yes
dut_charon_pid=$last_charon_pid

# Reopen only after a fresh observation of the same pinned daemon and CHILD.
touch "$work/commands/vici-socket-disconnected"
wait_without_firewall_rule sbk-vp02-vpn
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
controls
rm -- "$work/commands/vici-socket-disconnected"
protected_up
printf '%s\n' 'VP02 VICI socket reconnect to the same daemon verified' | tee "$report/vici-reconnect.log"

stop_dut_peer() {
    kill -TERM "$dut_charon_pid"
    wait "$dut_charon_pid"
    if [[ -S $work/site/run/charon.vici ]]; then rm -- "$work/site/run/charon.vici"; fi
}

start_dut_peer() {
    start_peer "$site" "$work/site"
    dut_charon_pid=$last_charon_pid
}

stop_dut_peer
wait_without_firewall_rule sbk-vp02-vpn
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
controls
start_dut_peer
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
apply_after_restart 4
protected_up
printf '%s\n' 'VP02 daemon restart required a new apply' | tee -a "$report/vici-reconnect.log"

# The supervisor owns this disposable namespace and quiesces the writer and its nft helper.
target_identity=$(stat -Lc '%d:%i' "/run/netns/$site")
[[ $(ip -n "$site" xfrm state list nokeys) == *'proto esp'* ]]
[[ $(ps -p "$agent_pid" -o pgid=,sid= | awk '{print $1, $2}') == "$agent_pid $agent_pid" ]]
kill -KILL -- "-$agent_pid"
crash_status=0
wait "$agent_pid" || crash_status=$?
[[ $crash_status == 137 && $(stat -Lc '%d:%i' "/run/netns/$site") == "$target_identity" ]]
end=$((SECONDS + 3))
while true; do
    live_helpers=$(ps -e -o pgid=,stat= | awk -v group="$agent_pid" '$1 == group && $2 !~ /^Z/')
    [[ -z $live_helpers ]] && break
    (( SECONDS < end )) || exit 1
    sleep 0.05
done
contain_crash() {
    ip netns exec "$site" env LD_LIBRARY_PATH="$payload" "$payload/backend" contain-crashed-owner \
        "$supervisor_device" "$supervisor_inode" "$1" "$(command -v nft)"
}
if contain_crash ffffffffffffffffffffffffffffffff; then exit 1; fi
contain_crash "$tag"
start_capture crash-guard
for chain in output forward; do
    rules=$(ip netns exec "$site" nft list chain inet sbk_nt03_filter "$chain")
    [[ $rules == *'ip daddr 203.0.113.128/25 drop'* ]]
done
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
ip netns exec "$peer" python3 -c 'import socket
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.sendto(b"VP02 crash guard witness", ("192.0.2.255", 18444))'
sleep 0.1
finish_capture crash-guard no 192.0.2.2 no
(( $(pcap_count crash-guard 'udp and dst port 18444') >= 1 ))
stop_dut_peer
[[ -z $(ip -n "$site" xfrm state list nokeys) && -z $(ip -n "$site" xfrm policy list) ]]
vpn_link=$(ip -n "$site" -d -j link show dev sbk-vp02-vpn)
vpn_routes=$(ip -n "$site" -4 -j route show table all dev sbk-vp02-vpn)
python3 - "$tag" "$vpn_link" "$vpn_routes" <<'PY'
import json
import sys
tag, link_json, route_json = sys.argv[1:]
link, = json.loads(link_json)
info = link['linkinfo']
assert link['ifalias'] == 'sbk-vp02:' + tag and info['info_kind'] == 'xfrm'
assert int(str(info['info_data']['if_id']), 0) == 42
route, = json.loads(route_json)
assert route['dst'] == '203.0.113.128/25' and route['protocol'] == 'static'
assert route['scope'] == 'link' and route['prefsrc'] == '198.51.100.2'
assert 'gateway' not in route and 'nexthops' not in route
PY
[[ $(ip netns exec "$site" cat /sys/class/net/sbk-vp02-vpn/iflink) == "$(ip netns exec "$site" cat /sys/class/net/labeth0/ifindex)" ]]
ip -n "$site" -d link show dev labeth0 | grep -F "alias sbk-net-agent:$tag:labeth0"
ip -n "$site" -d link show dev labeth1 | grep -F "alias sbk-net-agent:$tag:labeth1"
ip -n "$site" link del dev sbk-vp02-vpn
ip -n "$site" route del default via 192.0.2.1 dev labeth0 proto static
ip -n "$site" address del 192.0.2.2/24 dev labeth0
ip -n "$site" address del 198.51.100.2/24 dev labeth1
start_dut_peer
[[ $(stat -Lc '%d:%i' "/run/netns/$site") == "$target_identity" ]]
start_agent crash-restarted
apply_after_restart 4
protected_up
controls
printf '%s\n' 'VP02 crash recovery reapplied in the original namespace' | tee "$report/crash-recovery.log"

# Keep every ACK from the coordinator until it fences and restores the journal.
manager_command save-expanded event=save saved=true revision=5
touch "$work/commands/discard-applied-ack"
start_apply
wait_agent 'VP02 discarded applied ACK 5'
manager_command confirm event=confirm saved=true revision=5
wait_agent 'VP02 contained revision 5'
if grep -Fxq 'VP02 revision applied 5' "$agent_log"; then exit 1; fi
wait_lan_control
wait_without_firewall_rule 18443
start_capture ack-permanently-lost
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
finish_capture ack-permanently-lost no 192.0.2.2 no
stop_agent
stop_manager
rm -- "$work/commands/discard-applied-ack"
start_manager
manager_command status event=status revision=5 confirmed_revision=5 applied=false
printf '%s\n' 'VP02 confirmed revision survived reload after terminal ACK loss and rollback' | tee "$report/confirm-after-rollback.log"
start_agent expanded
start_apply
wait_agent 'VP02 revision applied 5'
manager_command status event=status revision=5 applied=true confirmed_revision=5
for chain in output forward; do
    rules=$(ip netns exec "$site" nft list chain inet sbk_nt03_filter "$chain")
    grep -F 'ip daddr 203.0.113.128/25 drop' <<<"$rules"
    grep -F 'ip daddr 203.0.113.64/26 drop' <<<"$rules"
done
ip -n "$peer" address add 203.0.113.65/32 dev vpwan
start_capture expanded-guard
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
blocked "$site" 198.51.100.2 203.0.113.65
blocked "$lan" 198.51.100.10 203.0.113.65
controls
finish_capture expanded-guard no
stop_agent
stop_manager

export_packet_evidence
printf '%s\n' 'VP02 recovery packet checkpoint verified'
trap - ERR
fi
