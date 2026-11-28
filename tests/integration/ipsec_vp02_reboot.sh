# Sourced after the shared VP02 recovery helpers in the disposable guest.
boot_id=$(cat /proc/sys/kernel/random/boot_id)
boot_record="$report/boots.log"
[[ $boot_id =~ ^[0-9a-f-]{36}$ ]]

reboot_controls() {
    local end=$((SECONDS + 6))
    until controls; do
        kill -0 "$agent_pid" && (( SECONDS < end )) || return 1
        sleep 0.1
    done
}

if [[ $SBK_VP02_REBOOT_PHASE == first ]]; then
    manager_log=manager-first.log
    printf 'first %s\n' "$boot_id" | tee "$boot_record"
    printf 'case\tesp_out\tesp_in\tprotected_plaintext\twan_control\n' >"$report/summary.tsv"
    start_manager
    start_agent first
    start_apply
    wait_agent 'VP02 revision applied 1'
    manager_command confirm event=confirm saved=true revision=1
    manager_command status event=status revision=1 applied=true confirmed_revision=1
    start_capture prior-confirmed
    protected_up
    reboot_controls
    finish_capture prior-confirmed yes

    cat >/etc/systemd/system/sbk-vp02-reboot.service <<'UNIT'
[Unit]
Description=Resume disposable VP02 IPsec reboot fixture
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
ExecStart=/bin/bash /var/tmp/vp01-bootstrap.sh resume

[Install]
WantedBy=multi-user.target
UNIT
    chmod 0644 /etc/systemd/system/sbk-vp02-reboot.service
    systemctl enable sbk-vp02-reboot.service
    sync

    manager_command save-disabled event=save saved=true revision=2
    touch "$work/commands/hold-applied"
    start_apply
    wait_agent 'VP02 held applied receipt 2'
    manager_command status event=status revision=2 applying=true applied=false failed=false confirmed_revision=1
    [[ -z $(ip -n "$site" xfrm state list nokeys) ]]
    ip netns exec "$site" nft list chain inet sbk_nt03_filter output | grep -F 'ip daddr 203.0.113.128/25 drop'
    sync -f "$config_root"
    printf '%s\n' 'VP02 forcing guest reboot with revision 2 receipt withheld'
    systemctl reboot --force --force
    # The only successful continuation is a different kernel boot ID.
    sleep 5
    exit 1
fi

[[ $SBK_VP02_REBOOT_PHASE == resume ]]
read -r phase first_boot_id <"$boot_record"
[[ $phase == first && $first_boot_id =~ ^[0-9a-f-]{36}$ && $first_boot_id != "$boot_id" ]]
printf 'resumed %s\n' "$boot_id" | tee -a "$boot_record"
systemctl disable sbk-vp02-reboot.service
manager_log=manager-resumed.log
start_manager
manager_command status event=status revision=2 confirmed_revision=1 applying=false applied=false failed=false 'site_name=VP02 current site'
[[ -z $(ip -n "$site" -4 route show table main) && -z $(ip -n "$site" xfrm state list nokeys) ]]
touch "$work/commands/stage-boot-guard"
start_agent resumed
wait_agent 'VP02 boot guard verified'
for chain in output forward; do
    ip netns exec "$site" nft list chain inet sbk_nt03_filter "$chain" | grep -F 'ip daddr 203.0.113.128/25 drop'
done
[[ $(ip netns exec "$site" sysctl -n net.ipv4.ip_forward) == 0 ]]

# Supply a WAN default route only after the startup guard is verified. The
# fixture removes these probe routes before handing Ethernet to the agent.
ip -n "$site" link set labeth0 up
ip -n "$site" link set labeth1 up
ip -n "$site" addr add 192.0.2.2/24 dev labeth0
ip -n "$site" addr add 198.51.100.2/24 dev labeth1
ip -n "$site" route add default via 192.0.2.1 dev labeth0
ip -n "$site" route get 203.0.113.145 from 198.51.100.2 | grep -F 'dev labeth0'
start_capture boot-guard
blocked "$site" 198.51.100.2
blocked "$lan" 198.51.100.10
ip netns exec "$peer" python3 -c 'import socket
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    sock.sendto(b"vp02 boot capture witness", ("192.0.2.255", 18444))'
sleep 0.1
finish_capture boot-guard no 192.0.2.2 no
(( $(pcap_count boot-guard 'udp and dst host 192.0.2.255 and dst port 18444') >= 1 ))
ip -n "$site" route del default via 192.0.2.1 dev labeth0
ip -n "$site" addr del 198.51.100.2/24 dev labeth1
ip -n "$site" addr del 192.0.2.2/24 dev labeth0
manager_command status event=status revision=2 confirmed_revision=1 applied=false

manager_command recover event=recover saved=true revision=3
manager_command status event=status revision=3 confirmed_revision=1 applying=false applied=false 'site_name=VP02 current site'
start_capture fresh-recovery
start_apply
wait_agent 'VP02 revision applied 3'
protected_up
reboot_controls
finish_capture fresh-recovery yes
manager_command status event=status revision=3 confirmed_revision=1 applied=true
manager_command confirm event=confirm saved=true revision=3
manager_command status event=status revision=3 confirmed_revision=3 applied=true
stop_agent
stop_manager
export_packet_evidence
printf '%s\n' 'VP02 reboot checkpoint verified'
