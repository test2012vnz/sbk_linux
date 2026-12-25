#!/bin/sh
# Invoked only by the VMware fixture service, after a real guest boot.
set -eu
export LC_ALL=C
fixture=/run/horus-vmware
control=/run/horus/ota/stage/control
archive=/run/horus/ota/archive
supervisor=sbk-horus-ota-supervisor.service
root=/usr/libexec/sbk-edge/sbk-edge-horus-root
config=/etc/sbk-edge/horus-ota/supervisor.json
registry=/data/horus-ota/manager/registry/registry.json
phase=$(cat "$fixture/phase")
case "$phase" in recovery-*) root=/run/horus-recovery/recovery-root ;; esac

supervise() {
    /usr/bin/python3 -I -B /usr/libexec/sbk-edge/sbk-edge-supervisor.py "$@"
}

health() {
    /usr/bin/python3 -I -B - "${1-healthy}" "${2-}" <<'PY'
import hashlib
import json
from pathlib import Path
import sys

try:
    state = json.loads(Path('/run/horus/ota/supervisor/status.json').read_bytes())
    if sys.argv[2] and state['process_evidence']['pid'] != int(sys.argv[2]):
        sys.exit(1)
    report = state['health']
    services = state['services']
    ready = report['trial_candidate'] is True
    if sys.argv[1] == 'held' and report['generation_consistent'] is True:
        manager = services['manager']['health']
        plan = json.loads(Path('/run/horus/ota/stage/control/install-plan.json').read_bytes())
        canonical = json.dumps(plan, sort_keys=True, separators=(',', ':')).encode() + b'\n'
        ready |= (manager['state'] == 'degraded' and
                  manager['scope'].get('held_source_plan') == hashlib.sha256(canonical).hexdigest() and
                  all(services[name]['health']['state'] == 'healthy' for name in ('runtime','connector')))
    sys.exit(0 if ready else 1)
except (FileNotFoundError, KeyError, ValueError):
    sys.exit(1)
PY
}

await_health() {
    for attempt in $(seq 1 45); do
        if health "$@"; then return; fi
        sleep 1
    done
    journalctl -b -u "$supervisor" -n 30 --no-pager
    return 1
}

observe_archive_web_refusal() {
    /usr/bin/python3 -I -B - <<'PY'
import json
from pathlib import Path
import sqlite3
import time

supervisor = Path('/run/horus/ota/supervisor/status.json')
web = Path('/run/horus/ota/stage/control/web-state.json')
archive = json.loads(Path('/etc/sbk-edge/horus-ota/startup/connector.json').read_bytes())['iec104']['archive']

def archive_counts():
    file = Path(archive['path'])
    with sqlite3.connect(file.as_uri() + '?mode=ro', uri=True, timeout=1) as db:
        cursor, last, expired = db.execute('SELECT cursor,last_seq,expired FROM station WHERE id=1').fetchone()
        records = db.execute('SELECT count(*) FROM sample').fetchone()[0]
        pages = db.execute('PRAGMA page_count').fetchone()[0]
    return {'records': records, 'max_records': archive['max_records'], 'pages': pages,
            'max_pages': archive['max_db_pages'], 'cursor': cursor, 'last_sequence': last, 'expired': expired}

first_healthy = None
first_unready = None
deadline = time.monotonic() + 270
while time.monotonic() < deadline:
    try:
        services = json.loads(supervisor.read_bytes())['services']
        connector = services['connector']['health']
        checks = connector['checks']
        other = {name: services[name]['health']['state'] for name in ('manager', 'runtime')}
    except (FileNotFoundError, KeyError, ValueError):
        time.sleep(0.5)
        continue
    if not first_healthy and connector['state'] == 'healthy' and all(value == 'healthy' for value in other.values()):
        first_healthy = connector['sequence']
        print('HORUS_WEB_ARCHIVE_HEALTHY', json.dumps({'sequence': first_healthy, 'checks': checks,
              'archive': archive_counts()}, sort_keys=True), flush=True)
    failed = [name for name, value in checks.items() if value is not True]
    if (first_healthy and not first_unready and connector['state'] == 'degraded' and
            connector['sequence'] > first_healthy and failed == ['archive_ready'] and
            all(value == 'healthy' for value in other.values())):
        first_unready = connector['sequence']
        print('HORUS_WEB_ARCHIVE_UNREADY', json.dumps({'sequence': first_unready, 'sampled_ms': connector['sampled_ms'],
              'checks': checks, 'other_services': other, 'archive': archive_counts()}, sort_keys=True), flush=True)
    try:
        outcome = json.loads(web.read_bytes())
    except (FileNotFoundError, ValueError):
        outcome = {}
    if outcome.get('state') == 'install_failed':
        assert first_unready and failed == ['archive_ready'] and all(value == 'healthy' for value in other.values())
        print('HORUS_WEB_ARCHIVE_TERMINAL', json.dumps({'state': outcome['state'], 'job': outcome['job'],
              'connector_sequence': connector['sequence']}, sort_keys=True), flush=True)
        time.sleep(6)
        break
    time.sleep(0.5)
else:
    raise SystemExit('Connector archive refusal did not reach a terminal Web state')
PY
}

