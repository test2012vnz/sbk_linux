# Sourced after the shared VP02 recovery helpers in the disposable guest.
dhcp_client="$payload/busybox"
dhcp_hook="$payload/dhcp_event.py"
set -E
trap 'printf "VP02 DHCP fixture failed during %s at line %s\n" "$case_name" "$LINENO" >&2; trap - ERR' ERR

start_dhcp_server() {
    local label=$1 address=$2 gateway=$3 dns=$4 end=$((SECONDS + 4))
    ip netns exec "$peer" dnsmasq --conf-file=/dev/null --keep-in-foreground --user=root \
        --port=0 --bind-interfaces --interface=vpwan --except-interface=lo --no-ping --dhcp-authoritative \
        "--dhcp-range=$address,$address,255.255.255.0,90s" "--dhcp-option=3,$gateway" "--dhcp-option=6,$dns" \
        "--dhcp-leasefile=$work/$label.leases" --log-dhcp --log-facility=- >"$report/dhcp-$label.log" 2>&1 &
    dhcp_server=$!
    daemons+=("$dhcp_server")
    until [[ -n $(ip netns exec "$peer" ss -lunH 'sport = :67') ]]; do
        kill -0 "$dhcp_server" && (( SECONDS < end )) || return 1
        sleep 0.05
    done
}

stop_dhcp_server() {
    kill -TERM "$dhcp_server"
    wait "$dhcp_server"
}

discovering_pid() {
    local end=$((SECONDS + 5)) pid
    while (( SECONDS < end )); do
        pid=$(awk '$1 == "VP02" && $2 == "DHCP" && $3 == "discovering" {pid=$4} END {print pid}' "$agent_log")
        if [[ $pid =~ ^[1-9][0-9]*$ && $pid != "${1:-}" ]]; then printf '%s\n' "$pid"; return 0; fi
        kill -0 "$agent_pid" || return 1
        sleep 0.05
    done
    return 1
}

signal_dhcp_client() {
    local signal=$1 pid=$2
    [[ $(readlink -f "/proc/$pid/exe") == "$dhcp_client" ]]
    [[ $(stat -Lc '%d:%i' "/proc/$pid/ns/net") == "$(stat -Lc '%d:%i' "/run/netns/$site")" ]]
    kill -s "$signal" "$pid"
}

assert_lease() {
    local address=$1 gateway=$2 dns=$3
    ip -n "$site" -4 -o addr show dev labeth0 | grep -F "inet $address/24"
    ip -n "$site" -4 route show default | grep -F "default via $gateway dev labeth0"
    grep -Fx "nameserver $dns" "$work/resolver/resolv.conf"
}

assert_wan_withdrawn() {
    local pid=$1
    wait_agent "VP02 DHCP lease_lost $pid"
    [[ -z $(ip -n "$site" -4 route show default) && -z $(ip -n "$site" -4 addr show dev labeth0) ]]
    [[ ! -e $work/resolver/resolv.conf ]]
    ip netns exec "$site" nft list chain inet sbk_nt03_filter output | grep -F 'ip daddr 203.0.113.128/25 drop'
    blocked "$site" 198.51.100.2
    blocked "$lan" 198.51.100.10
    lan_control
}

spis() {
    ip -n "$site" xfrm state list nokeys | awk '/proto esp/ {print $4}' | sort
}

healthy_controls() {
    local end=$((SECONDS + 6))
    until controls; do
        kill -0 "$agent_pid" && (( SECONDS < end )) || return 1
        sleep 0.1
    done
}

assert_vpn_rules_removed() {
    local end=$((SECONDS + 5)) rules
    while (( SECONDS < end )); do
        rules=$(ip netns exec "$site" nft list table inet sbk_nt03_filter)
        if [[ $rules == *'ip daddr 203.0.113.128/25 drop'* && $rules != *'sbk-vp02-vpn'* ]]; then return 0; fi
        kill -0 "$agent_pid" || return 1
        sleep 0.1
    done
    return 1
}

assert_wan_retained_without_vpn() {
    assert_vpn_rules_removed
    assert_lease 192.0.2.30 192.0.2.254 192.0.2.254
    healthy_controls
    blocked "$site" 198.51.100.2
    blocked "$lan" 198.51.100.10
    [[ $(spis) == "$before" ]]
}

printf 'case\tesp_out\tesp_in\tprotected_plaintext\twan_control\n' >"$report/summary.tsv"
case_name=acquire
ip -n "$site" link set labeth0 up
ip -n "$peer" addr add 192.0.2.254/24 dev vpwan
touch "$work/commands/trace-ipc"
start_manager
start_agent dhcp
manager_command status event=status revision=1 applied=false
start_capture dhcp-acquire
start_apply
client_pid=$(discovering_pid)
[[ -z $(ip -n "$site" -4 route show default) && -z $(ip -n "$site" xfrm state list nokeys) ]]
if grep -Fq 'VP02 revision applied' "$agent_log"; then
    printf '%s\n' 'VP02 accepted a receipt before DHCP bound' >&2
    exit 1
