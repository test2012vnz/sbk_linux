#!/usr/bin/env python3
"""Run owner-only maintenance on the isolated Horus VMware fixture."""

import argparse
from contextlib import contextmanager, nullcontext
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import time


OTA = Path("/run/horus/ota")
STAGE, ARCHIVE = OTA / "stage", OTA / "archive"
CONTROL, CANDIDATE = STAGE / "control", STAGE / "candidate"
CONFIG = Path("/etc/sbk-edge/horus-ota")
ROOT = "/usr/libexec/sbk-edge/sbk-edge-horus-root"
BOOTCTL = "/usr/sbin/horus-bootctl"
REGISTRY = Path("/data/horus-ota/manager/registry/registry.json")
MARKER = STAGE / "candidate.ota-job"
MAX_JSON_BYTES = 256 * 1024
MAX_PAYLOAD_BYTES = 50 * 1024 * 1024
B0_MANIFEST = "63d6c952fe7c9083b912ff21cf9f76dd6645a41c16645b08283ffbfaadc25ee0"
B0_LEAF = f"slot-b-g0-{B0_MANIFEST}"
B0_REFERENCE_SHA = "b2af3a6846a1d7dd471f36e87fee4d7da4cf80929c4753d0fc9af2e21c2d71b3"
B0_RETAINED_SHA = "3d12e4688dbba9695110162c2eab7fda60272fd6bbab70fe808af394aa9a6105"
B1_MANIFEST = "7f804e709b7c8cd8b5df8524ad6225af119f696e8e251c2ff362add46cf60132"
R29_A2_MANIFEST = "3526d6bb4b87284bab5b2572f13434d0d32c9abba24e4ece1919fb0cd83b8f61"
R29_A2_BUNDLE = "1e2875dbfeb8fc89829bcac0c4526302b66bae6bdad81894d76077c0a93bab09"
R28_A2_BUNDLE = "3ee45f3bc10c0838c6f2dfd918595646a35cf2d0cc2cb138fc1a544c8f58123d"
R28_A2_MANIFEST = "81fcb68de1e5d97e078342d72f6395e68eec1b2ac1267bfe931276f6e4f3ca65"
R28_A2_BYTES = 48_965_992
MAX_INVENTORY_NODES = 256
B0_BOOTSTRAP = Path("/run/horus-vmware/b0-bootstrap")
B0_PHASE = "retire-b0-signed-r29"
B0_ARCHIVE_PARTUUID = "614e0000-0000-4b53-8000-1d28000054ae"
B0_ARCHIVE_FREE_BYTES = 2 * MAX_JSON_BYTES
B0_ARCHIVE_FREE_INODES = 8


def require(condition, message):
    if not condition:
        raise ValueError(message)


def hex_valid(value, size):
    return isinstance(value, str) and re.fullmatch(f"[a-f0-9]{{{size}}}", value)


def node(path, directory=False, uid=0):
    info = path.lstat()
    kind = stat.S_ISDIR if directory else stat.S_ISREG
    require(kind(info.st_mode) and info.st_uid == uid and not (info.st_mode & 0o022)
            and (directory or info.st_nlink == 1), f"unsafe {path.name}")
    return info


def document(path, uid=0):
    info = node(path, uid=uid)
    require(0 < info.st_size <= MAX_JSON_BYTES, f"invalid size for {path.name}")
    raw = path.read_bytes()
    require(len(raw) == info.st_size, f"changed {path.name}")
    return json.loads(raw), hashlib.sha256(raw).hexdigest()