configure_time() {
    install -d -m 0700 /data/os/chrony
    printf 'server 10.0.2.2 port %s iburst minpoll 0 maxpoll 0 minsamples 4 maxsamples 8\n' \
        "$(cat "$fixture/ntp-port")" > /data/os/chrony/sources.conf
    systemctl restart chrony.service
    chronyc waitsync 35 0.1 10000 1
    chronyc tracking
}

verify_chrony_drift() {
    state=/data/os/chrony-state
    test "$(stat -c '%u:%g:%a' /data/os/chrony)" = 0:0:700
    test "$(stat -c '%u:%g:%a' "$state")" = "$(id -u chrony):$(id -g chrony):700"
    systemctl stop chrony.service
    if ! test -s "$state/drift"; then
        journalctl -b -u chrony.service -n 25 --no-pager
        return 1
    fi
    test "$(stat -c '%u:%g' "$state/drift")" = "$(id -u chrony):$(id -g chrony)"
    printf '%s\n' 'HORUS_CHRONY_DRIFT persistent_and_service_owned'
}

prepare() {
    name=$1 slot=$2
    manifest=$(sha256sum "$fixture/bundles/$name-manifest.json")
    inputs_log="$fixture/job-inputs.log"
    for attempt in 1 2 3; do
        if supervise --horus-job-inputs "$fixture/bundles/$name.raucb" "${manifest%% *}" "$slot" > "$inputs_log" 2>&1; then
            cat "$inputs_log"
            break
        fi
        cat "$inputs_log"
        test "$attempt" -lt 3
        grep -Fq '"event":"horus_ota_root_failed","reason":"plan_source_catalog"' "$inputs_log"
        test ! -e "$control/incoming.raucb"
        printf '%s\n' 'HORUS_RETRY inputs-before-import'
        sleep 1
    done
    "$root" stage-candidate
    test ! -e "$control/incoming.raucb"
    "$root" reserve-install
    systemctl stop "$supervisor"
    if ! supervise --horus-prepare-manager; then
        # Retry only before Manager starts a target job. Preserve an unresolved
        # prepare for inspection if it already has a durable registry row.
        /usr/bin/python3 -I -B - "$control/install-plan.json" "$registry" <<'PY'
import json
from pathlib import Path
import sys
plan, registry = (json.loads(Path(name).read_bytes()) for name in sys.argv[1:])
sys.exit(any(job['plan']['job_id'] == plan['job_id'] for job in registry['jobs']))
PY
        printf '%s\n' 'HORUS_RETRY prepare-before-target'
        supervise --horus-prepare-manager
    fi
}

release() {
    release_log="$fixture/release-inputs.log"
    for attempt in 1 2 3; do
        if supervise --horus-release-inputs > "$release_log" 2>&1; then
            cat "$release_log"
            break
        fi
        cat "$release_log"
        test "$attempt" -lt 3
        grep -Fq '"event":"horus_ota_root_failed","reason":"plan_source_catalog"' "$release_log"
        test ! -e "$control/manager-release.json"
        printf '%s\n' 'HORUS_RETRY release-inputs-before-marker'
        sleep 1
    done
    systemctl stop "$supervisor"
    supervise --horus-release-source
    systemctl start "$supervisor"
}

observe_slots() {
    for number in 3 4 5 6 7; do
        checksum=$(sha256sum "/dev/${emmc}p$number") || return
        printf '%s  emmc:p%s\n' "${checksum%% *}" "$number"
    done
    sha256sum "$registry"
}

observe_automatic_confirmation() {
    expected_phase=$1
    root_unit=sbk-horus-ota-root.service
    trace="$fixture/automatic-confirmation.log"
    for attempt in $(seq 1 75); do
        journalctl -b -u "$root_unit" -u "$supervisor" -o cat --no-pager > "$trace"
        if grep -Fq '"event":"horus_ota_after_boot"' "$trace"; then break; fi
        test "$attempt" -lt 75 || { cat "$trace"; return 1; }
        sleep 1
    done
    grep -E 'Starting SBK Edge Horus OTA health confirmation owner|"service":"manager".*"event":"listening"|"event":"horus_ota_after_boot"' "$trace"
    /usr/bin/python3 -I -B - "$trace" "$expected_phase" <<'PY'
import json
from pathlib import Path
import sys

lines = Path(sys.argv[1]).read_text().splitlines()
expected = int(sys.argv[2])
start = [i for i, line in enumerate(lines) if line.startswith('Starting SBK Edge Horus OTA health confirmation owner')]
ready, results = [], []
for index, line in enumerate(lines):
    if not line.startswith('{'):
        continue
    row = json.loads(line)
    if row.get('service') == 'manager' and row.get('event') == 'service_output':
        data = row.get('data', {})
        assert data.get('reason') != 'manager_branch_install_context', data
        if data.get('event') == 'listening':
            ready.append(index)
    if row.get('event') == 'horus_ota_after_boot':
        results.append((index, row['phase'], row['journal_error'], row['media_error']))
assert len(start) == len(ready) == len(results) == 1, (start, ready, results)
end, phase, journal, media = results[0]
assert start[0] < ready[0] < end and (phase, journal, media) == (expected, 0, 0), results
print('HORUS_AUTOMATIC_CONFIRMATION', phase, 'root_started_before_manager_ready')
PY
    if test "$expected_phase" = 3; then
        journalctl -b -u "$root_unit" --no-pager -o short-monotonic > "$fixture/confirm-timing.log"
        python3 -I -B - "$fixture/confirm-timing.log" <<'PY'
import re
from pathlib import Path
import sys

log = Path(sys.argv[1]).read_text()
start = re.search(r'^\[\s*([\d.]+)\].*Starting SBK Edge Horus OTA health confirmation owner', log, re.M)
end = re.search(r'^\[\s*([\d.]+)\].*"event":"horus_ota_after_boot"', log, re.M)
elapsed = float(end[1]) - float(start[1])
assert 30 < elapsed < 65, elapsed
print('HORUS_LATE_CONFIRM_SECONDS', elapsed)
PY
    fi
}

