#!/usr/bin/env python3
"""Measure verified OS/app files and compression candidates, never flash them."""
import argparse
import csv
from datetime import datetime, timezone
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile

from build_bsp import build_lock, run_checked
from footprint_model import (MIB, account, budget, dynamic_info, file_measure, inventory,
                             package_claims, payload_signature, pseudo_path, resolve_in_root)
from verify_sbk import allow_cleanup


def save(path, value):
    Path(path).write_text(json.dumps(value, indent=2) + "\n")


def elf_closure(root, rows, readelf, entrypoints):
    metadata = {}
    for row in rows:
        if not row.get("elf"): continue
        if row["elf_class"] != 2 or row["elf_machine"] != 183:
            raise ValueError("Non-AArch64 ELF in target tree: " + row["path"])
        path = root / row["path"]
        text = subprocess.check_output([str(readelf), "-W", "-d", str(path)], text=True)
        metadata[row["path"]] = dynamic_info(text)
    missing, selected, queue = [], {}, list(entrypoints)
    while queue:
        name = queue.pop()
        if name in selected: continue
        path = resolve_in_root(root, name)
        if path is None:
            missing.append({"consumer": name, "dependency": name}); continue
        relative = path.relative_to(root).as_posix()
        if relative in selected: continue
        selected[relative] = file_measure(path)
        meta = metadata.get(relative)
        if meta is None: continue
        directories = []
        for runpath in meta["runpath"]:
            directories.extend(part.replace("${ORIGIN}", str(Path(relative).parent)).replace("$ORIGIN", str(Path(relative).parent))
                               for part in runpath.split(":"))
        directories.extend(("lib", "lib64", "usr/lib", "usr/lib64", "usr/lib/aarch64-linux-gnu"))
        for needed in meta["needed"]:
            provider = None
            for directory in directories:
                provider = resolve_in_root(root, directory.rstrip("/") + "/" + needed)
                if provider: break
            if provider:
                queue.append(provider.relative_to(root).as_posix())
            else:
                missing.append({"consumer": relative, "dependency": needed})
    return {"elf_count": len(metadata), "entrypoints": list(entrypoints), "files": selected,
            "unique_closure_bytes": sum(value["bytes"] for value in selected.values()), "missing": missing,
            "note": "DT_NEEDED SONAME/path closure only; target loader check verifies version requirements separately"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=Path, required=True)
    parser.add_argument("--bsp-source", type=Path, required=True)
    parser.add_argument("--scratch-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--apps", type=Path)
    args = parser.parse_args()
    if os.geteuid() == 0: parser.error("Run as an unprivileged Linux user")
    artifact, source = args.artifacts.resolve(strict=True), args.bsp_source.resolve(strict=True)
    output = args.output.resolve(); output.mkdir(parents=True, exist_ok=False)
    for name in ("measure_footprint.py", "footprint_model.py", "test_footprint_model.py", "measure_apps.py", "sbk-edge-horus-audit.cmake"):
        shutil.copyfile(Path(__file__).with_name(name), output / name)
    started = datetime.now(timezone.utc).isoformat()
    with tempfile.TemporaryDirectory(prefix="sbk-footprint-", dir=args.scratch_root) as temporary, (output / "measurement.log").open("w", buffering=1) as log:
        work = Path(temporary)
        def run(argv, capture=False):
            log.write("\n$ " + " ".join(map(str, argv)) + "\n"); log.flush()
            if capture:
                result = subprocess.check_output(list(map(str, argv)), stderr=log, text=True, timeout=900)
                log.write(result); return result
            run_checked(list(map(str, argv)), stdout=log, stderr=subprocess.STDOUT, timeout=900)
        try:
            manifest = json.loads((artifact / "build-manifest.json").read_text())
            receipt = json.loads((artifact / "sbk-verification.json").read_text())
            if receipt["result"] != "passed" or receipt["image"] != manifest["image"]:
                raise ValueError("OS artifact has no matching successful receipt")
            root_image = artifact / "rootfs.img"
            if file_measure(root_image) != manifest["rockdev_components"]["rootfs.img"]:
                raise ValueError("Rootfs image differs from published component")
            build = source / "buildroot/output/OK3562_Linux"
            root = work / "root"; root.mkdir()
            inputs = {"rootfs.img": file_measure(root_image), "build-manifest.json": file_measure(artifact / "build-manifest.json"),
                      "packages.json": file_measure(artifact / "packages.json"), "buildroot.config": file_measure(artifact / "buildroot.config"),
                      "kernel.config": file_measure(artifact / "kernel.config")}
            with build_lock(source.parent):
                for canonical, frozen in ((build / ".config", artifact / "buildroot.config"),
                                          (source / "kernel/.config", artifact / "kernel.config"),
                                          (build / "images/rootfs.ext4", root_image)):
                    if file_measure(canonical) != file_measure(frozen):
                        raise ValueError("Build cache does not match audited artifact: " + str(canonical))
                for name in ("boot.img", "parameter.txt"):
                    if file_measure((source / "rockdev" / name).resolve(strict=True)) != manifest["rockdev_components"][name]:
                        raise ValueError("BSP cache changed: " + name)
                run(["e2fsck", "-fn", root_image])
                fs_text = run(["dumpe2fs", "-h", root_image], capture=True)
                run(["debugfs", "-R", "rdump / " + str(root), root_image])
                kernel = work / "Image"
                run(["dumpimage", "-T", "flat_dt", "-p", "1", "-o", kernel, source / "rockdev/boot.img"])
                dtb = work / "board.dtb"
                run(["dumpimage", "-T", "flat_dt", "-p", "0", "-o", dtb, source / "rockdev/boot.img"])
                recovery_ramdisk = work / "recovery.cpio.gz"
                run(["dumpimage", "-T", "flat_dt", "-p", "2", "-o", recovery_ramdisk, source / "rockdev/recovery.img"])
                component_sizes = {name: file_measure((source / "rockdev" / name).resolve(strict=True))
                                   for name in ("boot.img", "recovery.img", "uboot.img", "MiniLoaderAll.bin", "misc.img", "oem.img", "userdata.img", "parameter.txt")}
                parameter_text = (source / "rockdev/parameter.txt").read_text()
                if file_measure(kernel) != file_measure(source / "kernel/arch/arm64/boot/Image"):
                    raise ValueError("Kernel is different from packaged FIT")
                claims_file = build / "build/packages-file-list.txt"
                claims = package_claims(claims_file.read_text())
                inputs["packages-file-list.txt"] = file_measure(claims_file)
                shutil.copyfile(claims_file, output / "packages-file-list.txt")
                # Same-build tar supplies final uid/gid/mode; contents are checked
                # against the verified ext4 dump before using any metadata.
                root_tar = build / "images/rootfs.tar"
                inputs["same-build-rootfs.tar"] = file_measure(root_tar)
                tar_metadata = {}
                with tarfile.open(root_tar) as archive:
                    for member in archive.getmembers():
                        name = member.name.removeprefix("./").rstrip("/")
                        if name in ("", "."): continue
                        if name.startswith("/") or ".." in Path(name).parts: raise ValueError("Unsafe rootfs tar path")
                        path = root / name
                        if member.isfile() or member.islnk():
                            if not path.is_file() or path.is_symlink(): raise ValueError("Tar/ext4 type mismatch: " + name)
                            content = archive.extractfile(member).read()
                            if hashlib.sha256(content).hexdigest() != file_measure(path)["sha256"]:
                                raise ValueError("Tar/ext4 content mismatch: " + name)
                        elif member.issym():
                            if not path.is_symlink() or os.readlink(path) != member.linkname: raise ValueError("Tar/ext4 link mismatch: " + name)
                        tar_metadata[name] = {"uid": member.uid, "gid": member.gid, "mode": member.mode}
            rows = inventory(root)
            for row in rows:
                if row["path"] in tar_metadata: row.update(tar_metadata[row["path"]])
            save(output / "os-files.json", rows)
            totals = account(rows, claims)
            with (output / "packages.csv").open("w", newline="") as stream:
                writer = csv.DictWriter(stream, fieldnames=("package", "payload_bytes", "regular_files"))
                writer.writeheader(); writer.writerows(totals["packages"])
            removable_docs = [r for r in rows if r["type"] == "file" and r["path"].startswith(("usr/share/doc/", "usr/share/man/", "usr/share/info/"))]
            top_files = sorted((r for r in rows if r["type"] == "file"), key=lambda r: -r["bytes"])[:30]
            modules = sum(r["bytes"] for r in rows if r["type"] == "file" and r["path"].startswith(("lib/modules/", "usr/lib/modules/")))
            firmware = sum(r["bytes"] for r in rows if r["type"] == "file" and r["path"].startswith(("lib/firmware/", "usr/lib/firmware/")))
            fs = {key: int(re.search(r"^" + re.escape(label) + r":\s+(\d+)", fs_text, re.M).group(1))
                  for key, label in (("block_size", "Block size"), ("block_count", "Block count"), ("free_blocks", "Free blocks"), ("inode_count", "Inode count"))}
            fs["used_blocks_bytes"] = (fs["block_count"]-fs["free_blocks"])*fs["block_size"]
            readelf = build / "host/bin/aarch64-buildroot-linux-gnu-readelf"
            os_entrypoints = tuple(row["path"] for row in rows if row["type"] == "file"
                                   and Path(row["path"]).name in ("sshd", "NetworkManager", "charon", "charon-systemd", "swanctl"))
            closure = elf_closure(root, rows, readelf, os_entrypoints)
            save(output / "os-elf-closure.json", closure)
            report = {"schema_version": 1, "started_utc": started, "source_build": artifact.name,
                      "measurement_only": True, "flashable": False, "production_fit_proven": False,
                      "inputs": inputs, "os": {**totals, "filesystem": fs, "largest_files": top_files,
                      "modules_bytes": modules, "firmware_bytes": firmware,
                      "documentation_payload_bytes": sum(r["bytes"] for r in removable_docs)},
                      "kernel": {"uncompressed": file_measure(kernel), "dtb": file_measure(dtb), "compressed": {}},
                      "bsp_components": component_sizes, "factory_parameter": parameter_text,
                      "recovery_ramdisk": file_measure(recovery_ramdisk),
                      "root_candidates": {}, "budget_scenarios": []}
            for codec, argv, decompress in (
                    ("gzip", ["gzip", "-n", "-9", "-c", str(kernel)], ["gzip", "-dc"]),
                    ("xz", ["xz", "-T2", "-6", "-c", str(kernel)], ["xz", "-dc"]),
                    ("lz4", ["lz4", "-l", "-9", "-c", str(kernel)], ["lz4", "-dc"])):
                candidate = output / ("kernel-measurement." + codec)
                with candidate.open("wb") as stream: run_checked(argv, stdout=stream, stderr=log, timeout=300)
                restored = work / ("kernel-restored-" + codec)
                with restored.open("wb") as stream: run_checked([*decompress, str(candidate)], stdout=stream, stderr=log, timeout=300)
                if file_measure(restored) != file_measure(kernel): raise ValueError("Kernel compression roundtrip failed")
                restored.unlink()
                report["kernel"]["compressed"][codec] = file_measure(candidate)
            def squash(label, tree, metadata):
                pseudo = work / (label + ".pseudo")
                definitions = []
                for name, attrs in sorted(metadata.items()):
                    if (tree / name).exists() or (tree / name).is_symlink():
                        definitions.append(f'{pseudo_path(name)} m {attrs["mode"]:o} {attrs["uid"]} {attrs["gid"]}')
                pseudo.write_text("\n".join(definitions) + "\n")
                before = payload_signature(inventory(tree))
                results = {}
                for codec in ("gzip", "xz", "zstd"):
                    image = output / (label + "-" + codec + ".squashfs")
                    run(["mksquashfs", tree, image, "-noappend", "-processors", "2", "-comp", codec,
                         "-root-uid", "0", "-root-gid", "0", "-pf", pseudo,
                         "-all-time", "0", "-mkfs-time", "0", "-no-progress"])
                    listing = run(["unsquashfs", "-lln", image], capture=True)
                    for name, attrs in metadata.items():
                        if attrs["uid"] == 0 and attrs["gid"] == 0: continue
                        if not (tree / name).exists() and not (tree / name).is_symlink(): continue
                        line = next((line for line in listing.splitlines() if line.endswith("squashfs-root/" + name)), "")
                        if not re.search(r"\s" + str(attrs["uid"]) + "/" + str(attrs["gid"]) + r"\s", line):
                            raise ValueError("SquashFS ownership replay failed: " + name)
                    restored = work / ("roundtrip-" + label + "-" + codec)
                    run(["unsquashfs", "-no-progress", "-d", restored, image])
                    after = payload_signature(inventory(restored))
                    # Metadata is applied to the candidate from same-build tar;
                    # unprivileged extraction cannot chown arbitrary IDs.
                    for value in before.values(): value.pop("mode", None)
                    for value in after.values(): value.pop("mode", None)
                    if before != after: raise ValueError("SquashFS content/link roundtrip differs: " + label + "/" + codec)
                    allow_cleanup(restored); shutil.rmtree(restored)
                    results[codec] = file_measure(image)
                return results
            report["root_candidates"]["os"] = squash("os", root, tar_metadata)
            if args.apps:
                apps = args.apps.resolve(strict=True)
                app_report = json.loads((apps / "app-measurements.json").read_text())
                if app_report["result"] not in ("measured", "partial"): raise ValueError("No measured app payload available")
                stage = Path(app_report["payload_root"]).resolve(strict=True)
                report["app_inputs"] = {"app-measurements.json": file_measure(apps / "app-measurements.json"),
                                        "source-inputs.json": file_measure(apps / "source-inputs.json"),
                                        "payload.tar.gz": file_measure(apps / "payload.tar.gz")}
                app_rows = inventory(stage)
                for row in app_rows:
                    target = root / row["path"]
                    if row["type"] == "directory": target.mkdir(parents=True, exist_ok=True); continue
                    if target.exists() or target.is_symlink(): raise ValueError("App would overwrite OS file: " + row["path"])
                    target.parent.mkdir(parents=True, exist_ok=True)
                    if row["type"] == "symlink": target.symlink_to(row["target"])
                    elif row["type"] == "file": shutil.copyfile(stage / row["path"], target); target.chmod(int(row["mode"], 8))
                    tar_metadata[row["path"]] = {"uid": 0, "gid": 0, "mode": target.lstat().st_mode & 0o7777}
                combined = inventory(root)
                report["apps"] = {"binaries": app_report["binaries"], "payload": account(app_rows, {}),
                                  "production_payload_complete": False, "missing_targets": app_report["missing_targets"],
                                  "script_runtime_missing": ["/usr/bin/python3"] if not (root / "usr/bin/python3").exists() else []}
                combined_closure = elf_closure(root, combined, readelf, tuple("usr/bin/" + name for name in app_report["binaries"]))
                save(output / "app-elf-closure.json", combined_closure)
                report["apps"]["missing_dsos"] = combined_closure["missing"]
                report["root_candidates"]["os-plus-current-apps"] = squash("os-plus-current-apps", root, tar_metadata)
                # Loader --list validates actual target symbol-version closure;
                # it does not execute the development daemon/main function.
                (root / "qemu").touch()
                loader_results = {}
                for name in app_report["binaries"]:
                    argv = ["bwrap", "--unshare-user", "--uid", "0", "--gid", "0", "--unshare-net", "--unshare-pid",
                            "--die-with-parent", "--ro-bind", str(root), "/", "--proc", "/proc", "--dev", "/dev",
                            "--ro-bind", shutil.which("qemu-aarch64-static"), "/qemu", "/qemu", "/lib/ld-linux-aarch64.so.1",
                            "--list", "/usr/bin/" + name]
                    with (output / (name + ".loader.log")).open("w") as capture:
                        status = run_checked(argv, check=False, stdout=capture, stderr=subprocess.STDOUT, timeout=30).returncode
                    loader_results[name] = status
                report["apps"]["target_loader_exit"] = loader_results
                (root / "qemu").unlink()
            # Dry experiment only. Removing hwdb/locale is not claimed to be
            # feature-equivalent; product inventory and service tests must decide.
            trimmed = work / "trimmed-root"
            shutil.copytree(root, trimmed, symlinks=True)
            removed = []
            for relative in ("usr/share/doc", "usr/share/man", "usr/share/info",
                             "usr/lib/locale/locale-archive", "etc/udev/hwdb.bin"):
                target = trimmed / relative
                if not target.exists() or target.is_symlink(): continue
                target.resolve(strict=True).relative_to(trimmed.resolve(strict=True))
                if target.is_dir():
                    removed += [row for row in inventory(target) if row["type"] == "file"]
                    shutil.rmtree(target)
                else:
                    removed.append({"path": relative, **file_measure(target)})
                    target.unlink()
            report["trim_experiment"] = {"removed": removed, "removed_payload_bytes": sum(row["bytes"] for row in removed),
                                         "feature_equivalent": False, "requires": ["confirm locale requirements", "validate udev/device inventory without full hwdb"]}
            label = "trimmed-os-plus-current-apps" if args.apps else "trimmed-os"
            report["root_candidates"][label] = squash(label, trimmed, tar_metadata)
            # Slot proposals are constraints, not measured product payloads.
            os_xz = report["root_candidates"]["os"]["xz"]["bytes"]
            gzip_kernel = report["kernel"]["compressed"]["gzip"]["bytes"]
            report["fixed_slot_proposals"] = []
            for slot_mib in (44, 46, 48, 50, 52):
                root_bound = slot_mib*MIB - gzip_kernel - 16*MIB
                case = budget(gzip_kernel, root_bound)
                case.update(root_bound_bytes=root_bound, additional_compressed_root_budget_bytes=root_bound-os_xz,
                            measured_os_within_bound=os_xz <= root_bound,
                            proposal="keep-measured-OS/conditional-full-app", slot_target_mib=slot_mib)
                report["fixed_slot_proposals"].append(case)
            compact = budget(8*MIB, 29*MIB, recovery_bytes=24*MIB, fit_allowance_bytes=MIB)
            compact.update(proposal="future-headless-target-not-measured", slot_target_mib=46,
                           requires=["kernel gzip <=8MiB", "complete OS+app root XZ <=29MiB", "independent recovery <=24MiB", "FIT overhead <=1MiB"])
            report["fixed_slot_proposals"].append(compact)
            for root_name, variants in report["root_candidates"].items():
                for kernel_name, kernel_measure in {"uncompressed": report["kernel"]["uncompressed"], **report["kernel"]["compressed"]}.items():
                    for codec, measured in variants.items():
                        for usable in (100, 95, 90):
                            report["budget_scenarios"].append({"root_variant": root_name, "root_compression": codec,
                                "kernel_compression": kernel_name, **budget(kernel_measure["bytes"], measured["bytes"], usable_fraction_percent=usable)})
            report.update(result="measured", finished_utc=datetime.now(timezone.utc).isoformat(),
                          limitations=["SquashFS and compressed kernels are measurement files, not board boot images",
                                       "same-build tar metadata replay; hardlink identities/flash xattr overhead not certified",
                                       "package payload sums count path bytes; actual ext4 used blocks reported separately",
                                       "partial development application; missing production/OTA/Python closure cannot be assumed zero",
                                       "compressed filesystem/kernel boot, RAM and target flash geometry require separate implementation/HIL"])
            save(output / "footprint.json", report)
            print(json.dumps({"result": report["result"], "os_payload_bytes": totals["regular_payload_bytes"],
                              "ext4_used_bytes": fs["used_blocks_bytes"], "kernel": report["kernel"],
                              "root_candidates": report["root_candidates"]}), flush=True)
        finally:
            allow_cleanup(work)


if __name__ == "__main__":
    main()