def sync(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def save(path, value):
    # Only the staging lock holder can create these records. The file is never
    # consumed until the atomic rename makes the complete record visible.
    temporary = path.with_suffix(".new")
    if temporary.exists():
        node(temporary)
        temporary.unlink()
    with temporary.open("xb") as stream:
        stream.write(json.dumps(value, sort_keys=True, separators=(",", ":")).encode())
        stream.flush()
        os.fsync(stream.fileno())
    temporary.replace(path)
    sync(path.parent)


@contextmanager
def lock(path, uid=0):
    fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
    try:
        opened = os.fstat(fd)
        named = node(path, uid=uid)
        require(opened.st_ino == named.st_ino and opened.st_dev == named.st_dev
                and stat.S_IMODE(opened.st_mode) == 0o600 and not opened.st_size,
                f"invalid lock {path.name}")
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
    finally:
        os.close(fd)


def run(*args, **kwargs):
    return subprocess.check_output(args, text=True, timeout=35, **kwargs).strip()


def physical_fixture():
    # The QEMU fixture exposes regular model images as an emulated eMMC in the
    # guest. Refuse to operate on a Horus or a generic Linux system.
    require(os.geteuid() == 0 and Path("/run/horus-vmware/phase").is_file()
            and Path("/sys/firmware/devicetree/base/model").read_bytes().startswith(b"linux,dummy-virt"),
            "maintenance requires the isolated QEMU fixture")
    cmdline = Path("/proc/cmdline").read_text()
    root = re.search(r"\broot=/dev/(mmcblk[01])p([57])\b", cmdline)
    require(root and root[0][5:] == run("findmnt", "-n", "-o", "SOURCE", "/"),
            "root is not the fixture eMMC")
    device = root[1]
    require(Path(f"/sys/block/{device}/device/cid").read_text().strip() == "0123456789abcdef0123456789abcdef"
            and Path(f"/sys/block/{device}/size").read_text().strip() == "500000",
            "unexpected fixture eMMC identity")
    for mount, number in ((Path("/data"), 8), (STAGE, 9), (ARCHIVE, 10)):
        require(run("findmnt", "-n", "-o", "SOURCE", "--mountpoint", str(mount)) == f"/dev/{device}p{number}",
                f"unexpected mount for {mount.name}")
    return device


def boot_state():
    value = run(BOOTCTL, "status")
    match = re.fullmatch(r"running=([AB]) trial=([01]) stable=([AB]) generation=(\d+) attempts_left=([012])", value)
    require(match, "unexpected boot state")
    return match[1], int(match[2]), match[3], int(match[4]), int(match[5])


def digest_file(path, size, block=False):
    with path.open("rb") as source:
        info = os.fstat(source.fileno())
        require(stat.S_ISBLK(info.st_mode) if block else stat.S_ISREG(info.st_mode) and info.st_size == size,
                f"unexpected size or device {path.name}")
        digest = hashlib.sha256()
        remaining = size
        while remaining:
            data = source.read(min(remaining, 1024 * 1024))
            require(data, f"short read {path.name}")
            digest.update(data)
            remaining -= len(data)
    return digest.hexdigest()


def matching_cancelled_job(operation, job, digest):
    request, _ = document(CONTROL / "b8-request.json")
    plan, plan_sha = document(CONTROL / "b8-plan.json")
    artifact = request["candidate"].split()
    require(request["format"] == "sbk.edge.horus.b8-close.v1" and artifact[:3] == ["installed-catalog", job, digest]
            and len(artifact) == 4 and artifact[3].isascii() and artifact[3].isdecimal()
            and 0 < int(artifact[3]) <= MAX_PAYLOAD_BYTES and (plan["operation_id"], plan["job_id"]) == (operation, job),
            "B8 request does not match requested cleanup")
    registry, _ = document(REGISTRY, uid=1101)
    index, _ = document(ARCHIVE / "abandonment/index.json")
    canonical_plan = json.dumps(plan, sort_keys=True, separators=(",", ":")).encode() + b"\n"
    identity = [registry["registry_id"], operation, job, plan["target"]["branch_id"],
                hashlib.sha256(canonical_plan).hexdigest()]
    rows = [row for row in index["rows"] if row["id"] == identity]
    require(index["format"] == "sbk.config.branch-abandonment" and index["version"] == 2
            and len(rows) == 1 and rows[0]["completed"] is True and rows[0]["cancelled"],
            "B8 operation is not terminal")
    closed = rows[0]["cancelled"]
    pre = closed["pre_effect"]
    same = {"metadata_id": "metadata_id", "records_id": "record_id", "installation_operation": "installation_operation"}
    require(closed["identity"] == identity and closed["reset_epoch"] == registry["reset_epoch"]
            and int(closed["reset_generation"]) == int(registry["reset_generation"])
            and registry.get("maintenance") is None
            and all(row["plan"]["job_id"] != job for row in registry["jobs"])
            and pre["generation"] == int(request["generation"])
            and all(pre[key] == request[source] for key, source in same.items()), "B8 cancellation has stale or foreign scope")
    return {"format": "sbk.edge.cow-staged-job.v1", "phase": "cancelled", "job": job,
            "plan_sha256": plan_sha, "bundle_sha256": digest, "bundle_bytes": int(artifact[3])}


def cleanup(operation, job, digest):
    require(all(hex_valid(value, size) for value, size in ((operation, 32), (job, 32), (digest, 64))),
            "invalid cleanup identity")
    ready, discarded = CANDIDATE / "ready", CANDIDATE / "discarded"
    receipt = CONTROL / "maintenance-b8-stage.json"
    with lock(STAGE / "candidate.ota-lock"), lock(CANDIDATE / "owner.lock"):
        expected = matching_cancelled_job(operation, job, digest)
        completion = {"operation": operation, "identity": expected}
        recorded = document(receipt)[0] if receipt.exists() else None
        require(recorded is None or recorded == completion or recorded == dict(completion, complete=True),
                "conflicting staging maintenance receipt")
        if recorded == dict(completion, complete=True):
            require(not MARKER.exists() and not ready.exists() and not discarded.exists(), "completed cleanup is not idle")
            return "already_clean"
        running, trial, stable, _, attempts = boot_state()
        require((running, trial, stable, attempts) == ("B", 0, "B", 0), "cleanup requires stable B")
        run(ROOT, "status")
        if MARKER.exists():
            require(document(MARKER)[0] == expected, "staging marker does not match cancelled job")
        else:
            require(recorded == completion and not ready.exists() and not discarded.exists(), "cancelled marker is missing")
        require(not (CANDIDATE / "incoming").exists() and not (CONTROL / "incoming.raucb").exists()
                and not (CONTROL / "web-upload.json").exists(), "another upload is using staging")
        identity = {"format": "sbk.edge.staged-artifact.v1", "job": job, "sha256": digest, "bytes": expected["bundle_bytes"]}
        attached = ready.exists()
        if attached:
            node(ready, directory=True)
            require(not discarded.exists() and {p.name for p in ready.iterdir()} == {"identity.json", "artifact.raucb"},
                    "candidate contains unexpected paths")
            node(ready / "artifact.raucb")
            require(document(ready / "identity.json")[0] == identity
                    and digest_file(ready / "artifact.raucb", identity["bytes"]) == digest,
                    "candidate bytes or identity changed")
            save(receipt, completion)
            ready.rename(discarded)
            sync(CANDIDATE)
        else:
            require(recorded == completion, "candidate is missing without a cleanup receipt")
        if discarded.exists():
            node(discarded, directory=True)
            entries = list(discarded.iterdir())
            require(all(p.name in {"identity.json", "artifact.raucb"} for p in entries), "unexpected retired staging files")
            for path in entries:
                node(path)
                if not attached and path.name == "identity.json":
                    require(document(path)[0] == identity, "retired candidate identity differs")
                if not attached and path.name == "artifact.raucb":
                    require(digest_file(path, identity["bytes"]) == digest, "retired candidate bytes differ")
            for path in entries:
                path.unlink()
            sync(discarded)
            discarded.rmdir()
            sync(CANDIDATE)
        if MARKER.exists():
            MARKER.unlink()
            sync(STAGE)
        save(receipt, dict(completion, complete=True))
        return "cleaned"


def verify_pair(device, after_r29=False):
    trust, _ = document(CONFIG / "installed-trust.json")
    context, context_hash = document(ARCHIVE / "install-context/install-context.json")
    selection, selection_hash = document(ARCHIVE / "selection/selection.json")
    registry, registry_hash = document(REGISTRY, uid=1101)
    maintenance = registry.get("maintenance")
    idle = maintenance is None or (after_r29 and isinstance(maintenance, dict) and maintenance.get("release"))
    require(trust["format_version"] == 3 and registry["registry_id"] == selection["registry_id"]
            and idle and len(context["slots"]) == len(selection["slots"]) == 2,
            "incoherent retained pair")
    verifier = trust["verifier"]
    reader, ca = (Path(verifier[key]["path"]) for key in ("reader", "keyring"))
    for key, path in (("reader", reader), ("keyring", ca)):
        info = node(path)
        require(digest_file(path, info.st_size) == verifier[key]["sha256"], "verifier pin differs")
    versions = {}
    for slot, fit, rootfs in (("A", 4, 5), ("B", 6, 7)):
        name = "slot-" + slot.lower()
        installed, = [item for item in context["slots"] if item["slot"] == name]
        selected, = [item for item in selection["slots"] if item["slot"] == name]
        generation = installed["generation"]
        manifest = installed["release_sha256"]
        require(generation.isascii() and generation.isdecimal() and hex_valid(manifest, 64)
                and selected["release_sha256"] == manifest and selected["install_generation"] == generation,
                "installed slot and COW selection differ")
        leaf = f"{name}-g{generation}-{manifest}"
        reference, _ = document(ARCHIVE / "references" / f"{leaf}.json")
        evidence = ARCHIVE / name / leaf / "ready/artifact.raucb"
        require(reference["slot"] == name and reference["manifest_sha256"] == manifest
                and reference["install_generation"] == generation, "incorrect retained reference")
        require(node(evidence).st_size <= MAX_JSON_BYTES, "incorrect retained evidence size")
        with evidence.open("rb") as bundle, ca.open("rb") as keyring:
            fds = (bundle.fileno(), keyring.fileno())
            verified = json.loads(run(str(reader), *map(str, fds), "retained", pass_fds=fds,
                                      env={"PATH": "/usr/bin:/bin", "LD_LIBRARY_PATH": verifier["library_directory"]}))
        require(verified["protocol"] == "sbk.edge.horus-retained-reader.v1"
                and verified["compatible"] == "sbk.edge.horus-r1.ota-bench"
                and verified["target_bootname"] == slot and verified["manifest_sha256"] == manifest
                and verified["valid_from_utc_ms"] <= time.time_ns() // 1_000_000 < verified["valid_until_utc_ms"],
                "retained archive signature or binding differs")
        for key, number, limit in (("fit", fit, 24 << 20), ("rootfs", rootfs, 32 << 20)):
            length = verified[f"{key}_bytes"]
            require(0 < length <= limit and digest_file(Path(f"/dev/{device}p{number}"), length, block=True)
                    == verified[f"{key}_sha256"], f"signed {key} differs on {name}")
        versions[slot] = {"release": reference["release_id"], "manifest": manifest, "branch": selected["branch_id"],
                          "version": selected["initial_version"]}
    expected_a = "horus-r1-ota-compact-a2-r29" if after_r29 else "horus-r1-ota-compact-factory"
    require(versions["A"]["release"] == expected_a and versions["B"]["release"] == "horus-r1-ota-compact-b1",
            "unexpected retained recovery pair")
    return {"context": context_hash, "selection": selection_hash, "registry": registry_hash, "slots": versions}


def b0_lineage(value):
    if isinstance(value, dict):
        slot = value.get("slot", value.get("target_slot", value.get("bootname")))
        generation = value.get("install_generation", value.get("generation"))
        manifest = value.get("manifest_sha256", value.get("release_sha256"))
        return ((slot in ("slot-b", "B") and generation in (0, "0") and manifest == B0_MANIFEST)
                or any(b0_lineage(child) for child in value.values()))
    return isinstance(value, list) and any(b0_lineage(child) for child in value)


def b0_inventory(reference, keep_b1, excluded, keep_a2=None):
    tokens = (B0_LEAF, reference["archive_job"], reference["bundle_sha256"], B0_RETAINED_SHA)
    roots = [ARCHIVE / name for name in ("install-context", "selection", "metadata-jobs", "root-records",
                                         "abandonment", "references")]
    pending = roots + [CONTROL, REGISTRY]
    inventory, last_good = {}, []
    count = 0
    while pending:
        path = pending.pop()
        if path in excluded:
            continue
        count += 1
        require(count <= MAX_INVENTORY_NODES, "OTA reference inventory exceeds its fixture bound")
        region = path.relative_to(OTA) if path.is_relative_to(OTA) else Path("registry.json")
        require(not any(token in path.name for token in tokens), f"B0 reference in {region}")
        if stat.S_ISDIR(path.lstat().st_mode):
            node(path, directory=True)
            with os.scandir(path) as entries:
                for entry in entries:
                    require(count + len(pending) < MAX_INVENTORY_NODES, "OTA directory exceeds inventory bound")
                    pending.append(Path(entry.path))
            continue
        info = node(path, uid=1101 if path == REGISTRY else 0)
        require(info.st_size <= MAX_JSON_BYTES, f"oversized OTA metadata {region}")
        raw = path.read_bytes()
        require(len(raw) == info.st_size and not any(token.encode() in raw for token in tokens[1:])
                and B0_LEAF.encode() not in raw, f"B0 reference or changed metadata in {region}")
        inventory[str(region)] = hashlib.sha256(raw).hexdigest()
        if raw.startswith(b"SBKJR001"):
            payload = raw[80:]
            require(len(payload) > 0 and int.from_bytes(raw[12:16], "big") == len(payload)
                    and hashlib.sha256(payload).digest() == raw[48:80], f"invalid Root journal frame {region}")
        elif raw.lstrip().startswith((b"{", b"[")):
            payload = raw
        else:
            require(not raw or B0_MANIFEST.encode() not in raw, f"ambiguous B0 metadata in {region}")
            continue
        value = json.loads(payload)
        require(not b0_lineage(value), f"B0 lineage in {region}")
        if isinstance(value, dict) and value.get("format") == "sbk.edge.horus.emmc-last-good.v1":
            last_good.append((str(region), value))
    expected = {"slot-b": ("slot-a", 2, B1_MANIFEST, keep_b1)}
    if keep_a2:
        expected["slot-a"] = ("slot-b", 3, R29_A2_MANIFEST, keep_a2)
    require(len(last_good) == len(expected), "unexpected last-good inventory on the fixture")
    last_good_hashes = {}
    for path, retained in last_good:
        slot = retained["running_slot"]
        fallback, generation, manifest, reference = expected.pop(slot)
        require(retained["fallback_slot"] == fallback and retained["stable_generation"] == generation
                and retained["archive_job"] == reference["archive_job"]
                and retained["archive_sha256"] == reference["bundle_sha256"]
                and retained["confirmed"]["release_sha256"] == manifest, "last-good does not pin the retained pair")
        last_good_hashes[slot] = inventory[path]
    return {"files": len(inventory), "sha256": hashlib.sha256(json.dumps(inventory, sort_keys=True).encode()).hexdigest(),
            "last_good_sha256": last_good_hashes if keep_a2 else last_good_hashes["slot-b"]}


def present(path):
    return path.exists() or path.is_symlink()


def web_job_references(job, excluded):
    pending = [CONTROL, REGISTRY] + [ARCHIVE / name for name in (
        "install-context", "selection", "metadata-jobs", "root-records", "abandonment", "references")]
    result = {}
    count = 0
    job_bytes = job.encode()
    while pending:
        path = pending.pop()
        if path in excluded:
            continue
        count += 1
        require(count <= MAX_INVENTORY_NODES and job not in path.name, "job still referenced by OTA metadata")
        if stat.S_ISDIR(path.lstat().st_mode):
            node(path, directory=True)
            with os.scandir(path) as entries:
                for entry in entries:
                    require(count + len(pending) < MAX_INVENTORY_NODES, "OTA metadata inventory exceeds bound")
                    pending.append(Path(entry.path))
            continue
        info = node(path, uid=1101 if path == REGISTRY else 0)
        require(info.st_size <= MAX_JSON_BYTES, "unexpected OTA metadata size")
        raw = path.read_bytes()
        require(len(raw) == info.st_size and job_bytes not in raw, "job still referenced by OTA metadata")
        result[str(path)] = hashlib.sha256(raw).hexdigest()
    return result


def stop_gate():
    for unit in ("sbk-horus-web.service", "sbk-horus-web-ota.service"):
        status = subprocess.run(["systemctl", "is-active", unit], capture_output=True, text=True, timeout=10)
        require(status.stdout.strip() == "inactive", f"stop {unit} before staging maintenance")


def retire_failed_web(device, job, digest):
    require(hex_valid(job, 32) and int(job, 16) and digest == R28_A2_BUNDLE, "unexpected r28 Web job or bundle")
    stop_gate()
    require(boot_state() == ("B", 0, "B", 2, 0), "Web cleanup requires B1 stable")
    require(document(CONFIG / "image-release.json")[0] == {
        "build_id": "horus-r1-ota-compact-wan-nb-vmware-r27", "release": "b1"}, "expected B1 r27")
    state, request = CONTROL / "web-state.json", CONTROL / "web-upload.json"
    ready = CANDIDATE / "ready"
    retired = CONTROL / f"maintenance-web-failed-{job}"
    receipt = retired / "receipt.json"
    expected = {"job": job, "sha256": digest, "bytes": R28_A2_BYTES, "target": "slot-a",
                "manifest": R28_A2_MANIFEST, "state": "install_failed"}
    expected_request = f"installed-catalog {job} {digest} {R28_A2_BYTES}"
    identity = {"format": "sbk.edge.staged-artifact.v1", "job": job, "sha256": digest, "bytes": R28_A2_BYTES}
    intent = {"format": "sbk.edge.horus.web-preflight-retirement.v1", "identity": identity}

    def check_active(file, archived, content, started):
        exists, moved = present(file), present(archived)
        require(exists != moved and (started or exists), "missing or duplicate Web job state")
        require(document(file if exists else archived)[0] == content, "Web job state or lineage differs")

    def check_payload(path, partial=False):
        node(path, directory=True)
        names = {item.name for item in path.iterdir()}
        allowed = {"artifact.raucb", "identity.json"}
        require(names <= allowed if partial else names == allowed, "unexpected retired payload layout")
        if "artifact.raucb" in names:
            node(path / "artifact.raucb")
            require(digest_file(path / "artifact.raucb", R28_A2_BYTES) == digest, "payload digest differs")
        if "identity.json" in names:
            require(document(path / "identity.json")[0] == identity, "payload identity differs")

    with lock(STAGE / "candidate.ota-lock"), lock(CANDIDATE / "owner.lock"):
        run(ROOT, "status")
        pair = verify_pair(device)
        require(pair["slots"]["B"]["manifest"] == B1_MANIFEST, "unexpected B1 fallback")
        require(not any(present(path) for path in (MARKER, CANDIDATE / "incoming", CANDIDATE / "discarded",
            CONTROL / "incoming.raucb", CONTROL / ".web-upload.part")), "OTA staging has an active owner or partial write")
        if present(retired):
            info = node(retired, directory=True)
            require(stat.S_IMODE(info.st_mode) == 0o700 and all(child.name in {
                "receipt.json", "receipt.new", state.name, request.name, "ready"} for child in retired.iterdir()),
                "unexpected retirement directory contents")
        recorded = document(receipt)[0] if present(receipt) else None
        if recorded == dict(intent, phase="done"):
            require(not any(present(path) for path in (state, request, ready, retired / "ready")),
                    "staging changed since retirement")
            check_active(state, retired / state.name, expected, True)
            check_active(request, retired / request.name, expected_request, True)
            return "already_retired"
        require(recorded is None or recorded in (dict(intent, phase="started"), dict(intent, phase="release")),
                "conflicting retirement receipt")
        releasing = recorded == dict(intent, phase="release")
        check_active(state, retired / state.name, expected, recorded is not None)
        check_active(request, retired / request.name, expected_request, recorded is not None)
        quarantined = retired / "ready"
        if releasing:
            require(not any(present(path) for path in (ready, state, request)), "retirement release still has live paths")
            if present(quarantined):
                check_payload(quarantined, partial=True)
        else:
            require(present(ready) != present(quarantined) and (recorded is not None or present(ready)),
                    "missing or duplicate staged payload")
            check_payload(ready if present(ready) else quarantined)
        excluded = {state, request, retired}
        before = web_job_references(job, excluded)
        stop_gate()
        require(boot_state() == ("B", 0, "B", 2, 0), "boot state changed before retirement")
        if recorded is None:
            retired.mkdir(mode=0o700, exist_ok=True)
            sync(CONTROL)
            save(receipt, dict(intent, phase="started"))
        if not releasing:
            for path in (state, request, ready):
                if present(path):
                    path.rename(retired / path.name)
                    sync(retired)
                    sync(path.parent)
            save(receipt, dict(intent, phase="release"))
        if present(quarantined):
            for name in ("artifact.raucb", "identity.json"):
                (quarantined / name).unlink(missing_ok=True)
                sync(quarantined)
            quarantined.rmdir()
            sync(retired)
        require(web_job_references(job, excluded) == before and verify_pair(device) == pair,
                "retained OTA metadata or pair changed")
        save(receipt, dict(intent, phase="done"))
        return "web_job_retired"


def signed_b0_bootstrap(device, interrupt):
    phase = Path("/run/horus-vmware/phase").read_text().strip()
    require(phase in (B0_PHASE, B0_PHASE + "-deny", B0_PHASE + "-interrupt") and
            (not interrupt or phase == B0_PHASE + "-interrupt"),
            "expected signed B0 bootstrap phase")
    info = node(B0_BOOTSTRAP, directory=True)
    owner = B0_BOOTSTRAP / "owner.py"
    require(stat.S_IMODE(info.st_mode) == 0o700 and Path(__file__).resolve() == owner,
            "B0 owner must come from the signed bootstrap")
    request, request_hash = document(B0_BOOTSTRAP / "request.json")
    expected = {
        "format": "sbk.edge.horus.lab-b0-bootstrap.v1",
        "operation": "retire-b0",
        "profile": "sbk.edge.horus-r1.ota-bench",
        "archive_partuuid": B0_ARCHIVE_PARTUUID,
        "retire": B0_LEAF,
        "a_manifest": R29_A2_MANIFEST,
        "b_manifest": B1_MANIFEST,
        "owner_sha256": digest_file(owner, node(owner).st_size),
    }
    require(request == expected, "signed B0 request scope differs")
    identity = Path("/dev/disk/by-partuuid") / B0_ARCHIVE_PARTUUID
    require(identity.resolve(strict=True) == Path(f"/dev/{device}p10"), "signed B0 archive identity differs")
    return request_hash


def retire_b0(device, after_r29=False, bootstrap_hash=None, interrupt=False):
    slot = ARCHIVE / "slot-b"
    references = ARCHIVE / "references"
    active = slot / B0_LEAF
    detached = ARCHIVE / "maintenance-retired-b0"
    record = references / f"{B0_LEAF}.json"
    saved_record = ARCHIVE / "maintenance-retired-b0.ref.json"
    receipt = CONTROL / "maintenance-retire-b0.json"
    keep_a0 = f"slot-a-g0-{B0_MANIFEST}"
    keep_b1 = f"slot-b-g1-{B1_MANIFEST}"
    keep_a2 = f"slot-a-g2-{R29_A2_MANIFEST}"
    if after_r29:
        stop_gate()
        state = subprocess.run(["systemctl", "is-active", "sbk-horus-ota-supervisor.service"], capture_output=True,
                               text=True, timeout=10)
        require(state.stdout.strip() == "inactive", "stop the Supervisor for fixture archive maintenance")
    registry_lock = lock(REGISTRY.parent / "owner.lock", uid=1101) if after_r29 else nullcontext()
    with lock(STAGE / "candidate.ota-lock"), lock(CANDIDATE / "owner.lock"), registry_lock:
        cleaned = document(CONTROL / "maintenance-b8-stage.json")[0]
        require(cleaned.get("complete") is True and not any(present(path) for path in (
            MARKER, CANDIDATE / "ready", CANDIDATE / "discarded", CANDIDATE / "incoming",
            CONTROL / "incoming.raucb", CONTROL / "web-upload.json", CONTROL / "maintenance-return-a.json")),
            "staging is not exclusively idle after terminal A2")
        expected_boot = ("A", 0, "A", 3, 0) if after_r29 else ("B", 0, "B", 2, 0)
        require(boot_state() == expected_boot, "B0 retirement requires the expected stable fixture with no trial")
        if after_r29:
            web = document(CONTROL / "web-state.json")[0]
            require((web["state"], web["target"], web["manifest"], web["sha256"]) ==
                    ("confirmed", "slot-a", R29_A2_MANIFEST, R29_A2_BUNDLE), "expected terminal A2 r29 job")
        run(ROOT, "status")
        with lock(slot / "owner.lock"), lock(references / "owner.lock"):
            if bootstrap_hash is not None:
                capacity = os.statvfs(ARCHIVE)
                require(capacity.f_bavail * capacity.f_frsize >= B0_ARCHIVE_FREE_BYTES and
                        capacity.f_favail >= B0_ARCHIVE_FREE_INODES, "insufficient p10 archive headroom")
            prior = document(receipt)[0] if present(receipt) else None
            attached, indexed = present(active), present(record)
            require(attached != present(detached) and indexed != present(saved_record)
                    and (not attached or indexed) and ((attached and indexed) or prior), "incoherent B0 retirement state")
            archive = active if attached else detached
            ref = record if indexed else saved_record
            node(archive, directory=True)
            with lock(archive / "owner.lock"):
                require({p.name for p in archive.iterdir()} == {"owner.lock", "ready"}, "unexpected B0 archive paths")
                ready = archive / "ready"
                node(ready, directory=True)
                require({p.name for p in ready.iterdir()} == {"identity.json", "artifact.raucb"}, "unexpected B0 payload paths")
                identity, _ = document(ready / "identity.json")
                evidence = ready / "artifact.raucb"
                retired, ref_hash = document(ref)
                require(ref_hash == B0_REFERENCE_SHA and identity == {
                    "format": "sbk.edge.staged-artifact.v1", "job": retired["archive_job"],
                    "sha256": B0_RETAINED_SHA, "bytes": node(evidence).st_size}
                    and 0 < identity["bytes"] <= MAX_JSON_BYTES
                    and digest_file(evidence, identity["bytes"]) == B0_RETAINED_SHA, "B0 proof does not match the fixture pin")
                reference_names = {"owner.lock", f"{keep_a0}.json", f"{keep_b1}.json"}
                if after_r29:
                    reference_names.add(f"{keep_a2}.json")
                require({p.name for p in slot.iterdir()} == {"owner.lock", keep_b1} | ({B0_LEAF} if attached else set())
                        and {p.name for p in references.iterdir()} == reference_names | ({record.name} if indexed else set()),
                        "archive set or reference drafts differ")
                pair = verify_pair(device, after_r29)
                expected_a = R29_A2_MANIFEST if after_r29 else B0_MANIFEST
                require(pair["slots"]["A"]["manifest"] == expected_a and pair["slots"]["B"]["manifest"] == B1_MANIFEST,
                        "expected signed recovery pair")
                kept, kept_sha = document(references / f"{keep_b1}.json")
                a2 = document(references / f"{keep_a2}.json")[0] if after_r29 else None
                scope = b0_inventory(retired, kept, {record, receipt, receipt.with_suffix(".new")}, a2)
                intent = {"format": "sbk.edge.horus.fixture-retire-b0.v1", "archive": B0_LEAF,
                          "reference_sha256": ref_hash, "evidence_sha256": B0_RETAINED_SHA, "pair": pair,
                          "b1_reference_sha256": kept_sha, "inventory": scope, "archive_limit": 2}
                if bootstrap_hash is not None:
                    intent["bootstrap_sha256"] = bootstrap_hash
                complete = dict(intent, complete=True)
                require(prior in (None, intent, complete) and (prior != complete or not (attached or indexed)),
                        "unexpected B0 retirement receipt")
                if prior == complete:
                    return "b0_already_retired"
                if prior is None:
                    save(receipt, intent)
                if attached:
                    active.rename(detached)
                sync(slot)
                sync(ARCHIVE)
                if interrupt:
                    require(attached and indexed, "expected a fresh retirement to test replay")
                    os._exit(73)
                if indexed:
                    record.rename(saved_record)
                sync(references)
                sync(ARCHIVE)
                require(not present(active) and not present(record) and present(detached) and present(saved_record),
                        "B0 retirement readback differs")
                save(receipt, complete)
                return "b0_retired"


def verify_health(version, hardware_sha256=None, wait_seconds=25):
    boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip().replace("-", "")
    deadline = time.monotonic() + wait_seconds
    first = None
    while time.monotonic() < deadline:
        report, _ = document(OTA / "supervisor/status.json")
        scope = report["services"]["manager"]["health"]["scope"]
        evidence = report["process_evidence"]
        now = time.clock_gettime_ns(time.CLOCK_BOOTTIME) // 1_000_000
        sampled = evidence["sampled_boottime_ms"]
        current = (evidence["boot"] == boot and 0 <= now - sampled <= 1500
                   and report["health"]["generation_consistent"] is True and report["health"]["trial_candidate"] is True
                   and all(report["services"][service]["health"]["state"] == "healthy"
                           for service in ("manager", "runtime", "connector"))
                   and scope.get("site_epoch") == version["config_epoch"]
                   and scope.get("site_generation") == version["generation_id"]
                   and scope.get("site_revision") == int(version["revision"])
                   and (hardware_sha256 is None or scope.get("hardware_sha256") == hardware_sha256))
        if not current:
            first = None
        elif first is None or sampled < first:
            first = sampled
        elif sampled - first >= 1500:
            return
        time.sleep(0.3)
    raise ValueError("health or active COW scope did not stay ready")


def verify_b1_health(device):
    require(boot_state() == ("B", 0, "B", 2, 0), "expected stable B1")
    pair = verify_pair(device)
    selected = pair["slots"]["B"]
    require(selected["manifest"] == B1_MANIFEST, "unexpected B1 fallback")
    for attempt in range(3):
        try:
            source = json.loads(run(ROOT, "plan-source"))
            break
        except subprocess.CalledProcessError:
            if attempt == 2:
                raise
            time.sleep(1)
    require(source["format"] == "sbk.edge.horus.plan-source.v1" and source["slot"] == "slot-b"
            and source["target_slot"] == "slot-a" and source["branch_id"] == selected["branch"],
            "Root plan-source is not bound to the retained B1 branch")
    verify_health(source["expected"], source["hardware_sha256"], wait_seconds=45)
    return "b1_health_ready"


def recover(command, device):
    with lock(STAGE / "candidate.ota-lock"):
        require(document(CONTROL / "maintenance-b8-stage.json")[0]["complete"] is True
                and not MARKER.exists() and not (CANDIDATE / "ready").exists(), "cancelled staging still active")
        pair = verify_pair(device)
        boot_id = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
        receipt = CONTROL / "maintenance-return-a.json"
        running, trial, stable, generation, attempts = boot_state()
        if command == "arm-a":
            require((running, trial, stable) == ("B", 0, "B"), "arming A requires stable B")
            intent = {"source_boot": boot_id, "generation": generation, "pair": pair}
            if receipt.exists():
                require(document(receipt)[0] == intent, "conflicting A recovery intent")
                if attempts == 2:
                    return "a_trial_already_armed"
            else:
                require(attempts == 0, "unexpected boot tickets")
                save(receipt, intent)
            require(attempts == 0, "incomplete recovery ticket write")
            run(BOOTCTL, "arm", "A")
            require(boot_state() == ("B", 0, "B", generation, 2), "A ticket readback differs")
            return "a_trial_armed"
        pending, _ = document(receipt)
        if (running, trial, stable, generation, attempts) == ("A", 0, "A", pending["generation"] + 1, 0):
            require(boot_id != pending["source_boot"] and pair == pending["pair"], "committed A does not match intent")
            verify_health(pair["slots"]["A"]["version"])
            if "confirmed_boot" not in pending:
                save(receipt, dict(pending, confirmed_boot=boot_id))
            return "a_stable_readback"
        require((running, trial, stable, generation, attempts) == ("A", 1, "B", pending["generation"], 1)
                and boot_id != pending["source_boot"] and pair == pending["pair"] and "confirmed_boot" not in pending,
                "A trial does not match recovery intent")
        verify_health(pair["slots"]["A"]["version"])
        run(BOOTCTL, "confirm")
        require(boot_state() == ("A", 1, "A", generation + 1, 0), "A stable record readback differs")
        save(receipt, dict(pending, confirmed_boot=boot_id))
        return "a_stable_committed"


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    clear = commands.add_parser("clear-cancelled")
    for label in ("operation", "job", "sha256"):
        clear.add_argument(label)
    retire_web = commands.add_parser("retire-failed-web-r28")
    retire_web.add_argument("job")
    retire_web.add_argument("sha256")
    commands.add_parser("verify-b1-health")
    commands.add_parser("retire-b0")
    commands.add_parser("retire-b0-after-r29")
    bootstrap = commands.add_parser(B0_PHASE)
    bootstrap.add_argument("--interrupt-after-detach", action="store_true")
    commands.add_parser("arm-a")
    commands.add_parser("confirm-a")
    args = parser.parse_args()
    try:
        device = physical_fixture()
        if args.command == "clear-cancelled":
            outcome = cleanup(args.operation, args.job, args.sha256)
        elif args.command == "retire-failed-web-r28":
            outcome = retire_failed_web(device, args.job, args.sha256)
        elif args.command == "verify-b1-health":
            outcome = verify_b1_health(device)
        elif args.command in ("retire-b0", "retire-b0-after-r29"):
            outcome = retire_b0(device, args.command == "retire-b0-after-r29")
        elif args.command == B0_PHASE:
            request_hash = signed_b0_bootstrap(device, args.interrupt_after_detach)
            outcome = retire_b0(device, True, request_hash, args.interrupt_after_detach)
        else:
            outcome = recover(args.command, device)
        print(json.dumps({"event": "horus_ota_maintenance_lab", "outcome": outcome}))
    except (ValueError, OSError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, f"Horus OTA maintenance lab denied: {error}\n")


if __name__ == "__main__":
    main()
