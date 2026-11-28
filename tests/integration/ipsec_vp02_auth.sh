# Sourced in the disposable guest after the VP02 WAN/LAN fixture.
set -E
trap 'printf "VP02 auth fixture failed at line %s (%s)\n" "$LINENO" "$BASH_COMMAND" >&2' ERR
dut_charon_pid=$last_charon_pid
peer_cert="$work/peer/swanctl/x509/peer.crt"
cp -- "$peer_cert" "$work/hub-valid.crt"
sed -i '/^        mobike = no$/a\        send_cert = always' "$work/peer/swanctl/swanctl.conf"

openssl req -new -newkey rsa:2048 -nodes -x509 -sha256 -days 3 \
    -subj /CN=VP02-Untrusted-Lab-CA -keyout "$work/foreign.key" -out "$work/foreign.crt" \
    -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' >/dev/null 2>&1
openssl x509 -req -sha256 -days 2 -in "$work/peer/peer.csr" -CA "$work/foreign.crt" \
    -CAkey "$work/foreign.key" -CAcreateserial -extfile "$work/peer/extensions" -out "$work/hub-wrong-ca.crt"

mkdir "$work/ca-db"
: >"$work/ca-db/index"
printf '1000\n' >"$work/ca-db/serial"
cat >"$work/ca-db/config" <<EOF
[ca]
default_ca = lab
[lab]
database = $work/ca-db/index
serial = $work/ca-db/serial
new_certs_dir = $work/ca-db
certificate = $work/ca.crt
private_key = $work/ca.key
default_md = sha256
policy = lab_subject
[lab_subject]
commonName = supplied
EOF
openssl ca -batch -notext -config "$work/ca-db/config" -in "$work/peer/peer.csr" \
    -extfile "$work/peer/extensions" -startdate "$(date -u -d '2 days ago' +%Y%m%d%H%M%SZ)" \
    -enddate "$(date -u -d '1 day ago' +%Y%m%d%H%M%SZ)" -out "$work/hub-expired.crt"

cert_log="$report/certificate-preflight.log"
openssl verify -CAfile "$work/foreign.crt" -verify_hostname hub.vp01.test "$work/hub-wrong-ca.crt" >>"$cert_log" 2>&1
if openssl verify -CAfile "$work/ca.crt" -verify_hostname hub.vp01.test "$work/hub-wrong-ca.crt" >>"$cert_log" 2>&1; then
    printf '%s\n' 'VP02 wrong-CA certificate unexpectedly trusted' >&2
    exit 1
fi
grep -Fi 'unable to get local issuer certificate' "$cert_log"
openssl verify -no_check_time -CAfile "$work/ca.crt" -verify_hostname hub.vp01.test "$work/hub-expired.crt" >>"$cert_log" 2>&1
if openssl verify -CAfile "$work/ca.crt" -verify_hostname hub.vp01.test "$work/hub-expired.crt" >>"$cert_log" 2>&1; then
    printf '%s\n' 'VP02 expired certificate unexpectedly accepted' >&2
    exit 1
fi
grep -Fi 'certificate has expired' "$cert_log"
openssl verify -CAfile "$work/ca.crt" -verify_hostname hub.vp01.test "$work/hub-valid.crt" >>"$cert_log" 2>&1

stop_lab_charon() {
    local pid=$1 socket="$2/run/charon.vici"
    kill -TERM "$pid"
    wait "$pid"
    if [[ -S $socket ]]; then rm -- "$socket"; fi
}

restart_hub_with_certificate() {
    if [[ -n $hub_charon_pid ]]; then stop_lab_charon "$hub_charon_pid" "$work/peer"; fi
    cp -- "$work/hub-$1.crt" "$peer_cert"
    start_peer "$peer" "$work/peer"
    hub_charon_pid=$last_charon_pid
    if ! swan "$work/peer" 10s --list-certs >"$report/$1.hub-certificates.log"; then
        printf 'VP02 could not read loaded hub certificates for %s\n' "$1" >&2
        return 1
    fi
    if [[ $1 == wrong-ca ]]; then
        grep -F 'CN=VP02-Untrusted-Lab-CA' "$report/$1.hub-certificates.log"
    fi
}

