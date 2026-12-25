#!/usr/bin/env python3
"""Check the signed Horus image table against payloads from a pinned RKFW."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

from build_bsp import measure


COMPATIBLE = "sbk.edge.horus-r1.ota-bench"
REPO = Path(__file__).resolve().parents[3]


def check(args):
    components = json.loads(args.firmware_manifest.read_text())["components"]
    tool = json.loads(args.rauc_json.read_text())
    reader = json.loads(args.reader_json.read_text())
    lock = json.loads((REPO / "dependencies.lock.json").read_text())["dependencies"]["rauc"]
    for name, manifest in (("tool", tool), ("reader", reader)):
        if manifest["source"] != lock or measure(Path(manifest[name]))["sha256"] != manifest[f"{name}_sha256"]:
            raise ValueError(f"Unpinned RAUC {name}")
    if measure(REPO / "tools/ota/rauc-verify-reader.c")["sha256"] != reader["bridge_source_sha256"]:
        raise ValueError("Reader source changed after build")
    payload = args.payload.resolve(strict=True)
    for name in ("boot.img", "rootfs.img", "boot_b.img", "rootfs_b.img"):
        if measure(payload / name) != components[name]:
            raise ValueError(f"Payload {name} differs from the input firmware manifest")
    environment = {**os.environ, **tool["environment"], "LC_ALL": "C"}
    if args.squashfs_bin:
        environment["PATH"] = f"{args.squashfs_bin}:{environment['PATH']}"

    def run(command, expected=0, pass_fds=()):
        result = subprocess.run(tuple(map(str, command)), env=environment, pass_fds=pass_fds, check=False,
                                capture_output=True, text=True, timeout=90)
        if result.returncode != expected:
            raise RuntimeError(f"{command[0]} returned {result.returncode}, expected {expected}: "
                               f"{result.stderr[-1500:]}{result.stdout[-1000:]}")
        return result.stdout

    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="horus-verity-", dir=args.scratch) as temp:
        work = Path(temp)
        for prefix in ("trusted", "other"):
            run(["openssl", "req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
                 "-keyout", work / f"{prefix}.key", "-out", work / f"{prefix}.pem", "-subj", f"/CN=Horus-LAB-{prefix}",
                 "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign"])
        run(["openssl", "req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", work / "signer.key",
             "-out", work / "signer.csr", "-subj", "/CN=Horus-LAB-signer"])
        extensions = work / "codesign.conf"
        extensions.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n")
        run(["openssl", "x509", "-req", "-in", work / "signer.csr", "-CA", work / "trusted.pem", "-CAkey",
             work / "trusted.key", "-CAcreateserial", "-days", "1", "-extfile", extensions, "-out", work / "signer.pem"])
        config = work / "system.conf"
        config.write_text(f"[system]\ncompatible={COMPATIBLE}\nbootloader=noop\nbundle-formats=verity\n")
        content = work / "content"
        content.mkdir()
        release = json.loads((REPO / "tests/fixtures/update/release-v1.json").read_text())
        release["platform"]["compatible"] = COMPATIBLE
        release["build_id"] = "horus-fixture-payload-table"

        def sign(slot, boot, rootfs, target=True, name=COMPATIBLE):
            for leaf, source in (("boot.img", boot), ("rootfs.img", rootfs)):
                (content / leaf).unlink(missing_ok=True)
                os.link(payload / source, content / leaf)
            release["platform"]["compatible"] = name
            document = json.dumps(release).encode()
            (content / "sbk-release.json").write_bytes(document)
            text = (f"[update]\ncompatible={name}\nversion=0.2.0\n[bundle]\nformat=verity\n"
                    "[image.horus-boot]\nfilename=boot.img\n[image.rootfs]\nfilename=rootfs.img\n"
                    f"[meta.sbk-edge]\nrelease-manifest-sha256={hashlib.sha256(document).hexdigest()}\n")
            if target:
                text += f"target-bootname={slot}\n"
            (content / "manifest.raucm").write_text(text)
            bundle = work / "test.raucb"
            bundle.unlink(missing_ok=True)
            run([tool["tool"], "-c", config, "bundle", f"--cert={work / 'signer.pem'}", f"--key={work / 'signer.key'}",
                 "--mksquashfs-args=-processors 2", content, bundle])
            return bundle

        def inspect(bundle, keyring="trusted.pem", expected=0):
            with bundle.open("rb") as signed, (work / keyring).open("rb") as key:
                fds = signed.fileno(), key.fileno()
                return run([reader["reader"], *fds], expected, fds)

        results = {}
        for slot, boot, rootfs in (("A", "boot.img", "rootfs.img"), ("B", "boot_b.img", "rootfs_b.img")):
            bundle = sign(slot, boot, rootfs)
            info = json.loads(inspect(bundle))
            if (info["protocol"] != "sbk.edge.rauc-reader.v3" or info["target_bootname"] != slot or
                    {"bytes": info["fit_bytes"], "sha256": info["fit_sha256"]} != components[boot] or
                    {"bytes": info["rootfs_bytes"], "sha256": info["rootfs_sha256"]} != components[rootfs]):
                raise ValueError(f"Signed payload table for slot {slot}")
            results[slot] = {"bundle": measure(bundle), "fit": components[boot], "rootfs": components[rootfs]}
            if args.native_probe:
                stage = work / f"native-stage-{slot}"
                stage.mkdir(mode=0o700)
                config_file = work / "probe.json"

                def pinned(path):
                    path = Path(path).resolve(strict=True)
                    return {"path": str(path), "sha256": measure(path)["sha256"]}

                archive_fixture = work / f"archive-fixture-{slot}.json"
                trust = json.loads((REPO / "tests/fixtures/update/installed-trust-v2.json").read_text())
                trust["verifier"] = {"keyring": pinned(work / "trusted.pem"), "reader": pinned(reader["reader"]),
                    "sandbox": pinned(args.sandbox), "unsquashfs": pinned(args.squashfs_bin / "unsquashfs"),
                    "library_directory": reader["environment"]["LD_LIBRARY_PATH"]}
                trust["candidate_stage"] = str(stage)
                for entry in trust["slots"]:
                    archive_root = work / f"archive-{slot}-{entry['slot']}"
                    archive_root.mkdir(mode=0o700)
                    entry["retained_stage_root"] = str(archive_root)
                archive_fixture.write_text(json.dumps(trust))
                config_file.write_text(json.dumps({"horus_payload_probe": True, "bundle": str(bundle), "stage_root": str(stage),
                    "expected": {**results[slot]["bundle"], "job": f"{ord(slot):032x}"},
                    **trust["verifier"], "archive_fixture": str(archive_fixture)}))
                native = json.loads(run([args.native_probe, config_file]))
                names = ("target_bootname", "fit_sha256", "fit_bytes", "rootfs_sha256", "rootfs_bytes")
                if not native["signature_verified"] or not native["live"] or native["horus_payloads"] != {name: info[name] for name in names}:
                    raise ValueError(f"C++ signed payload table for slot {slot}")
                if native["horus_extraction"]["verified"] is not True:
                    raise ValueError(f"C++ authenticated extraction for slot {slot}: {native['horus_extraction']}")
                if native["horus_archive_reopened"] is not True:
                    raise ValueError(f"C++ retained archive reopen for slot {slot}")
        inspect(bundle, "other.pem", expected=12)
        with bundle.open("r+b") as image:
            image.seek(8192)
            byte = image.read(1)
            image.seek(8192)
            image.write(bytes([byte[0] ^ 1]))
        inspect(bundle, expected=13)
        inspect(sign("X", "boot.img", "rootfs.img"), expected=14)
        inspect(sign("A", "boot.img", "rootfs.img", target=False), expected=14)
        legacy = json.loads(inspect(sign("A", "boot.img", "rootfs.img", name="sbk.edge.qemu.ab-model")))
        if legacy["protocol"] != "sbk.edge.rauc-reader.v2" or "target_bootname" in legacy:
            raise ValueError("Legacy protocol changed")
        return {"cases": {"signed_slot_a": True, "signed_slot_b": True, "wrong_ca": True, "tampered_payload": True,
                          "wrong_target": True, "missing_target": True, "legacy_protocol": True},
                "cpp_verifier_slots": list(results) if args.native_probe else [],
                "cpp_archive_slots": list(results) if args.native_probe else [], "readback": results}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("payload", "firmware-manifest", "rauc-json", "reader-json", "scratch"):
        parser.add_argument("--" + name, required=True, type=Path)
    parser.add_argument("--squashfs-bin", type=Path)
    parser.add_argument("--native-probe", type=Path)
    parser.add_argument("--sandbox", type=Path)
    args = parser.parse_args()
    if args.native_probe and not (args.sandbox and args.squashfs_bin):
        parser.error("The native probe requires --sandbox and --squashfs-bin")
    print(json.dumps(check(args), indent=2))