memory_processes() {
    exec nice -n 10 /usr/bin/python3 -I -B - <<'PY'
from pathlib import Path
import time
names = ('sbk-edge-manager-config-lab', 'sbk-edge-runtime-service', 'sbk-edge-connector', 'sbk-edge-horus-web',
         'sbk-horus-web-ota.py',
         'sbk-edge-horus-root', 'sbk-edge-supervisor.py', 'sbk-edge-rauc-reader', 'sbk-edge-ota-reader-sandbox', 'unsquashfs')
while True:
    for proc in Path('/proc').iterdir():
        try:
            if not proc.name.isdecimal():
                continue
            command = (proc/'cmdline').read_bytes().split(b'\0')[:5]
            image = (proc/'exe').readlink().name
            name = next((name for name in names if image == name or any(arg.endswith(b'/' + name.encode()) for arg in command)), None)
            if name:
                pss = next(line.split()[1] for line in (proc/'smaps_rollup').read_text().splitlines() if line.startswith('Pss:'))
                print(name, pss, flush=True)
        except (OSError, StopIteration):
            pass
    time.sleep(3)
PY
}

finish() {
    result=$?
    trap - EXIT
    if test -n "${actor-}"; then kill "$actor" 2>/dev/null || :; fi
    if test -n "${sampler-}"; then kill "$sampler" 2>/dev/null || :; wait "$sampler" || :; fi
    if test -n "${pss_sampler-}"; then kill "$pss_sampler" 2>/dev/null || :; wait "$pss_sampler" || :; fi
    if test -s "$fixture/memory.tsv"; then
        awk 'NR==1 || $2<min {min=$2; total=$1} {swap=$3} END {
            print "HORUS_MEMORY_KIB",total,min,swap;
            if (min*4<total || swap!=0) exit 1;
        }' "$fixture/memory.tsv" || result=1
    else
        result=1
    fi
    if test -s "$fixture/pss.tsv"; then
        awk '$2>max[$1] {max[$1]=$2} END {for (k in max) print "HORUS_PSS_PEAK_KIB", k, max[k]}' "$fixture/pss.tsv"
    fi
    if dmesg | grep -qiE 'Out of memory|oom-kill|Killed process [0-9]+'; then result=1; fi
    if test "$result" -ne 0; then
        systemctl --failed --no-pager || :
        chronyc tracking || :
        chronyc -n sources || :
        journalctl -b -u "$supervisor" -u sbk-horus-ota-root.service -u sbk-data.service -n 35 --no-pager || :
        cat /run/horus/ota/supervisor/status.json 2>/dev/null || :
        if test -f "$fixture/install-services.log"; then tail -n 20 "$fixture/install-services.log"; fi
        ls -l /proc/self/ns/ /dev/mmcblk* || :
        awk '$5 == "/" || $5 ~ /^\/run\/horus\/ota\// {print}' /proc/self/mountinfo || :
    fi
    df -k /data /run/horus/ota/stage /run/horus/ota/archive || :
    printf 'HORUS_PHASE_RESULT %s %s\n' "$phase" "$result"
    sync
    /sbin/poweroff -f
}

trap finish EXIT
emmc=$(sed -n 's/.* root=\/dev\/\(mmcblk[01]\)p[57] .*/\1/p' /proc/cmdline)
test "$(cat "/sys/block/$emmc/size")" = 500000
test "$(cat "/sys/block/$emmc/device/cid")" = 0123456789abcdef0123456789abcdef
if grep -Fq 'virtio_blk.horus_alt_probe=' /proc/cmdline; then
    case "$emmc" in mmcblk0) sd=mmcblk1 ;; mmcblk1) sd=mmcblk0 ;; *) exit 1 ;; esac
    archive_dev=$(cat "/sys/class/block/${emmc}p10/dev")
    sd_type=$(cat "/sys/block/$sd/device/type")
    sd_dev=$(cat "/sys/block/$sd/dev")
    mounted_archive=$(awk -v path="$archive" '$5 == path { print $3 }' /proc/self/mountinfo)
    mounted_sd=$(awk -v path="$fixture/bundles" '$5 == path && $6 ~ /^ro(,|$)/ {print $3}' /proc/self/mountinfo)
    printf 'HORUS_PROBE_ORDER %s %s %s %s %s %s\n' "$emmc" "$archive_dev" "$mounted_archive" "$sd_type" "$sd_dev" "$mounted_sd"
    test "$sd_type" = SD
    test "$mounted_sd" = "$sd_dev"
    test "$mounted_archive" = "$archive_dev"
    printf 'HORUS_ARCHIVE_MEDIA %sp10 %s %s SD\n' "$emmc" "$archive_dev" "$sd"