restart_dut_charon() {
    stop_lab_charon "$dut_charon_pid" "$work/site"
    start_peer "$site" "$work/site"
    dut_charon_pid=$last_charon_pid
}

applied_after_auth_rejection=0
wait_auth_outcome() {
    local end=$((SECONDS + 8))
    while true; do
        manager_command status event=status revision=1 confirmed_revision=0
        if json_check applying=false <<<"$manager_last" 2>/dev/null; then return 0; fi
        (( SECONDS < end )) || return 1
        sleep 0.2
    done
}

apply_auth_case() {
    local attempt
    for attempt in 1 2 3; do
        start_apply
        if [[ ${1:-} == recovery ]]; then
            # Avoid querying Manager during the successful attempt's receipt window.
            if wait_agent 'VP02 revision applied 1'; then
                manager_command status event=status revision=1 confirmed_revision=0 applied=true
                return 0
            fi
        fi
        wait_auth_outcome
        if ! json_check applied=false failed=false <<<"$manager_last" 2>/dev/null; then return 0; fi
        # The IPC session can be fenced and leave no terminal receipt in the
        # guest. Retry a fresh apply, retaining the same certificate and capture.
        printf 'VP02 apply attempt %s ended without a terminal receipt\n' "$attempt" | tee -a "$report/retry.log"
        if (( attempt < 3 )); then restart_dut_charon; fi
    done
    return 1
}

check_rejection() {
    local certificate=$1 reason=$2 end
    if [[ $certificate == offline ]]; then
        stop_lab_charon "$hub_charon_pid" "$work/peer"
        hub_charon_pid=
        [[ -z $(ip netns exec "$peer" ss -Hlun 'sport = :500') ]]
    else
        restart_hub_with_certificate "$certificate"
    fi
    start_capture "$certificate"
    apply_auth_case
    end=$((SECONDS + 5))
    if [[ -n $reason ]]; then
        until grep -Ei "$reason" "$work/site/charon.log" >"$report/$certificate.auth.log"; do
            if (( SECONDS >= end )); then
                printf 'VP02 missing authentication reason for %s\n' "$certificate" >&2
                return 1
            fi
            sleep 0.1
        done
        cat "$report/$certificate.auth.log"
    fi
    if json_check applied=true failed=false <<<"$manager_last" 2>/dev/null; then
        applied_after_auth_rejection=1
        printf 'VP02 local apply reported after IKE rejected %s\n' "$certificate" | tee -a "$report/receipt-observations.log"
    else
        json_check applied=false failed=true <<<"$manager_last"
        if [[ $certificate == wrong-ca ]]; then
            wait_agent 'VP02 backend initiate_rejected'
        else
            grep -Exq 'VP02 backend (child_readback_timeout|initiate_rejected)' "$agent_log"
        fi
        wait_agent 'VP02 revision failed 1'
        [[ -z $(ip -n "$site" -4 addr show dev labeth0) ]]
        [[ -z $(ip -n "$site" -4 addr show dev labeth1) ]]
        [[ -z $(ip -n "$site" -4 route show default) ]]
    fi
    [[ -z $(ip -n "$site" xfrm state list nokeys) ]]
    for chain in output forward; do
        ip netns exec "$site" nft list chain inet sbk_nt03_filter "$chain" | grep -F 'ip daddr 203.0.113.128/25 drop'
    done
    # If the apply rolled back, add probe addresses after verifying the guard.
    if [[ -z $(ip -n "$site" -4 addr show dev labeth0) ]]; then
        ip -n "$site" addr add 192.0.2.2/24 dev labeth0
    fi
    if [[ -z $(ip -n "$site" -4 addr show dev labeth1) ]]; then
        ip -n "$site" link set labeth1 up
        ip -n "$site" addr add 198.51.100.2/24 dev labeth1
    fi
    if [[ -z $(ip -n "$site" -4 route show default) ]]; then
        ip -n "$site" route add default via 192.0.2.1 dev labeth0
    fi
    ip -n "$site" route get 203.0.113.145 from 198.51.100.2
    blocked "$site" 198.51.100.2
    blocked "$lan" 198.51.100.10
    finish_capture "$certificate" no 192.0.2.2 no
    (( $(pcap_count "$certificate" 'udp port 500 and src host 192.0.2.2') >= 1 ))
    local received
    received=$(pcap_count "$certificate" 'udp port 500 and src host 192.0.2.1')
    if [[ $certificate == offline ]]; then (( received == 0 )); else (( received >= 1 )); fi
}