fi
start_dhcp_server initial 192.0.2.20 192.0.2.1 192.0.2.1
wait_agent "VP02 DHCP lease_bound $client_pid"
wait_agent 'VP02 revision applied 1'
manager_command status event=status revision=1 applied=true
manager_command confirm event=confirm saved=true revision=1
assert_lease 192.0.2.20 192.0.2.1 192.0.2.1
protected_up
healthy_controls
finish_capture dhcp-acquire yes 192.0.2.20
(( $(pcap_count dhcp-acquire 'udp and port 67 and port 68') >= 4 ))

case_name=renew
start_capture dhcp-renew
before=$(spis)
[[ $(wc -l <<<"$before") == 2 && -n $before ]]
stop_dhcp_server
start_dhcp_server renew 192.0.2.20 192.0.2.1 192.0.2.254
signal_dhcp_client USR1 "$client_pid"
wait_agent "VP02 DHCP lease_renewed $client_pid"
assert_lease 192.0.2.20 192.0.2.1 192.0.2.254
protected_up
healthy_controls
[[ $(spis) == "$before" ]]
finish_capture dhcp-renew yes 192.0.2.20

case_name=binding-change
start_capture dhcp-binding-change
stop_dhcp_server
start_dhcp_server changed 192.0.2.30 192.0.2.254 192.0.2.254
signal_dhcp_client USR1 "$client_pid"
assert_wan_withdrawn "$client_pid"
finish_capture dhcp-binding-change no 192.0.2.20 no
(( $(pcap_count dhcp-binding-change 'udp and port 67 and port 68') >= 2 ))

case_name=reapply
start_capture dhcp-reapply
start_apply
new_pid=$(discovering_pid "$client_pid")
wait_agent "VP02 DHCP lease_bound $new_pid"
protected_up
[[ $(grep -Fxc 'VP02 revision applied 1' "$agent_log") == 2 ]]
manager_command status event=status revision=1 applied=true confirmed_revision=1
assert_lease 192.0.2.30 192.0.2.254 192.0.2.254
healthy_controls
[[ $(spis) != "$before" ]]
finish_capture dhcp-reapply yes 192.0.2.30

# Maintenance faults exercise the locally committed revision after Manager ACK.
case_name=vici-readback-unavailable
before=$(spis)
[[ $(wc -l <<<"$before") == 2 && -n $before ]]
touch "$work/commands/vici-readback-unavailable"
assert_vpn_rules_removed
start_capture dhcp-vici-unavailable
assert_wan_retained_without_vpn
finish_capture dhcp-vici-unavailable no 192.0.2.30

for stage in replace activate; do
    case_name="vpn-rules-$stage-indeterminate"
    trigger="$work/commands/fail-vpn-after-$stage"
    touch "$trigger"
    rm -- "$work/commands/vici-readback-unavailable"
    # Each fault consumes its own trigger and pauses proof for the next cycle.
    end=$((SECONDS + 6))
    until [[ -f $work/commands/vici-readback-unavailable && ! -e $trigger ]]; do
        kill -0 "$agent_pid" && (( SECONDS < end )) || exit 1
        sleep 0.1
    done
    assert_vpn_rules_removed
    start_capture "dhcp-firewall-$stage-failed"
    assert_wan_retained_without_vpn
    finish_capture "dhcp-firewall-$stage-failed" no 192.0.2.30
done
[[ $(grep -Fxc 'VP02 backend maintenance_firewall_install' "$agent_log") -ge 2 ]]
rm -- "$work/commands/vici-readback-unavailable"
protected_up
healthy_controls

case_name=lease-loss
start_capture dhcp-lease-loss
ip -n "$site" address add 198.51.100.3/24 dev labeth1
signal_dhcp_client TERM "$new_pid"
wait_without_firewall_rule 8443
if lan_control; then exit 1; fi
ip -n "$site" address del 198.51.100.3/24 dev labeth1
end=$((SECONDS + 6))
until lan_control; do
    kill -0 "$agent_pid" && (( SECONDS < end )) || exit 1
    sleep 0.1
done
assert_wan_withdrawn "$new_pid"
# A peer broadcast confirms the WAN capture is active even with the WAN address removed.
ip netns exec "$peer" python3 -c 'import socket
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.sendto(b"vp02 capture witness", ("192.0.2.255", 18444))'
sleep 0.1
finish_capture dhcp-lease-loss no 192.0.2.30 no
(( $(pcap_count dhcp-lease-loss 'udp and dst host 192.0.2.255 and dst port 18444') >= 1 ))
stop_agent
stop_manager
stop_dhcp_server
export_packet_evidence
printf '%s\n' 'VP02 DHCP packet checkpoint verified'
trap - ERR