fi
nice -n 10 /usr/bin/python3 -I -B - >> "$fixture/memory.tsv" <<'PY' &
from pathlib import Path
import time
keys = ('MemTotal:', 'MemAvailable:', 'SwapTotal:')
memory = Path('/proc/meminfo')
while True:
    values = {row[0]: row[1] for row in map(str.split, memory.read_text().splitlines())}
    print(*(values[key] for key in keys), flush=True)
    time.sleep(0.25)
PY
sampler=$!
memory_processes > "$fixture/pss.tsv" &
pss_sampler=$!
printf 'HORUS_PHASE %s\n' "$phase"
cat /proc/cmdline
"$root" status

clear_cancelled_candidate() {
    owner="$fixture/bundles/sbk-horus-ota-maintenance-lab.py"
    set -- $(/usr/bin/python3 -I -B - "$control" <<'PY'
import json, pathlib, sys
root = pathlib.Path(sys.argv[1])
plan = json.loads((root / "b8-plan.json").read_bytes())
request = json.loads((root / "b8-request.json").read_bytes())
_, job, digest, _ = request["candidate"].split()
print(plan["operation_id"], job, digest)
PY
    )
    fixed=$(printf '%064d' 1)
    if denied=$(/usr/bin/python3 -I -B "$owner" clear-cancelled "$1" "$2" "$fixed" 2>&1); then exit 1; fi
    printf '%s\n' "$denied" | grep -Fq 'B8 request does not match requested cleanup'
    test -f /run/horus/ota/stage/candidate.ota-job
    test -f /run/horus/ota/stage/candidate/ready/artifact.raucb
    printf 'HORUS_STAGING_WRONG_DIGEST_DENIED\n'
    /usr/bin/python3 -I -B "$owner" clear-cancelled "$@"
    /usr/bin/python3 -I -B "$owner" clear-cancelled "$@" | grep -Fq '"already_clean"'
    test ! -e /run/horus/ota/stage/candidate.ota-job
    test ! -e /run/horus/ota/stage/candidate/ready
}

retire_failed_web_candidate() {
    owner="$fixture/bundles/sbk-horus-ota-maintenance-lab.py"
    set -- $(/usr/bin/python3 -I -B - "$control" <<'PY'
import json
from pathlib import Path
import sys
import time

state = Path(sys.argv[1]) / "web-state.json"
status = Path("/run/horus/ota/supervisor/status.json")
deadline = time.monotonic() + 250
unready = False
while time.monotonic() < deadline:
    try:
        connector = json.loads(status.read_bytes())["services"]["connector"]["health"]
        checks = connector["checks"]
        if checks.get("archive_ready") is False and not unready:
            print("HORUS_WEB_ARCHIVE_UNREADY " + json.dumps(checks), file=sys.stderr, flush=True)
            unready = True
        if unready and state.is_file():
            job = json.loads(state.read_bytes())
            if job["state"] == "install_failed":
                print(job["job"], job["sha256"], flush=True)
                sys.exit(0)
    except (OSError, ValueError, KeyError):
        pass
    time.sleep(0.4)
raise SystemExit("archive refusal timeout")
PY
    )
    test "$#" -eq 2
    sleep 8
    systemctl stop sbk-horus-web.service sbk-horus-web-ota.service
    if denied=$(/usr/bin/python3 -I -B "$owner" retire-failed-web-r28 "$1" "$(printf '%064d' 1)" 2>&1); then exit 1; fi
    printf '%s\n' "$denied" | grep -Fq 'unexpected r28 Web job or bundle'
    if denied=$(/usr/bin/python3 -I -B "$owner" retire-failed-web-r28 "$(printf '%032d' 1)" "$2" 2>&1); then exit 1; fi
    printf '%s\n' "$denied" | grep -Fq 'Web job state or lineage differs'
    printf '%s\n' 'HORUS_WEB_FOREIGN_JOB_DENIED'
    /usr/bin/python3 -I -B "$owner" retire-failed-web-r28 "$@"
    /usr/bin/python3 -I -B "$owner" retire-failed-web-r28 "$@" | grep -Fq 'already_retired'
    printf '%s\n' 'HORUS_WEB_RETIREMENT_REPLAY_OK'
    systemctl restart "$supervisor"
    /usr/bin/python3 -I -B "$owner" verify-b1-health
    "$root" status
}

case "$phase" in
    retire-b0-signed-r29-deny)
        owner="$fixture/b0-bootstrap/owner.py"
        if denied=$(python3 -I -B "$owner" retire-b0-signed-r29 2>&1); then exit 1; fi
        printf '%s\n' "$denied" | grep -F 'signed B0 request scope differs'
        test ! -e "$control/maintenance-retire-b0.json"
        test ! -e "$archive/maintenance-retired-b0"
        printf 'HORUS_R29_B0_SIGNED_SCOPE_DENIED\n'
        ;;
    retire-b0-after-r29|retire-b0-signed-r29-interrupt)
        configure_time
        await_health
        systemctl stop sbk-horus-web.service sbk-horus-web-ota.service "$supervisor"
        owner="$fixture/bundles/sbk-horus-ota-maintenance-lab.py"
        operation="$phase"
        if test "$phase" = retire-b0-signed-r29-interrupt; then
            owner="$fixture/b0-bootstrap/owner.py"
            operation=retire-b0-signed-r29
            python3 -I -B - "$owner" "$operation" <<'PY'