printf 'case\tesp_out\tesp_in\tprotected_plaintext\twan_control\n' >"$report/summary.tsv"
# A live link with no addresses allows capture before the first delivery.
ip -n "$site" link set labeth0 up
touch "$work/commands/trace-ipc"
start_manager
start_agent certificates
manager_command status event=status revision=1 confirmed_revision=0 applied=false
case $SBK_VP02_AUTH_CASE in
    wrong-ca) check_rejection wrong-ca "no trusted .* public key found for 'hub\.vp01\.test'" ;;
    expired) check_rejection expired 'subject certificate invalid \(valid from .+ to .+\)' ;;
    offline) check_rejection offline '' ;;
    *) exit 2 ;;
esac
if (( applied_after_auth_rejection != 0 )); then
    export_packet_evidence
    printf 'VP02 IKE did not establish in %s, Manager reported local applied\n' "$SBK_VP02_AUTH_CASE"
    exit 1
fi

# Restore the original links after the guard probes.
ip -n "$site" route del default via 192.0.2.1 dev labeth0
ip -n "$site" addr del 192.0.2.2/24 dev labeth0
ip -n "$site" addr del 198.51.100.2/24 dev labeth1
ip -n "$site" link set labeth1 down
if [[ $SBK_VP02_AUTH_CASE == wrong-ca ]]; then
    # A terminal IKE rejection on the same live agent must release the
    # indeterminate-attempt fence without replacing the daemon.
    grep -Fxq 'VP02 backend initiate_rejected' "$agent_log"
    same_dut_pid=$dut_charon_pid
    restart_hub_with_certificate valid
    start_capture valid-recovery
    start_apply
    wait_agent 'VP02 revision applied 1'
    manager_command status event=status revision=1 confirmed_revision=0 applied=true
    [[ $dut_charon_pid == "$same_dut_pid" ]]
    kill -0 "$same_dut_pid"
    printf '%s\n' 'VP02 retry after terminal rejection kept the same DUT daemon' | tee "$report/same-daemon-retry.log"
else
    # The supervisor rotates the daemon when an attempt may still be outstanding.
    restart_dut_charon
    restart_hub_with_certificate valid
    stop_agent
    stop_manager
    start_manager
    start_agent recovery
    manager_command status event=status revision=1 confirmed_revision=0 applied=false
    start_capture valid-recovery
    apply_auth_case recovery
fi
json_check applied=true failed=false <<<"$manager_last"
wait_agent 'VP02 revision applied 1'
protected_up
end=$((SECONDS + 6))
until controls; do
    kill -0 "$agent_pid" && (( SECONDS < end )) || exit 1
    sleep 0.1
done
finish_capture valid-recovery yes
manager_command confirm event=confirm saved=true revision=1
manager_command status event=status revision=1 applied=true confirmed_revision=1
stop_agent
stop_manager
export_packet_evidence
printf '%s\n' 'VP02 IKE certificate checkpoint verified'
trap - ERR
