#!/usr/bin/env python3
"""Prepare Horus bench installed trust and seed a new, file-backed OTA archive."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

from build_bsp import measure
from horus_ota_bench_layout import (COMPACT_ARCHIVE_RESERVE_BYTES, COMPACT_BUNDLE_BYTES, COMPACT_EVIDENCE_BYTES,
                                    FILES, MAX_BUNDLE_BYTES, MIB, RESERVE_BYTES, fields, run)


CONFIG = "/etc/sbk-edge/horus-ota"
ARCHIVE = "/run/horus/ota/archive"
EXEC = "/usr/libexec/sbk-edge"
COMPATIBLE = "sbk.edge.horus-r1.ota-bench"
KEYRING = f"{CONFIG}/ca.pem"
COMPONENTS = {"manager": "usr/bin/sbk-edge-manager-config-lab",
              "runtime": "usr/bin/sbk-edge-runtime-service",
              "connector": "usr/bin/sbk-edge-connector",
              "update-agent": "usr/libexec/sbk-edge/sbk-edge-horus-root"}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def digest_file(path):
    return measure(path)["sha256"]


def unique_json(bytes_):
    def object_pairs(pairs):
        result = dict(pairs)
        if len(result) != len(pairs):
            raise ValueError("Duplicate JSON field in factory input")
        return result
    return json.loads(bytes_, object_pairs_hook=object_pairs)


def write_json(path, value):
    with path.open("x", encoding="utf-8") as stream:
        json.dump(value, stream, sort_keys=True, separators=(",", ":"))
        stream.write("\n")


def copy_certificate(source, target):
    pem = source.read_bytes()
    if len(pem) > 64 * 1024 or not re.fullmatch(
            rb"\s*(?:-----BEGIN CERTIFICATE-----\s+[a-zA-Z0-9+/=\s]+?-----END CERTIFICATE-----\s*)+", pem):
        raise ValueError("Horus installed trust requires an X.509 public certificate file")
    run(["openssl", "x509", "-in", source, "-noout"])
    fd = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, "wb") as stream:
        stream.write(pem)


def trust(root, keyring, platform_policy, compact=False):
    config = root / CONFIG.removeprefix("/")
    config.mkdir(mode=0o755, parents=True, exist_ok=True)
    platform = unique_json(platform_policy.read_bytes())
    if (platform["format"] != "sbk.edge.update-platform" or platform["platform"]["compatible"] != COMPATIBLE):
        raise ValueError("Wrong Horus bench platform policy")
    copy_certificate(keyring, root / KEYRING.removeprefix("/"))
    write_json(config / "platform.json", platform)
    verifier = {}
    for field, path in {"reader": f"{EXEC}/sbk-edge-rauc-reader", "sandbox": f"{EXEC}/sbk-edge-ota-reader-sandbox",
                        "unsquashfs": f"{EXEC}/unsquashfs", "keyring": KEYRING}.items():
        verifier[field] = {"path": path, "sha256": digest_file(root / path.removeprefix("/"))}
    verifier["library_directory"] = f"{EXEC}/horus-ota-reader-libs"
    bundle_limit = COMPACT_BUNDLE_BYTES if compact else MAX_BUNDLE_BYTES
    write_json(config / "installed-trust.json", {
        "format": "sbk.edge.installed-trust", "format_version": 3 if compact else 2, "revision": "1",
        "verifier": verifier, "platform": {"root": CONFIG, "path": "platform.json"},
        "candidate_stage": "/run/horus/ota/stage/candidate",
        "slots": [{"slot": slot, "component_root": f"/run/horus/ota/{slot}", "record_root": f"{ARCHIVE}/references",
                   "retained_stage_root": f"{ARCHIVE}/{slot}"} for slot in ("slot-a", "slot-b")],
        "limits": {"artifact_bytes": str(bundle_limit), "stage_quota_bytes": str((1 if compact else 2) * bundle_limit + MIB),
                   "reserve_free_bytes": str(RESERVE_BYTES), "component_bytes": str(24 * MIB),
                   "total_component_bytes": str(48 * MIB), "prepare_timeout_ms": 30000},
    })


def squash_file(image, path):
    return subprocess.check_output(["unsquashfs", "-cat", "-strict-errors", "-no-wildcards", str(image),
                                    path.removeprefix("/")], timeout=30)


def check_keyring_metadata(image):
    member = KEYRING.removeprefix("/")
    listing = subprocess.check_output(["unsquashfs", "-lln", "-strict-errors", "-no-wildcards",
                                       str(image), member], text=True, timeout=30)
    entries = [line.split(maxsplit=5) for line in listing.splitlines()
               if line.endswith(f" squashfs-root/{member}")]
    if len(entries) != 1 or entries[0][:2] != ["-rw-------", "0/0"]:
        raise ValueError(f"{image}: {KEYRING} must be a regular file owned by 0:0 with mode 0600")


def checked_component(image, component, expected):
    path = COMPONENTS[component]
    raw = squash_file(image, path)
    if len(raw) > 24 * MIB or raw[:6] != b"\x7fELF\x02\x01" or raw[18:20] != b"\xb7\x00" or sha(raw) != expected:
        raise ValueError(f"Factory image component mismatch: {path}")
    return {"id": component, "path": path}


def check_archive(reader, keyring, bundle, boot, rootfs, slot, deployment, compact=False):
    check_keyring_metadata(rootfs)
    with bundle.open("rb") as artifact, keyring.open("rb") as ca:
        inherited = (artifact.fileno(), ca.fileno())
        result = subprocess.run([reader, *map(str, inherited)], pass_fds=inherited,
                                capture_output=True, timeout=35, check=False)
        if result.returncode != 0:
            raise ValueError(f"Factory reader rejected slot {slot} (exit {result.returncode}): "
                             + result.stderr.decode(errors="replace")[-400:])
        report = unique_json(result.stdout)
    product_bytes = squash_file(bundle, "sbk-release.json")
    product = unique_json(product_bytes)
    if (report["protocol"] != "sbk.edge.rauc-reader.v3" or report["compatible"] != COMPATIBLE or
            report["target_bootname"] != slot or report["manifest_sha256"] != sha(product_bytes) or
            report["fit_sha256"] != digest_file(boot) or report["fit_bytes"] != boot.stat().st_size or
            report["rootfs_sha256"] != digest_file(rootfs) or report["rootfs_bytes"] != rootfs.stat().st_size or
            product["platform"] != deployment["platform"] or product["security_version"] < deployment["security_floor"]):
        raise ValueError(f"Signed factory slot {slot} differs from the image payload or platform policy")
    declared = product["components"]
    requested = set(deployment["required_components"])
    if (not {"manager", "runtime", "connector", "update-agent"} <= requested or
            {entry["id"] for entry in declared} != requested or len(declared) != len(requested)):
        raise ValueError("Factory release must declare all bench component binaries")
    if (squash_file(rootfs, KEYRING) != keyring.read_bytes() or
            unique_json(squash_file(rootfs, f"{CONFIG}/platform.json")) != deployment):
        raise ValueError(f"Factory trust differs from the firmware for slot {slot}")
    boot_trust = unique_json(squash_file(rootfs, f"{CONFIG}/installed-trust.json"))
    if (boot_trust["format_version"] != (3 if compact else 2) or boot_trust["verifier"]["keyring"] !=
            {"path": KEYRING, "sha256": digest_file(keyring)}):
        raise ValueError(f"Factory trust pin differs for slot {slot}")
    return product, report, [checked_component(rootfs, item["id"], item["sha256"]) for item in declared]


def retain_cms(bundle, archive_job, archive, product):
    with bundle.open("rb") as raw:
        raw.seek(-8, os.SEEK_END)
        size = int.from_bytes(raw.read(8), "big")
        if not 0 < size <= 64 * 1024 or size >= archive["bytes"] - 8:
            raise ValueError("Invalid RAUC CMS length")
        raw.seek(-8 - size, os.SEEK_END)
        signature = raw.read(size)
    binding = (f"\nsbk.edge.horus-retained-evidence.v1 {archive_job} {archive['sha256']} {archive['bytes']}\n").encode()
    evidence = size.to_bytes(4, "big") + signature + binding + product
    if len(signature) != size or len(evidence) > COMPACT_EVIDENCE_BYTES:
        raise ValueError("RAUC evidence exceeds archive quota")
    return evidence


def factory_lineage(registry):
    expected = {"format", "format_version", "registry_id", "reset_epoch", "source_branch_id", "source",
                "revision", "reset_generation", "barrier", "jobs"}
    if (set(registry) != expected or registry["format"] != "sbk.config.branch-registry" or
            type(registry["format_version"]) is not int or registry["format_version"] != 1 or
            registry["revision"] != "1" or registry["reset_generation"] != "1" or
            registry["jobs"] != [] or registry["barrier"] is not None):
        raise ValueError("Expected the initial registry created by Manager")
    source = registry["source"]
    if (set(source) != {"store_id", "binding_id", "config_epoch", "revision", "generation_id"} or
            source["revision"] != "1" or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,63}", source["binding_id"])):
        raise ValueError("Invalid Manager factory source version")
    identifiers = {key: registry[key] for key in ("registry_id", "reset_epoch", "source_branch_id")}
    identifiers.update({key: source[key] for key in ("store_id", "config_epoch", "generation_id")})
    for key, value in identifiers.items():
        if not re.fullmatch(r"[0-9a-f]{32}", value) or not int(value, 16):
            raise ValueError(f"Invalid Manager factory identity: {key}")
    return {"branch_id": registry["source_branch_id"], "reset_epoch": registry["reset_epoch"],
            "reset_generation": registry["reset_generation"], "initial_version": source, "prepared": None}


def seed_tree(args, tree):
    deployment = unique_json(args.platform.read_bytes())
    registry = unique_json(args.registry.read_bytes())
    selection_seed = factory_lineage(registry)
    context_rows, selection_rows, observed = [], [], {}
    for bootname in ("A", "B"):
        logical = "slot-" + bootname.lower()
        bundle, fit, rootfs = getattr(args, "slot_" + bootname.lower())
        limit = COMPACT_BUNDLE_BYTES if args.compact else MAX_BUNDLE_BYTES
        if not 0 < bundle.stat().st_size <= limit:
            raise ValueError(f"Factory bundle {bootname} exceeds the OTA limit")
        product, signed, components = check_archive(args.reader, args.keyring, bundle, fit, rootfs, bootname, deployment, args.compact)
        manifest = signed["manifest_sha256"]
        archive = measure(bundle)
        archive_job = sha(f"horus-factory/{logical}/{archive['sha256']}".encode())[:32]
        leaf = f"{logical}-g0-{manifest}"
        relative = tree / logical / leaf
        ready = relative / "ready"
        ready.mkdir(parents=True)
        (relative / "owner.lock").touch(mode=0o600)
        artifact = ready / "artifact.raucb"
        if args.compact:
            artifact.write_bytes(retain_cms(bundle, archive_job, archive, squash_file(bundle, "sbk-release.json")))
        else:
            shutil.copyfile(bundle, artifact)
        artifact.chmod(0o400)
        if args.compact:
            with artifact.open("rb") as source, args.keyring.open("rb") as ca:
                inherited = (source.fileno(), ca.fileno())
                reverified = subprocess.run([args.reader, *map(str, inherited), "retained"],
                                            pass_fds=inherited, capture_output=True, check=True, timeout=35)
            expected = dict(signed, protocol="sbk.edge.horus-retained-reader.v1")
            if unique_json(reverified.stdout) != expected:
                raise ValueError(f"Factory evidence differs from the verified bundle: {bootname}")
        staged = measure(artifact)
        identity = {"format": "sbk.edge.staged-artifact.v1", "job": archive_job,
                    "sha256": staged["sha256"], "bytes": staged["bytes"]}
        write_json(ready / "identity.json", identity)
        reference = {"format": "sbk.edge.installed-release", "format_version": 2, "revision": "1",
                     "slot": logical, "release_id": product["release_id"], "manifest_sha256": manifest,
                     "bundle_sha256": archive["sha256"], "archive_job": archive_job, "bundle_bytes": str(archive["bytes"]),
                     "install_generation": "0", "install_operation_id": None, "job_id": None, "components": components}
        write_json(tree / "references" / f"{leaf}.json", reference)
        context_rows.append({"slot": logical, "release_sha256": manifest, "generation": "0",
                             "operation_id": None, "job_id": None})
        selection_rows.append({"slot": logical, "release_sha256": manifest, "install_generation": "0",
                               "install_operation_id": None, "job_id": None, **selection_seed})
        observed[bootname] = {"manifest": manifest, **archive, **({"retained_evidence": staged} if args.compact else {})}
    ids = "/".join(row["release_sha256"] for row in context_rows) + "/" + registry["registry_id"]
    write_json(tree / "install-context" / "install-context.json",
               {"format": "sbk.update.committed-install-context", "version": 1, "revision": "1",
                "context_id": sha(f"horus-factory/context/{ids}".encode())[:32], "slots": context_rows})
    write_json(tree / "selection" / "selection.json",
               {"format": "sbk.config.boot-selection", "version": 1, "revision": "1", "registry_id": registry["registry_id"],
                "selection_id": sha(f"horus-factory/selection/{ids}".encode())[:32], "slots": selection_rows})
    return observed


def seed(args):
    archive = args.volumes / FILES["ota_archive"]
    if not archive.is_file() or archive.is_symlink():
        raise ValueError("Factory output requires the regular archive image from the layout recipe")
    with tempfile.TemporaryDirectory(prefix="horus-factory-", dir=args.volumes) as directory:
        work = Path(directory)
        tree = work / "tree"
        for leaf in ("slot-a", "slot-b", "references", "install-context", "selection"):
            (tree / leaf).mkdir(parents=True)
            listing = run(["debugfs", "-R", f"ls -p /{leaf}", archive])
            names = {line.split("/")[5] for line in listing.splitlines() if line.startswith("/")}
            if names != {".", "..", "owner.lock"}:
                raise ValueError(f"Archive owner is already initialized: {leaf}")
        report = seed_tree(args, tree)
        staged = work / "archive.img"
        shutil.copyfile(archive, staged)
        batch = work / "debugfs.commands"
        commands = []
        for node in sorted(tree.rglob("*")):
            relative = node.relative_to(tree)
            if len(relative.parts) == 1:
                continue
            name = "/" + relative.as_posix()
            if node.is_dir():
                commands.extend((f"mkdir {name}", f"set_inode_field {name} mode 040700"))
            else:
                commands.append(f'write "{node}" {name}')
                mode = "0100400" if node.name == "artifact.raucb" else "0100600"
                commands.append(f"set_inode_field {name} mode {mode}")
            commands.extend((f"set_inode_field {name} uid 0", f"set_inode_field {name} gid 0"))
        batch.write_text("\n".join(commands) + "\n")
        run(["debugfs", "-w", "-f", batch, staged])
        run(["e2fsck", "-fn", staged])
        readback = work / "readback"
        for node in sorted(tree.rglob("*")):
            relative = node.relative_to(tree)
            if len(relative.parts) == 1:
                continue
            name = "/" + relative.as_posix()
            stat = run(["debugfs", "-R", f"stat {name}", staged])
            permission = "0700" if node.is_dir() else ("0400" if node.name == "artifact.raucb" else "0600")
            if (not re.search(r"User:\s+0\s+Group:\s+0\b", stat) or
                    not re.search(rf"Mode:\s+{permission}\b", stat)):
                raise ValueError(f"Factory owner or mode mismatch: {name}")
            if node.is_file():
                readback.unlink(missing_ok=True)
                run(["debugfs", "-R", f'dump {name} "{readback}"', staged])
                if measure(node) != measure(readback):
                    raise ValueError(f"Archive readback differs: {name}")
        info = fields(run(["dumpe2fs", "-h", staged]))
        remaining = int(info["Free blocks"]) * int(info["Block size"])
        required = (2 * COMPACT_EVIDENCE_BYTES + 2 * MIB + COMPACT_ARCHIVE_RESERVE_BYTES if args.compact
                    else 2 * MAX_BUNDLE_BYTES + RESERVE_BYTES)
        if remaining < required:
            raise ValueError("Insufficient p10 space for retained factory archives and two additional generations")
        with staged.open("rb") as stream:
            os.fsync(stream.fileno())
        os.replace(staged, archive)
        directory_fd = os.open(args.volumes, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory_fd)
        finally:
            os.close(directory_fd)
        return {"factory_archives": report, "remaining_bytes": remaining, "archive": measure(archive)}


def main():
    os.umask(0o022)
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    config = modes.add_parser("trust")
    config.add_argument("--compact", action="store_true")
    for name in ("root", "keyring", "platform"):
        config.add_argument("--" + name, type=Path, required=True)
    factory = modes.add_parser("seed")
    factory.add_argument("--compact", action="store_true")
    for name in ("volumes", "reader", "registry", "keyring", "platform"):
        factory.add_argument("--" + name, type=Path, required=True)
    for name in ("slot-a", "slot-b"):
        factory.add_argument("--" + name, type=Path, nargs=3, metavar=("BUNDLE", "FIT", "ROOTFS"), required=True)
    args = parser.parse_args()
    if args.mode == "trust":
        trust(args.root, args.keyring, args.platform, args.compact)
    else:
        print(json.dumps(seed(args), indent=2))


if __name__ == "__main__":
    main()