import fcntl
import subprocess
import sys

with open("/run/horus/ota/stage/candidate.ota-lock", "rb") as lock:
    fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
    result = subprocess.run([sys.executable, "-I", "-B", *sys.argv[1:]],
                            capture_output=True, text=True, timeout=15)
    if result.returncode != 1 or "Resource temporarily unavailable" not in result.stderr:
        raise RuntimeError("The signed B0 owner did not respect the staging lock")
print("HORUS_R29_B0_SIGNED_LOCK_DENIED")
PY
            test ! -e "$control/maintenance-retire-b0.json"
        fi
        reference_probe="$control/maintenance-r29-b0-reference-probe.json"
        (umask 077; set -C; printf '%s\n' '{"slot":"slot-b","install_generation":"0","manifest_sha256":"63d6c952fe7c9083b912ff21cf9f76dd6645a41c16645b08283ffbfaadc25ee0"}' > "$reference_probe")
        if denied=$(python3 -I -B "$owner" "$operation" 2>&1); then exit 1; fi
        printf '%s\n' "$denied" | grep -F 'B0 lineage in stage/control/maintenance-r29-b0-reference-probe.json'
        test ! -e "$control/maintenance-retire-b0.json"
        rm -- "$reference_probe"
        if test "$phase" = retire-b0-signed-r29-interrupt; then
            interrupted=0
            python3 -I -B "$owner" "$operation" --interrupt-after-detach || interrupted=$?
            test "$interrupted" = 73
            test -d "$archive/maintenance-retired-b0"
            test ! -e "$archive/maintenance-retired-b0.ref.json"
            test -f "$control/maintenance-retire-b0.json"
            printf 'HORUS_R29_B0_SIGNED_INTERRUPT_OBSERVED\n'
        else
            receipt=$(python3 -I -B "$owner" "$operation")
            printf '%s\n' "$receipt" | grep -F '"b0_retired"'
            python3 -I -B "$owner" "$operation" | grep -F '"b0_already_retired"'
            printf 'HORUS_R29_B0_RETIRE_REPLAY_PASS\n'
        fi
        ;;
    retire-b0-signed-r29)
        configure_time
        await_health
        systemctl stop sbk-horus-web.service sbk-horus-web-ota.service "$supervisor"
        owner="$fixture/b0-bootstrap/owner.py"
        test -d "$archive/maintenance-retired-b0"
        test ! -e "$archive/maintenance-retired-b0.ref.json"
        receipt=$(python3 -I -B "$owner" "$phase")
        printf '%s\n' "$receipt" | grep -F '"b0_retired"'
        python3 -I -B "$owner" "$phase" | grep -F '"b0_already_retired"'
        test -f "$archive/maintenance-retired-b0.ref.json"
        grep -oE '"bootstrap_sha256":"[a-f0-9]{64}"' "$control/maintenance-retire-b0.json"
        printf 'HORUS_R29_B0_RETIRE_REPLAY_PASS\n'
        ;;
    staging-clean)
        configure_time
        await_health
        before=$(sha256sum "$archive/abandonment/index.json" "$archive/install-context/install-context.json" "$archive/selection/selection.json" "$registry")
        clear_cancelled_candidate
        test "$before" = "$(sha256sum "$archive/abandonment/index.json" "$archive/install-context/install-context.json" "$archive/selection/selection.json" "$registry")"
        printf 'HORUS_STAGING_ONLY_CLEANUP_PASS\n'
        ;;
    recovery-clean-arm)
        configure_time
        await_health
        clear_cancelled_candidate
        b0=slot-b-g0-63d6c952fe7c9083b912ff21cf9f76dd6645a41c16645b08283ffbfaadc25ee0
        reference_probe="$control/maintenance-b0-reference-probe.json"
        (umask 077; set -C; printf '{"slot":"slot-b","install_generation":"0","manifest_sha256":"%s"}\n' "${b0#slot-b-g0-}" > "$reference_probe")
        if denied=$(/usr/bin/python3 -I -B "$owner" retire-b0 2>&1); then exit 1; fi
        printf '%s\n' "$denied" | grep -Fq 'B0 lineage in stage/control/maintenance-b0-reference-probe.json'
        test -f "$archive/references/$b0.json"
        test -f "$archive/slot-b/$b0/ready/artifact.raucb"
        test ! -e "$control/maintenance-retire-b0.json"
        rm -- "$reference_probe"
        printf 'HORUS_B0_LIVE_REFERENCE_DENIED\n'
        /usr/bin/python3 -I -B "$owner" retire-b0
        /usr/bin/python3 -I -B "$owner" retire-b0 | grep -Fq '"b0_already_retired"'
        test ! -e "$archive/references/$b0.json"
        test ! -e "$archive/slot-b/$b0"
        printf 'HORUS_B0_RETIRE_REPLAY_PASS\n'
        systemctl stop "$supervisor"
        before=$(sha256sum "/dev/${emmc}p3")
        altered="$fixture/rejected-recovery-elf"
        cp "$root" "$altered"
        chmod 0700 "$altered"
        printf '\000' >> "$altered"
        chmod 0500 "$altered"
        if denied=$("$altered" recovery-a-arm 2>&1); then exit 1; fi
        printf '%s\n' "$denied" | grep -Fq '"reason":"recovery_authority_denied"'
        rm -- "$altered"
        test "$before" = "$(sha256sum "/dev/${emmc}p3")"
        test ! -e "$control/factory-recovery-a-arm-intent.json"
        printf 'HORUS_RECOVERY_WRONG_ELF_DENIED\n'
        authority=/run/horus-recovery
        for ext in json sig; do
            mv -- "$authority/manifest.$ext" "$fixture/denial/valid.$ext"
            mv -- "$fixture/denial/wrong-profile.$ext" "$authority/manifest.$ext"
        done
        if denied=$("$root" recovery-a-arm 2>&1); then exit 1; fi
        printf '%s\n' "$denied" | grep -Fq '"reason":"recovery_authority_denied"'
        for ext in json sig; do
            mv -- "$fixture/denial/valid.$ext" "$authority/manifest.$ext"
        done
        test "$before" = "$(sha256sum "/dev/${emmc}p3")"
        test ! -e "$control/factory-recovery-a-arm-intent.json"
        printf 'HORUS_RECOVERY_WRONG_PROFILE_DENIED\n'
        checked=$("$root" recovery-a-check)
        printf '%s\n' "$checked" | grep -F '"event":"horus_ota_recovery_source_checked"'
        armed=$("$root" recovery-a-arm)
        printf '%s\n' "$armed" | grep -F '"event":"horus_ota_recovery_a_armed"'
        cmp "$control/factory-recovery-a-arm-intent.json" "$control/factory-recovery-a-arm-receipt.json"
        "$root" recovery-a-arm | grep -Fq '"event":"horus_ota_recovery_a_armed"'
        test ! -e "$control/factory-recovery-a-confirm-receipt.json"
        ;;
    recovery-a-trial)
        for attempt in $(seq 1 68); do
            if test -s "$control/factory-recovery-a-confirm-receipt.json" &&
                journalctl -b -u sbk-horus-ota-root.service -o cat --no-pager |
                    grep -Fq '"event":"horus_ota_recovery_a_confirmed"'; then break; fi
            test "$attempt" -lt 68
            sleep 1
        done
        cmp "$control/factory-recovery-a-confirm-intent.json" "$control/factory-recovery-a-confirm-receipt.json"
        journalctl -b -u sbk-horus-ota-root.service -o cat --no-pager |
            grep -F '"event":"horus_ota_recovery_a_confirmed"'
        /usr/sbin/horus-bootctl status | grep -Fx 'running=A trial=1 stable=A generation=3 attempts_left=0'
        ;;
    recovery-a-stable|recovery-b-stable)
        configure_time
        await_health
        cat /etc/sbk-edge/horus-ota/image-release.json
        /usr/sbin/horus-bootctl status
        "$root" plan-source
        sha256sum /data/horus-vmware-b8.snapshot "$registry" "$archive/selection/selection.json" "$archive/abandonment/index.json"
        ;;
    recovery-a-unconfirmed-1|recovery-a-unconfirmed-2)
        case "$(systemctl is-enabled chrony.service || :)" in
            masked|masked-runtime) ;;
            *) exit 1 ;;
        esac
        cmp "$control/factory-recovery-a-arm-intent.json" "$control/factory-recovery-a-arm-receipt.json"
        test ! -e "$control/factory-recovery-a-confirm-intent.json"
        /usr/sbin/horus-bootctl status
        printf 'HORUS_RECOVERY_A_AWAIT_REFUSAL\n'
        while :; do
            test ! -e "$control/factory-recovery-a-confirm-intent.json"
            awk 'NR==1 || $2<min {min=$2; total=$1} {swap=$3} END {
                if (min*4<total || swap!=0) exit 1;
                print "HORUS_MEMORY_KIB",total,min,swap
            }' "$fixture/memory.tsv"
            sleep 1
        done
        ;;
    web-*)
        nmcli device set eth1 managed no
        ip link set eth1 up
        ip -4 address replace 10.0.3.15/24 dev eth1
        ip -brief link show
        ip -brief -4 address show
        nft list chain inet sbk_base input
        case "$phase" in
            web-install|web-rollback-install|web-archive-quota-install|web-archive-quota-recover-install|web-r29-root-recovery-install)
                configure_time
                await_health
                install -d -o 1104 -g 1104 -m 0700 /data/horus-web
                for name in settings.json users.json tls.key; do
                    install -o 1104 -g 1104 -m 0600 "$fixture/bundles/web/$name" "/data/horus-web/$name"
                done
                install -o 1104 -g 1104 -m 0644 "$fixture/bundles/web/tls.pem" /data/horus-web/tls.pem
                ;;
        esac
        systemctl start sbk-horus-web.service
        printf '%s\n' 'HORUS_WEB_GUEST_READY'
        case "$phase" in
            web-archive-quota-install)
                observe_archive_web_refusal
                systemctl stop "$supervisor"
                ;;
            web-archive-quota-recover-install)
                retire_failed_web_candidate
                systemctl stop "$supervisor"
                ;;
            web-confirmed|web-confirmed-quota-watch|web-confirmed-r29-quota-watch|web-rolled-back|web-rolled-back-quota-watch|web-rolled-back-r29-quota-watch)
                for attempt in $(seq 1 100); do
                    state=$(sed -n 's/.*"state":"\([a-z_]*\)".*/\1/p' "$control/web-state.json")
                    case "$phase:$state" in web-confirmed*:confirmed|web-rolled-back*:rolled_back) break;; esac
                    test "$attempt" -lt 100
                    sleep 1
                done
                await_health
                printf 'HORUS_WEB_OUTCOME %s\n' "$state"
                grep -Fq '"runtime_quiesced":true' "$control/web-state.json"
                printf '%s\n' 'HORUS_WEB_RUNTIME_QUIESCED'
                test ! -e "$control/incoming.raucb"
                test ! -e /run/horus/ota/stage/candidate/ready
                case "$phase" in
                    *-r29-quota-watch)
                        deadline=$(($(cut -d. -f1 /proc/uptime) + 210))
                        while test "$(cut -d. -f1 /proc/uptime)" -lt "$deadline"; do
                            health
                            sleep 1
                        done
                        ;;
                    *-quota-watch) sleep 178 ;;
                    *) sleep 18 ;;
                esac
                ;;
            *)
                # This boot ends via the Web's requested reboot or the existing
                # Root retry unit. Stream RAM measurements before poweroff.
                while :; do
                    if test "$phase" = web-r29-root-recovery-install &&
                        grep -Fq '"state":"install_failed"' "$control/web-state.json"; then
                        python3 -I -B - "$fixture/bundles/rollback-package.json" <<'PY'
