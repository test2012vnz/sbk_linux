#!/bin/sh
set -eu
export PATH=/usr/sbin:/usr/bin:/bin LC_ALL=C
umask 077

finish() {
    echo "WAN_LAN_GUEST_EXIT=$?"
    busybox poweroff -f
}
trap finish EXIT

busybox mount -t proc proc /proc
busybox mount -t sysfs sysfs /sys
busybox mount -t devtmpfs devtmpfs /dev 2>/dev/null || [ -c /dev/console ]
exec </dev/console >/dev/console 2>&1
busybox mount -t tmpfs -o size=8m,mode=0755 tmpfs /run
busybox mount -t tmpfs -o size=8m,mode=1777 tmpfs /tmp
store=/dev/sdb
if [ -f /checkpoint/arm64 ]; then
    [ "$(busybox uname -m)" = aarch64 ]
    store=/dev/vdb
    while IFS= read -r module; do busybox insmod "/modules/$module"; done < /modules/load-order
fi
busybox mount -t ext4 "$store" /store
if [ -f /checkpoint/iec104-archive ]; then
    busybox mount -t ext4 -o nodev,nosuid,noexec /dev/vdc /archive
fi
busybox uname -a

busybox ln -s /fixtures/2 /run/ram-fixtures
hardware=/run/ram-fixtures/lab-2eth.hardware.json
hardware-validate --validate-hardware --hardware-config "$hardware" --profile-256-mib
if [ -f /checkpoint/pty-probe.py ] || [ -x /bin/dv01-rtu-lab ]; then
    busybox mkdir -p /dev/pts
    busybox mount -t devpts -o newinstance,mode=0600,ptmxmode=0666 devpts /dev/pts
fi
if [ -f /checkpoint/pty-probe.py ]; then
    python3 -B /checkpoint/pty-probe.py "$hardware"
fi
if [ -x /bin/dv01-rtu-lab ] && [ ! -f /checkpoint/mx02_profile_package_test.py ]; then
    /bin/dv01-rtu-lab check "$hardware"
fi
dv01_phase=
mx02_phase=
for argument in $(busybox cat /proc/cmdline); do
    case "$argument" in
        sbk_dv01_phase=*) dv01_phase=${argument#*=} ;;
        sbk_mx02_phase=*) mx02_phase=${argument#*=} ;;
    esac
done
if [ -f /checkpoint/mx02_profile_package_test.py ]; then
    case "$mx02_phase" in apply|rollback|reopen) ;; *) exit 2 ;; esac
    mx02_memory() {
        busybox awk -v moment="$1" '
            /^MemTotal:/ { total = $2 }
            /^MemAvailable:/ { available = $2 }
            /^SwapTotal:/ { swap = $2; seen = 1 }
            END {
                printf "MX02_CP2_RAM %s total_kib=%d available_kib=%d swap_total_kib=%d\n", moment, total, available, swap
                exit !(seen && total > 0 && available * 4 >= total && swap == 0)
            }
        ' /proc/meminfo
    }
    echo "MX02_CP2_BOOT $mx02_phase $(busybox cat /proc/sys/kernel/random/boot_id)"
    mx02_memory before
    fixtures=/checkpoint/mx02
    if [ "$mx02_phase" = apply ]; then
        SBK_MX02_TEST_ROOT="$fixtures" /bin/sbk-edge-modbus-profile-package-tests --gtest_color=no
        echo 'MX02_CP2_COMPAT=0'
    fi
    python3 -B /checkpoint/mx02_profile_package_test.py --phase "$mx02_phase" --root /store/mx02 \
        --lab /bin/sbk-edge-mx02-profile-package-lab --simulator /bin/dv01-rtu-lab \
        --hardware "$fixtures/configs/lab/lab-1rs485-1eth.hardware.json" \
        --profile-a "$fixtures/configs/device-profiles/sungrow-sg33cx-v1.json" \
        --profile-b "$fixtures/tests/fixtures/profiles/sg33cx-mx02-rev2.json" > /run/mx02.json
    mx02_memory after
    busybox dmesg > /run/kernel.log
    if busybox grep -iE 'oom-kill|out of memory|killed process' /run/kernel.log; then exit 1; fi
    busybox sync
    busybox umount /store
    printf 'MX02_CP2_RESULT '
    busybox cat /run/mx02.json
    exit 0
fi
if [ -f /checkpoint/dv01_manager_fleet_test.py ]; then
    case "$dv01_phase" in apply|reopen|rollback) ;; *) exit 2 ;; esac
    dv01_memory() {
        busybox awk -v moment="$1" '
            /^MemTotal:/ { total = $2 }
            /^MemAvailable:/ { available = $2 }
            /^SwapTotal:/ { swap = $2; seen = 1 }
            END {
                printf "DV01_CP2_RAM %s total_kib=%d available_kib=%d swap_total_kib=%d\n", moment, total, available, swap
                exit !(seen && total > 0 && available * 4 >= total && swap == 0)
            }
        ' /proc/meminfo
    }
    echo "DV01_CP2_BOOT $dv01_phase $(busybox cat /proc/sys/kernel/random/boot_id)"
    dv01_memory before
    python3 -B /checkpoint/dv01_manager_fleet_test.py --phase "$dv01_phase" --root /store/dv01 \
        --manager /bin/manager-lab --runtime /bin/sbk-edge-runtime-service \
        --old-manager /baseline/sbk-edge-manager-config-lab --old-runtime /baseline/sbk-edge-runtime-service \
        --keys /bin/runtime-lab --rtu /bin/dv01-rtu-lab --hardware "$hardware" \
        --site /fixtures/2/site.json --profile /checkpoint/sg33cx.json > /run/dv01.json
    dv01_memory after
    busybox dmesg > /run/kernel.log
    if busybox grep -iE 'oom-kill|out of memory|killed process' /run/kernel.log; then exit 1; fi
    busybox sync
    busybox umount /store
    printf 'DV01_CP2_RESULT '
    busybox cat /run/dv01.json
    exit 0
fi
python3 -B /checkpoint/wan-lan-256mib.py
if [ -f /checkpoint/manager-polling ]; then
    busybox sync
    busybox umount /store
fi
busybox dmesg > /run/kernel.log
if busybox grep -iE 'oom-kill|out of memory|killed process' /run/kernel.log; then
    exit 1
fi
