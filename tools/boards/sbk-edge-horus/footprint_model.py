"""File payload accounting and illustrative flash budgets, never a flash writer."""
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import stat

MIB = 1024 * 1024


def pseudo_path(name):
    path = PurePosixPath(name)
    if path.is_absolute() or ".." in path.parts or any(ord(c) < 32 or c in '\\"' for c in name):
        raise ValueError("Unsafe SquashFS pseudo filename")
    return '"' + name + '"'


def file_measure(path):
    digest = hashlib.sha256()
    length = 0
    with Path(path).open("rb") as stream:
        for block in iter(lambda: stream.read(MIB), b""):
            digest.update(block)
            length += len(block)
    return {"bytes": length, "sha256": digest.hexdigest()}


def inventory(root):
    """Do not follow symlinks; report payload bytes, not filesystem allocation."""
    root = Path(root)
    rows = []
    for directory, names, files in os.walk(root, followlinks=False):
        for name in sorted(names + files):
            path = Path(directory) / name
            info = path.lstat()
            row = {"path": path.relative_to(root).as_posix(), "mode": oct(stat.S_IMODE(info.st_mode))}
            if stat.S_ISLNK(info.st_mode):
                row.update(type="symlink", target=os.readlink(path), bytes=0)
            elif stat.S_ISDIR(info.st_mode):
                row.update(type="directory", bytes=0)
            elif stat.S_ISREG(info.st_mode):
                row.update(type="file", **file_measure(path))
                with path.open("rb") as stream:
                    header = stream.read(20)
                row["elf"] = header[:4] == b"\x7fELF"
                if row["elf"]:
                    row["elf_class"] = header[4]
                    row["elf_machine"] = int.from_bytes(header[18:20], "little")
            else:
                row.update(type="special", bytes=0)
            rows.append(row)
    return sorted(rows, key=lambda item: item["path"])


def payload_signature(rows):
    return {row["path"]: {key: row[key] for key in ("type", "bytes", "sha256", "target", "mode") if key in row}
            for row in rows}


def package_claims(text):
    claims = {}
    for line in text.splitlines():
        if not line.strip():
            continue
        owner, separator, raw = line.partition(",")
        if not separator or not re.fullmatch(r"[A-Za-z0-9_.+-]+", owner):
            raise ValueError("Malformed Buildroot package file claim")
        path = PurePosixPath(raw)
        if path.is_absolute() or ".." in path.parts:
            raise ValueError("Package claim escapes root")
        claims.setdefault(path.as_posix(), set()).add(owner)
    return claims


def account(rows, claims):
    groups = {}
    for row in rows:
        owners = sorted(claims.get(row["path"], set()))
        # Ambiguous ownership is one bucket, never counted once per claimant.
        bucket = owners[0] if len(owners) == 1 else "shared:" + "+".join(owners) if owners else "unattributed/post-build"
        group = groups.setdefault(bucket, {"package": bucket, "payload_bytes": 0, "regular_files": 0})
        if row["type"] == "file":
            group["payload_bytes"] += row["bytes"]
            group["regular_files"] += 1
    total = sum(row["bytes"] for row in rows if row["type"] == "file")
    assert sum(group["payload_bytes"] for group in groups.values()) == total
    unique = {(row["sha256"], row["bytes"]) for row in rows if row["type"] == "file"}
    return {"regular_payload_bytes": total, "unique_content_bytes": sum(size for _digest, size in unique),
            "counts": {kind: sum(row["type"] == kind for row in rows) for kind in ("file", "directory", "symlink", "special")},
            "packages": sorted(groups.values(), key=lambda item: (-item["payload_bytes"], item["package"]))}


def align_up(value, alignment=MIB):
    if type(value) is not int or value < 0 or type(alignment) is not int or alignment <= 0:
        raise ValueError("Invalid byte count/alignment")
    return (value + alignment - 1) // alignment * alignment


def budget(kernel_bytes, root_bytes, *, capacity_bytes=256000000, boot_bytes=8*MIB,
           recovery_bytes=32*MIB, data_bytes=32*MIB, reserve_bytes=8*MIB,
           growth_per_slot_bytes=8*MIB, fit_allowance_bytes=8*MIB, staging_allowance_bytes=4*MIB,
           usable_fraction_percent=100):
    """Hypothesis only: A/B plus one full slot bundle staged, explicit reserves."""
    values = (kernel_bytes, root_bytes, capacity_bytes, boot_bytes, recovery_bytes, data_bytes,
              reserve_bytes, growth_per_slot_bytes, fit_allowance_bytes, staging_allowance_bytes)
    if any(type(value) is not int or value < 0 for value in values) or capacity_bytes == 0:
        raise ValueError("Budget byte values must be nonnegative integers")
    if type(usable_fraction_percent) is not int or not 1 <= usable_fraction_percent <= 100:
        raise ValueError("Invalid usable fraction")
    slot = align_up(kernel_bytes + root_bytes + fit_allowance_bytes + growth_per_slot_bytes)
    staging = slot + staging_allowance_bytes
    total = boot_bytes + recovery_bytes + 2*slot + data_bytes + reserve_bytes + staging
    usable = capacity_bytes * usable_fraction_percent // 100
    return {"capacity_bytes": capacity_bytes, "usable_fraction_percent": usable_fraction_percent,
            "hypothetical_usable_bytes": usable, "slot_bytes": slot, "slot_count": 2,
            "kernel_bytes": kernel_bytes, "root_bytes": root_bytes, "boot_bytes": boot_bytes,
            "recovery_bytes": recovery_bytes, "data_bytes": data_bytes, "reserve_bytes": reserve_bytes,
            "growth_per_slot_bytes": growth_per_slot_bytes, "fit_allowance_bytes": fit_allowance_bytes,
            "staging_bytes": staging, "staging_allowance_bytes": staging_allowance_bytes,
            "total_bytes": total, "headroom_bytes": usable-total, "arithmetic_fits": total <= usable,
            "production_fit_proven": False,
            "assumptions": ["boot/recovery/data/reserve/growth are proposed budgets, not implemented volumes",
                            "one full slot bundle is staged; no streaming exemption",
                            "actual NAND geometry/ECC/UBI/bad-block overhead remains unknown",
                            "complete production application and OTA closure remain unmeasured"]}


def dynamic_info(text):
    return {"needed": re.findall(r"\(NEEDED\).*?\[([^\]]+)\]", text),
            "soname": next(iter(re.findall(r"\(SONAME\).*?\[([^\]]+)\]", text)), None),
            "runpath": re.findall(r"\((?:RUNPATH|RPATH)\).*?\[([^\]]+)\]", text)}


def resolve_in_root(root, raw):
    """Resolve absolute/relative target symlinks inside root, never host /usr."""
    pending = list(PurePosixPath("/" + str(raw).lstrip("/")).parts[1:])
    done, links = [], 0
    while pending:
        name = pending.pop(0)
        if name in ("", "."):
            continue
        if name == "..":
            if not done:
                raise ValueError("Symlink escapes measurement root")
            done.pop()
            continue
        candidate = Path(root).joinpath(*done, name)
        if candidate.is_symlink():
            links += 1
            if links > 40:
                raise ValueError("Symlink loop in target root")
            target = PurePosixPath(os.readlink(candidate))
            if target.is_absolute():
                done = []
            pending = list(target.parts[1:] if target.is_absolute() else target.parts) + pending
        else:
            done.append(name)
    result = Path(root).joinpath(*done)
    if not result.is_file():
        return None
    return result