import json
from pathlib import Path
import sys

def read(path):
    return json.loads(Path(path).read_bytes())

report = read(sys.argv[1])
state = read("/run/horus/ota/stage/control/web-state.json")
boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
assert (state["source"], state["target"], state["origin_boot"], state["generation"]) == ("slot-a", "slot-b", boot, 3)
assert state["sha256"] == report["bundle"]["sha256"] and state["manifest"] == report["manifest"]["sha256"]
assert state["runtime_quiesced"] is True and not state.get("armed")
context = read("/run/horus/ota/archive/install-context/install-context.json")
target, = [row for row in context["slots"] if row["slot"] == "slot-b"]
assert (target["job_id"], target["generation"], target["release_sha256"]) == (state["job"], "3", state["manifest"])
print("HORUS_R29_DURABLE_B_REFERENCE_SAME_BOOT", state["job"], flush=True)
PY
                        systemctl stop sbk-horus-web.service sbk-horus-web-ota.service
                        "$root" arm
                        printf 'HORUS_R29_ROOT_ARM_RECOVERED\n'
                        break
                    fi
                    awk 'NR==1 || $2<min {min=$2; total=$1} {swap=$3} END {
                        if (min*4<total || swap!=0) exit 1;
                        print "HORUS_WEB_MEMORY_KIB",total,min,swap
                    }' "$fixture/memory.tsv"
                    dmesg | grep -qiE 'Out of memory|oom-kill|Killed process [0-9]+' && exit 1
                    # Publication may change names while this samples p9.
                    # Count inodes so the atomic rename is still one artifact.
                    count=$(find /run/horus/ota/stage -xdev -type f \
                        \( -name '*.raucb' -o -name '.web-upload.part' \) -printf '%i\n' 2>/dev/null |
                        sort -u | wc -l)
                    test "$count" -le 1
                    sleep 1
                done
                ;;
        esac
        ;;
    rollback-install|confirm-install)
        configure_time
        await_health
        if grep -Fq 'virtio_blk.horus_alt_probe=' /proc/cmdline; then
            # A bind mount on the same volume keeps st_dev but changes
            # the live mount identity. Root must reject the substituted owner.
            mount --bind "$archive/slot-a" "$archive/metadata-jobs"
            if "$root" after-boot > "$fixture/archive-rejection.log" 2>&1; then denied=0; else denied=1; fi
            umount "$archive/metadata-jobs"
            cat "$fixture/archive-rejection.log"
            test "$denied" = 1
            grep -Fq '"reason":"root_owner_unavailable"' "$fixture/archive-rejection.log"
            printf '%s\n' 'HORUS_ARCHIVE_BIND_REJECTED'
        fi
        prepare B1 B
        install -d -m 0750 /run/horus/ota/supervisor
        /usr/bin/python3 -I -B /usr/libexec/sbk-edge/sbk-edge-supervisor.py \
            --horus-install-services "$config" > "$fixture/install-services.log" 2>&1 &
        actor=$!
        for attempt in $(seq 1 45); do
            if health held "$actor"; then break; fi
            kill -0 "$actor"
            sleep 1
        done
        health held "$actor"
        install_log="$fixture/install-prepared.log"
        # Resume the same reserved job when a live install proof is unavailable.
        set -- supervise --horus-install-prepared
        for attempt in $(seq 1 10); do
            kill -0 "$actor"
            if "$@" > "$install_log" 2>&1; then
                cat "$install_log"
                break
            fi
            cat "$install_log"
            test "$attempt" -lt 10
            grep -Eq '"reason":"(install_manager_catalog_(unavailable|expired)_(archive|site)|install_supervisor_evidence|active_slot_reader)"|"error":[25],"event":"horus_ota_manager_proof_rejected","phase":"availability"' "$install_log"
            if grep -Fq 'horus installed reference: publish_manager_scope' "$install_log"; then
                # Root reached publication after validating the install receipt.
                # Its publish-only command verifies the receipt and slot again.
                kill "$actor"
                wait "$actor" || :
                /usr/bin/python3 -I -B /usr/libexec/sbk-edge/sbk-edge-supervisor.py \
                    --horus-install-services "$config" > "$fixture/install-services-refreshed.log" 2>&1 &
                actor=$!
                ready=0
                for attempt_ready in $(seq 1 30); do
                    if health held "$actor"; then ready=1; break; fi
                    kill -0 "$actor"
                    sleep 1
                done
                test "$ready" = 1
                printf 'HORUS_FIXTURE_MANAGER_PROOF_REFRESHED\n'
                set -- "$root" publish-installed
            fi
            printf 'HORUS_RETRY %s\n' "$2"
            sleep 1
        done
        kill "$actor"
        wait "$actor" || :
        actor=''
        "$root" arm
        observe_slots
        if test "$phase" = rollback-install; then
            : > /data/os/chrony/sources.conf
        else
            verify_chrony_drift
        fi
        ;;
    rollback-trial-1|rollback-trial-2)
        test ! -s /data/os/chrony/sources.conf
        observe_automatic_confirmation 0
        observe_slots
        ;;
    rollback-fallback)
        configure_time
        await_health held
        observe_slots
        release
        await_health
        ;;
    confirm-trial)
        test -s /data/os/chrony/sources.conf
        test -s /data/os/chrony-state/drift
        observe_automatic_confirmation 3
        observe_slots
        ;;
    b8-close)
        configure_time
        if test -f "$control/web-state.json"; then
            grep -Fq '"state":"confirmed"' "$control/web-state.json"
            test ! -e "$control/web-upload.json"
            test ! -e /run/horus/ota/stage/candidate.ota-job
            printf '%s\n' 'HORUS_B8_AFTER_WEB_CONFIRMATION'
        else
            await_health held
            "$root" after-boot
            release
        fi
        await_health
        prepare A2 A
        supervise --horus-cancel-prepared
        observe_slots > "$fixture/before"
        cp "$registry" "$fixture/before-registry.json"
        closed=$("$root" b8-close)
        printf '%s\n' "$closed"
        printf '%s\n' "$closed" | grep -Fq '"event":"horus_ota_b8_close","operation":'
        # The first close also returns loaded after the Manager worker
        # reopens the committed registry. Check the durable change directly.
        printf '%s\n' "$closed" | grep -Eq '"outcome":[01]'
        /usr/bin/python3 -I -B - "$registry" "$archive/abandonment/index.json" "$fixture/before-registry.json" "$closed" <<'PY'
