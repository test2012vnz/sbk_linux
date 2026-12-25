#!/bin/sh
# Sourced only by privileged lab helpers. Policy is compiled on the host.
lab_policy=/etc/sbk-edge/lab-network.policy
lab_templates=/usr/share/sbk-edge/lab-network
lab_run=/run/sbk-edge-lab
lab_load() {
    test -f "$lab_policy" && test ! -L "$lab_policy" || return 1
    test "$(stat -c '%u:%g:%a' "$lab_policy")" = 0:0:644 || return 1
    grep -qx 'VERSION|1' "$lab_policy" || return 1
    lab_hash=$(awk -F'|' '$1=="POLICY" {print $2}' "$lab_policy")
    test "${#lab_hash}" = 64 || return 1
}
lab_runtime() {
    test ! -L "$lab_run" || return 1
    if test ! -e "$lab_run"; then install -d -m 0755 "$lab_run" || return 1; fi
    test "$(stat -c '%u:%g:%a' "$lab_run")" = 0:0:755
}
lab_ports() {
    awk -F'|' '$1=="PORT" {print}' "$lab_policy"
}
lab_owned() {
    test -f "$lab_run/network-ready" && test ! -L "$lab_run/network-ready" &&
        test "$(cat "$lab_run/network-ready")" = "$lab_hash"
}
