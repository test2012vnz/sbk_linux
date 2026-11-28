# Sourced after the common VP02 guest link setup.
touch "$work/backend.log"

env LD_LIBRARY_PATH=/var/tmp/sbk-vp02 ip netns exec "$site" /var/tmp/sbk-vp02/backend \
    /var/tmp/sbk-vp02/hardware.json "$supervisor_device" "$supervisor_inode" "$tag" \
    "$work/site/run/charon.vici" "$(command -v nft)" "/run/netns/$peer" "$peer_index" \
    /usr/bin/false /usr/bin/false "$work/resolver" "$work/site/swanctl/x509/peer.crt" \
    "$work/site/swanctl/x509ca/ca.crt" "$work/commands" > >(tee "$work/backend.log") 2>&1 &
backend_pid=$!
daemons+=("$backend_pid")

wait_revision() {
    local rev=$1 end=$((SECONDS + 10))
    until grep -Fxq "VP02 revision applied $rev" "$work/backend.log"; do
        kill -0 "$backend_pid" && (( SECONDS < end )) || return 1
        sleep 0.1
    done
}
if ! wait_revision 1; then
    ip -n "$site" -details -json link show
    ip -n "$site" -4 -details route show table all
    ip netns exec "$site" nft -j -s -n list ruleset
    ip netns exec "$site" sysctl net.ipv4.ip_forward net.ipv4.conf.all.accept_redirects
    ip netns exec "$site" sh -c 'grep -H . /proc/sys/net/ipv4/conf/*/forwarding'
    exit 1
fi
end=$((SECONDS + 12))
ping_protected() { timeout 2s ip netns exec "$site" ping -n -c 1 -W 1 -I 198.51.100.2 203.0.113.145; }
until ping_protected; do
    kill -0 "$backend_pid" && (( SECONDS < end )) || exit 1
done
ip -n "$site" route get 203.0.113.145 from 198.51.100.2 | grep -F 'dev sbk-vp02-vpn'
ip -n "$site" route get 192.0.2.1 from 192.0.2.2 | grep -F 'dev labeth0'
ip -n "$site" xfrm state list nokeys | grep -F 'proto esp'
printf '%s\n' 'VP02 authorized probe carried over XFRM'

ip -n "$site" route del 203.0.113.128/25 dev sbk-vp02-vpn
ip -n "$site" route get 203.0.113.145 from 198.51.100.2 | grep -F 'dev labeth0'
if ping_protected; then exit 1; fi
end=$((SECONDS + 5))
until ip netns exec "$site" nft -j list chain inet sbk_nt03_filter output >"$work/guard.json" &&
    ! grep -Fq 'sbk-vp02-vpn' "$work/guard.json"; do
    kill -0 "$backend_pid" && (( SECONDS < end )) || exit 1
    sleep 0.1
done
printf '%s\n' 'VP02 lost route withdrew the VPN allow rules'
ip -n "$site" route add 203.0.113.128/25 dev sbk-vp02-vpn src 198.51.100.2 proto static scope link
end=$((SECONDS + 5))
until ping_protected; do
    kill -0 "$backend_pid" && (( SECONDS < end )) || exit 1
done

touch "$work/commands/disable"
wait_revision 2
[[ -z $(ip -n "$site" xfrm state list nokeys) ]]
if ip -n "$site" link show sbk-vp02-vpn; then exit 1; fi
if ping_protected; then exit 1; fi
ip netns exec "$site" nft list chain inet sbk_nt03_filter output | grep -F 'ip daddr 203.0.113.128/25 drop'
printf '%s\n' 'VP02 disabled tunnel removed SA and kept protected drop'

touch "$work/commands/stop"
wait "$backend_pid"
ip netns exec "$site" nft list chain inet sbk_nt03_filter output | grep -F 'ip daddr 203.0.113.128/25 drop'
printf '%s\n' 'VP02 Linux backend verified'
