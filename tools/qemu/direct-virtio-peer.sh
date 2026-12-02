#!/usr/bin/env bash
set -euo pipefail

supervisor=$1
n3=$2
evidence=$3
shift 3
scope=$(stat -Lc '%d:%i' /proc/self/ns/net)
if [[ $scope == "$supervisor" || $scope == "$(stat -Lc '%d:%i' /proc/1/ns/net)" ||
      $(ip -o link show | wc -l) != 1 || -n $(ip -4 route show) ]]; then
    echo 'Direct virtio peer requires an empty private network namespace' >&2
    exit 2
fi

ip tuntap add dev qemu_wan mode tap
ip tuntap add dev qemu_lan mode tap
ip -4 addr add 192.0.2.1/24 dev qemu_wan
ip -4 addr add 198.51.100.3/24 dev qemu_lan
if [[ "${SBK_NB03_CONTROL:-0}" == 1 ]]; then ip -4 addr add 198.51.100.4/24 dev qemu_lan; fi
ip link set dev qemu_wan up
ip link set dev qemu_lan up
ip -j link show > "$evidence/peer-links.json"
ip -j -4 route show > "$evidence/peer-routes.json"

lease_duration=2m
# The long time-service fault scenario uses icount in the guest, while this DHCP
# peer ages leases on host time. Keep the lease beyond the whole host watchdog.
if [[ "${SBK_TIME_SERVICE:-0}" == 1 ]]; then lease_duration=10m; fi
env "LD_LIBRARY_PATH=$n3/support/usr/lib/x86_64-linux-gnu" "$n3/dnsmasq/usr/sbin/dnsmasq" \
    --conf-file=/dev/null --keep-in-foreground --user=root --no-hosts --no-resolv \
    --bind-interfaces --interface=qemu_wan --except-interface=lo --listen-address=192.0.2.1 \
    --host-record=n3.test,192.0.2.53 --dhcp-no-override --no-ping --log-dhcp --log-facility=- \
    "--dhcp-range=192.0.2.20,192.0.2.20,255.255.255.0,$lease_duration" --dhcp-option=3,192.0.2.1 \
    --dhcp-option=6,192.0.2.1 --dhcp-leasefile="$evidence/peer.leases" --pid-file="$evidence/peer.pid" \
    > "$evidence/peer-dnsmasq.log" 2>&1 &
dnsmasq=$!
master_pid=
cleanup() {
    if [[ -n "$master_pid" ]]; then
        kill "$master_pid" 2>/dev/null || :
        wait "$master_pid" 2>/dev/null || :
    fi
    kill "$dnsmasq" 2>/dev/null || :
    wait "$dnsmasq" 2>/dev/null || :
}
trap cleanup EXIT

for ((attempt = 0; attempt < 40; ++attempt)); do
    if ! kill -0 "$dnsmasq" 2>/dev/null; then cat "$evidence/peer-dnsmasq.log" >&2; exit 1; fi
    sockets=$(ss -lunH)
    if [[ $sockets == *'192.0.2.1:53 '* && $sockets == *':67 '* ]]; then
        if [[ -n "${SBK_NB03_CONFIG:-}" ]]; then
            master_script=tests/qemu/nb03-lan-master.py
            if [[ "${SBK_RUNTIME_POLLING:-0}" == 1 ]]; then master_script=tests/qemu/runtime-polling-master.py; fi
            if [[ "${SBK_MANAGER_POLLING:-0}" == 1 ]]; then master_script=tests/qemu/manager-polling-master.py; fi
            python3 -B "$master_script" "$SBK_NB03_CONFIG" "$SBK_NB03_SERIAL" \
                > "$evidence/evn-lan-master.json" 2> "$evidence/evn-lan-master.stderr" &
            master_pid=$!
        fi
        "$@"
        if [[ -n "$master_pid" ]]; then
            wait "$master_pid" || { cat "$evidence/evn-lan-master.stderr" >&2; exit 1; }
            master_pid=
        fi
        exit 0
    fi
    sleep 0.1
done
cat "$evidence/peer-dnsmasq.log" >&2
exit 1