import json
from pathlib import Path
import sys
registry, index, before = (json.loads(Path(name).read_bytes()) for name in sys.argv[1:4])
operation = json.loads(sys.argv[4])['operation']
matches = [row for row in index['rows'] if row['id'][1] == operation]
assert len(matches) == 1 and matches[0]['cancelled'] and matches[0]['completed'] is True
assert not any(job['plan']['operation_id'] == operation for job in registry['jobs'])
assert registry.get('maintenance') is None
assert int(registry['revision']) == int(before['revision']) + 1
print('HORUS_B8_COMMITTED', operation, before['revision'], registry['revision'])
PY
        observe_slots > /data/horus-vmware-b8.snapshot
        sed '$d' "$fixture/before" > "$fixture/before-slots"
        sed '$d' /data/horus-vmware-b8.snapshot > "$fixture/closed-slots"
        cmp "$fixture/before-slots" "$fixture/closed-slots"
        if cmp -s "$fixture/before" /data/horus-vmware-b8.snapshot; then exit 1; fi
        replayed=$("$root" b8-close)
        printf '%s\n' "$replayed"
        printf '%s\n' "$replayed" | grep -Fq '"outcome":0'
        observe_slots > "$fixture/after"
        cmp /data/horus-vmware-b8.snapshot "$fixture/after"
        test -s "$control/b8-request.json"
        ls -l "$archive/abandonment"
        ;;
    b8-replay)
        configure_time
        systemctl stop "$supervisor"
        replayed=$("$root" b8-close)
        printf '%s\n' "$replayed"
        printf '%s\n' "$replayed" | grep -Fq '"outcome":0'
        observe_slots > "$fixture/after"
        cmp /data/horus-vmware-b8.snapshot "$fixture/after"
        if "$root" reserve-install; then exit 1; fi
        if supervise --horus-prepare-manager; then exit 1; fi
        ;;
    *) exit 2 ;;
esac
