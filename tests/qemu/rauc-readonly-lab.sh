#!/bin/sh
# Runs only inside the isolated, read-only QEMU slot image.
set -eu
set -o pipefail
b=/bin/busybox
export PATH=/bin LD_LIBRARY_PATH=/lib LANG=C
export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/run/rauc-lab/bus
umask 077
$b mkdir -p /run/rauc-lab/data /run/rauc-lab/tmp
dbus_pid=
rauc_pid=
cleanup() {
    result=$?
    trap - EXIT
    for pid in $rauc_pid $dbus_pid; do
        kill "$pid" 2>/dev/null || true
        count=0
        while kill -0 "$pid" 2>/dev/null && [ "$count" -lt 20 ]; do
            $b sleep 0.1
            count=$((count + 1))
        done
        kill -9 "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    if [ "$result" -ne 0 ]; then
        for log in /run/rauc-lab/*.log; do [ ! -f "$log" ] || $b head -c 16384 "$log"; done
        printf '{"event":"uboot_rauc_failure"}\n'
    fi
    exit "$result"
}
trap cleanup EXIT
environment_hash() {
    $b dd if=/dev/mtd0 bs=16384 skip=4096 count=1 2>/dev/null | $b sha256sum | $b cut -d ' ' -f 1
}
credentials() {
    $b awk '
        /^Uid:/ { if ($2 != 0 || $3 != 0 || $4 != 0 || $5 != 0) exit 1; seen++ }
        /^CapPrm:/ { if ($2 !~ /^0+$/) exit 1; seen++ }
        /^CapEff:/ { if ($2 !~ /^0+$/) exit 1; seen++ }
        /^NoNewPrivs:/ { if ($2 != 1) exit 1; seen++ }
        END { if (seen != 4) exit 1 }
    ' "/proc/$1/status"
}
before=$(environment_hash)
[ "${#before}" -eq 64 ]
# The confirmed slot can be primary on a later cold boot. The readonly
# native handler resolves BOOT_ORDER and remaining attempts from NOR.
primary_boot=$(/bin/boot-handler-lab /etc/sbk-boot-source.json get-primary)
case "$primary_boot" in
    A) expected_primary=rootfs.0 ;;
    B) expected_primary=rootfs.1 ;;
    *) exit 2 ;;
esac
/bin/rauc-process-lab dbus > /run/rauc-lab/dbus.log 2>&1 &
dbus_pid=$!
count=0
while [ ! -S /run/rauc-lab/bus ]; do
    kill -0 "$dbus_pid"
    [ "$count" -lt 50 ]
    $b sleep 0.1
    count=$((count + 1))
done
/bin/rauc-process-lab rauc > /run/rauc-lab/rauc.log 2>&1 &
rauc_pid=$!
count=0
status_ready() {
    $b timeout 5 /bin/rauc --conf=/etc/rauc/system.conf status --output-format=json > /run/rauc-lab/status.json 2> /run/rauc-lab/client.log || return 1
    $b grep -q '"compatible"[[:space:]]*:[[:space:]]*"sbk.edge.qemu.readonly-lab"' /run/rauc-lab/status.json &&
    $b grep -q '"booted"[[:space:]]*:[[:space:]]*"[AB]"' /run/rauc-lab/status.json &&
    $b grep -q '"boot_primary"[[:space:]]*:[[:space:]]*"'"$expected_primary"'"' /run/rauc-lab/status.json
}
while ! status_ready; do
    kill -0 "$rauc_pid"
    [ "$count" -lt 20 ]
    $b sleep 0.1
    count=$((count + 1))
done
credentials "$dbus_pid"
credentials "$rauc_pid"
[ "$(/bin/rauc-process-lab denied)" = permission-denied ]
# A real D-Bus Mark request must reach the custom backend and be rejected there.
if $b timeout 10 /bin/rauc --conf=/etc/rauc/system.conf status mark-good booted > /run/rauc-lab/mark.log 2>&1; then exit 2; fi
$b grep -q 'read-only boot backend: effect grant unavailable' /run/rauc-lab/rauc.log
$b grep -q 'custom backend: Failed to run /bin/sbk-rauc-boot-backend: Child process exited with code 3' /run/rauc-lab/mark.log
[ "$(environment_hash)" = "$before" ]
/bin/boot-source-probe /etc/sbk-boot-source.json > /run/rauc-lab/post-reader.json
bytes=$($b wc -c < /run/rauc-lab/status.json)
[ "$bytes" -gt 0 ] && [ "$bytes" -lt 8192 ]
rauc_pss=$($b awk '/^Pss:/ { print $2; exit }' "/proc/$rauc_pid/smaps_rollup")
dbus_pss=$($b awk '/^Pss:/ { print $2; exit }' "/proc/$dbus_pid/smaps_rollup")
available=$($b awk '/^MemAvailable:/ { print $2; exit }' /proc/meminfo)
printf '{"event":"uboot_rauc_readonly","slot":"%s","status":' "$(/bin/busybox cat /etc/sbk-slot)"
$b tr -d '\n' < /run/rauc-lab/status.json
printf ',"mark_denied":true,"nonroot_socket_denied":true,"credentials_verified":true,"environment_unchanged":true,"environment_sha256":"%s","rauc_pss_kib":%s,"dbus_pss_kib":%s,"mem_available_kib":%s,"install_authority":false}\n' "$before" "$rauc_pss" "$dbus_pss" "$available"
