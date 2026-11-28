# Shared topology in the disposable VP02 guest, after peer and DUT charon startup.
for module in nf_tables nft_chain_nat nft_ct nft_masq; do modprobe "$module"; done
tag=aa0244f0aa0244f0aa0244f0aa0244f0
ip -n "$site" link set vpwan name labeth0
ip -n "$site" link add labeth1 type veth peer name lanpeer
for dev in labeth0 labeth1 lanpeer; do
    ip -n "$site" link set "$dev" alias "sbk-net-agent:$tag:$dev"
    ip netns exec "$site" sysctl -qw "net.ipv6.conf.$dev.disable_ipv6=1"
done
ip -n "$site" link set lanpeer up
read -r supervisor_device supervisor_inode < <(stat -Lc '%d %i' /proc/self/ns/net)
peer_index=$(ip netns exec "$peer" cat /sys/class/net/vpwan/ifindex)
mkdir -m 0700 "$work/commands" "$work/resolver"
