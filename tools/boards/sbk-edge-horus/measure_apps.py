#!/usr/bin/env python3
"""Build existing development executables with the board SDK for size evidence.

No production gate is removed; these bytes are not a complete product payload.
All authored source/configuration is snapshotted from the Windows repository.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

from footprint_model import file_measure
from build_bsp import run_checked

TARGETS = {
    "sbk-edge-runtime": "apps/runtime/sbk-edge-runtime",
    "sbk-edge-runtime-service": "sbk-edge-runtime-service",
    "sbk-edge-manager-config-lab": "tests/sbk-edge-manager-config-lab",
    "sbk-edge-net-agent-lab": "tests/sbk-edge-net-agent-lab",
    "sbk-edge-manager-web": "apps/manager/web/sbk-edge-manager-web",
    "sbk-edge-update-lab": "apps/update-agent/sbk-edge-update-lab",
    "sbk-edge-ota-reader-sandbox": "apps/update-agent/sbk-edge-ota-reader-sandbox",
    "sbk-edge-connector": "apps/connector/sbk-edge-connector",
}
DEPENDENCIES = ("nlohmann_json", "json_schema_validator", "spdlog", "abseil", "protobuf",
                "googletest", "libzmq", "libsodium", "cppzmq", "lib60870", "sqlite",
                "drogon", "jsoncpp", "trantor", "libmodbus")


def save(path, value):
    Path(path).write_text(json.dumps(value, indent=2) + "\n")


def snapshot(repo, destination):
    files = [repo / name for name in ("CMakeLists.txt", "CMakePresets.json", "dependencies.lock.json")]
    for name in ("apps", "libs", "platform", "schemas", "cmake", "tests", "configs", "packaging", "tools", "web_ui"):
        files += [p for p in (repo / name).rglob("*") if p.is_file() and not p.is_symlink()
                  and "__pycache__" not in p.parts and p.suffix != ".pyc"]
    before = {str(p.relative_to(repo)): file_measure(p) for p in sorted(files)}
    for name in before:
        target = destination / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(repo / name, target)
        if file_measure(target) != before[name]:
            raise ValueError("Source changed while snapshotting: " + name)
    if any(file_measure(repo / name) != expected for name, expected in before.items()):
        raise ValueError("Windows source changed during snapshot; retry with a new output")
    return before


def dependency_cache(lock, cache, fallbacks):
    cache.mkdir(parents=True, exist_ok=True)
    records = {}
    for name in DEPENDENCIES:
        dep = lock["dependencies"][name]
        filename = Path(dep["url"]).name if name == "sqlite" else name + "-" + dep["version"] + ".tar.gz"
        target = cache / filename
        if not target.exists():
            match = None
            for directory in fallbacks:
                for candidate in sorted(directory.glob("*")):
                    if candidate.is_file() and file_measure(candidate)["sha256"] == dep["sha256"]:
                        match = candidate
                        break
                if match: break
            with tempfile.NamedTemporaryFile(prefix=".audit-download-", dir=cache, delete=False) as handle:
                temporary = Path(handle.name)
            try:
                if match:
                    shutil.copyfile(match, temporary)
                else:
                    if not dep["url"].startswith("https://"):
                        raise ValueError("Dependency URL must use HTTPS")
                    request = urllib.request.Request(dep["url"], headers={"User-Agent": "sbk-footprint-audit"})
                    with urllib.request.urlopen(request, timeout=90) as source, temporary.open("wb") as stream:
                        shutil.copyfileobj(source, stream)
                if file_measure(temporary)["sha256"] != dep["sha256"]:
                    raise ValueError("Dependency hash mismatch: " + name)
                temporary.replace(target)
            finally:
                temporary.unlink(missing_ok=True)
        actual = file_measure(target)
        if actual["sha256"] != dep["sha256"]:
            raise ValueError("Cached dependency differs from lock: " + name)
        records[name] = {"filename": filename, "version": dep["version"], **actual}
    return records


def safe_extract(archive, destination):
    with tarfile.open(archive) as stream:
        for member in stream.getmembers():
            path = PurePosixPath(member.name)
            if path.is_absolute() or ".." in path.parts:
                raise ValueError("Unsafe source archive path")
            if member.issym() or member.islnk():
                link = PurePosixPath(member.linkname)
                if link.is_absolute() or ".." in link.parts:
                    raise ValueError("Unsafe source archive link")
        stream.extractall(destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--scratch-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--protoc", type=Path, required=True)
    parser.add_argument("--protoc-sha256", required=True)
    parser.add_argument("--dependency-cache", type=Path, action="append", default=[])
    parser.add_argument("--jobs", type=int, default=2, choices=range(1, 5))
    parser.add_argument("--resume-from", type=Path, help="Reuse this runner's frozen source/build from a previous output")
    args = parser.parse_args()
    if os.geteuid() == 0:
        parser.error("Use an unprivileged Linux build runner")
    repo, sdk = args.repo.resolve(strict=True), args.sdk.resolve(strict=True)
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    previous = args.resume_from.resolve(strict=True) if args.resume_from else None
    work = Path(json.loads((previous / "app-measurements.json").read_text())["work"]).resolve(strict=True) if previous else Path(tempfile.mkdtemp(prefix="sbk-flash-apps-", dir=args.scratch_root))
    work.relative_to(args.scratch_root.resolve(strict=True))
    if not work.name.startswith("sbk-flash-apps-"): raise ValueError("Not an app measurement work directory")
    source = work / "source"
    source.mkdir(exist_ok=bool(previous))
    report = {"schema_version": 1, "result": "running", "work": str(work),
              "production_payload_complete": False, "board_deployed": False,
              "started_utc": datetime.now(timezone.utc).isoformat()}
    save(output / "app-measurements.json", report)
    with (output / "build.log").open("w", buffering=1) as log:
        def run(argv, check=True, **kwargs):
            log.write("\n$ " + " ".join(map(str, argv)) + "\n")
            log.flush()
            return run_checked(list(map(str, argv)), check=check, stdout=log, stderr=subprocess.STDOUT, **kwargs)
        try:
            if previous:
                inputs = json.loads((previous / "source-inputs.json").read_text())
                if any(file_measure(source / name) != value for name, value in inputs.items()):
                    raise ValueError("Frozen source was modified; refusing incremental reuse")
                report["source_reused_from"] = str(previous)
            else:
                inputs = snapshot(repo, source)
            save(output / "source-inputs.json", inputs)
            # Keep the actual CMake source bytes reviewable without archiving caches.
            with tarfile.open(output / "source-snapshot.tar.gz", "w:gz") as archive:
                for name in inputs: archive.add(source / name, arcname=name, recursive=False)
            lock = json.loads((source / "dependencies.lock.json").read_text())
            download_cache = previous / "dependency-cache" if previous else output / "dependency-cache"
            report["dependency_cache"] = str(download_cache)
            deps = dependency_cache(lock, download_cache, [repo / ".cache/dependencies", *args.dependency_cache])
            cache = source / ".cache/dependencies"
            cache.mkdir(parents=True, exist_ok=True)
            for dep in deps.values():
                target = cache / dep["filename"]
                if not target.exists(): shutil.copyfile(download_cache / dep["filename"], target)
                if file_measure(target)["sha256"] != dep["sha256"]: raise ValueError("Mirror archive differs from lock")
            save(output / "dependency-inputs.json", deps)
            if file_measure(args.protoc)["sha256"] != args.protoc_sha256:
                raise ValueError("Host protoc hash mismatch")
            tools = work / "host-tools"; tools.mkdir(exist_ok=True)
            protoc = tools / "protoc"; shutil.copyfile(args.protoc, protoc); protoc.chmod(0o755)
            report["host_protoc"] = file_measure(protoc)
            run([protoc, "--version"])
            sysroot = sdk / "aarch64-buildroot-linux-gnu/sysroot"
            compiler = sdk / "bin/aarch64-buildroot-linux-gnu-gcc"
            readelf = sdk / "bin/aarch64-buildroot-linux-gnu-readelf"
            strip = sdk / "bin/aarch64-buildroot-linux-gnu-strip"
            cmake = sdk / "bin/cmake"
            report["compiler"] = {"path": str(compiler), **file_measure(compiler.resolve())}
            run([compiler, "--version"])
            environment = dict(os.environ, SBK_AUDIT_SDK=str(sdk), SBK_AUDIT_QEMU=shutil.which("qemu-aarch64-static"),
                               PATH=str(sdk / "bin") + os.pathsep + os.environ["PATH"],
                               PKG_CONFIG_SYSROOT_DIR=str(sysroot), PKG_CONFIG_LIBDIR=str(sysroot / "usr/lib/pkgconfig"), PKG_CONFIG_PATH="")
            # Independent source build of the pinned Modbus library, never use a
            # Debian/QEMU lib linked to a different glibc as a board dependency.
            upstream = work / "modbus-source"; upstream.mkdir(exist_ok=True)
            if not any(upstream.iterdir()): safe_extract(cache / deps["libmodbus"]["filename"], upstream)
            modbus = next(upstream.iterdir())
            prefix = work / "modbus"; prefix.mkdir(exist_ok=True)
            modbus_env = dict(environment, CC=str(compiler), AR=str(sdk / "bin/aarch64-buildroot-linux-gnu-ar"),
                              RANLIB=str(sdk / "bin/aarch64-buildroot-linux-gnu-ranlib"), CFLAGS="-O3 -DNDEBUG -fPIC --sysroot=" + str(sysroot))
            run(["sh", "./autogen.sh"], cwd=modbus, env=modbus_env)
            run(["sh", "./configure", "--host=aarch64-linux-gnu", "--build=x86_64-pc-linux-gnu",
                 "--prefix=/usr", "--libdir=/usr/lib/aarch64-linux-gnu", "--disable-static"], cwd=modbus, env=modbus_env)
            run(["make", "-j" + str(args.jobs)], cwd=modbus, env=modbus_env)
            run(["make", "DESTDIR=" + str(prefix), "install"], cwd=modbus, env=modbus_env)
            build = work / "build"
            sqlite = work / "sqlite"; sqlite.mkdir(exist_ok=True)
            if not any(sqlite.iterdir()):
                with zipfile.ZipFile(cache / deps["sqlite"]["filename"]) as archive:
                    if any(PurePosixPath(n).is_absolute() or ".." in PurePosixPath(n).parts for n in archive.namelist()):
                        raise ValueError("Unsafe SQLite source zip")
                    archive.extractall(sqlite)
            sqlite_source = next(sqlite.iterdir())
            arguments = [cmake, "-S", source, "-B", build, "-G", "Ninja",
                         "-DCMAKE_TOOLCHAIN_FILE=" + str(source / "tools/boards/sbk-edge-horus/sbk-edge-horus-audit.cmake"),
                         "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_SKIP_RPATH=ON", "-DBUILD_TESTING=ON",
                         "-DSBK_EDGE_BUILD_VARIANT=development", "-DSBK_EDGE_ENABLE_QEMU_ARM64=ON",
                         "-DSBK_EDGE_ENABLE_RTU_LAB=ON", "-DSBK_EDGE_ENABLE_TCP_LAB=ON",
                         "-DSBK_EDGE_ENABLE_IEC104_LAB=ON", "-DSBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=ON",
                         "-DSBK_EDGE_ENABLE_MANAGER_WEB=ON", "-DSBK_EDGE_ENABLE_MANAGER_OBSERVABILITY=ON",
                         "-DSBK_EDGE_SQLITE_AMALGAMATION_DIR=" + str(sqlite_source),
                         "-DUUID_INCLUDE_DIRS=" + str(sysroot / "usr/include/uuid"),
                         "-DUUID_LIBRARIES=" + str(sysroot / "usr/lib/libuuid.so"),
                         "-DSBK_EDGE_RTU_LAB_DEPENDENCY_ROOT=" + str(prefix),
                         "-DSBK_EDGE_HOST_PROTOC=" + str(protoc), "-DSBK_EDGE_HOST_PROTOC_SHA256=" + args.protoc_sha256]
            report["configure_command"] = list(map(str, arguments))
            run(arguments, env=environment)
            status = run([cmake, "--build", build, "--target", *TARGETS, "--parallel", str(args.jobs), "--", "-k", "0"],
                         check=False, env=environment).returncode
            report["build_exit"] = status
            stage = work / ("payload-" + output.name); (stage / "usr/bin").mkdir(parents=True)
            binaries, missing = {}, []
            for name, relative in TARGETS.items():
                original = build / relative
                if not original.is_file():
                    missing.append(name); continue
                destination = stage / "usr/bin" / name
                shutil.copyfile(original, destination); destination.chmod(0o755)
                run([strip, "--strip-unneeded", destination])
                dynamic = subprocess.check_output([readelf, "-W", "-d", destination], text=True)
                (output / (name + ".dynamic.txt")).write_text(dynamic)
                binaries[name] = {"unstripped": file_measure(original), "stripped": file_measure(destination), "path": "/usr/bin/" + name}
            # Include only runtime Modbus .so files; headers/static archives stay out.
            library = prefix / "usr/lib/aarch64-linux-gnu"
            (stage / "usr/lib").mkdir()
            for file in library.glob("libmodbus.so*"):
                target = stage / "usr/lib" / file.name
                if file.is_symlink(): target.symlink_to(os.readlink(file))
                else:
                    shutil.copyfile(file, target); run([strip, "--strip-unneeded", target])
            # These are actual scripts used by the current development composition.
            for name in ("sbk-edge-supervisor.py", "sbk-edge-provision.py"):
                target = stage / "usr/libexec/sbk-edge" / name; target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source / "packaging/service" / name, target); target.chmod(0o755)
            report.update(result="measured" if not missing else "partial", binaries=binaries, missing_targets=missing,
                          payload_root=str(stage), exclusions=["production bootstrap is gated in canonical CMake",
                          "current binaries are development/lab compositions", "production net/update/connector/MQTT/full Web integration is incomplete",
                          "supervisor Python3 runtime is not in the current board rootfs; closure must flag it",
                          "QEMU opt-in flag is used for existing cross-build guards; SDK/sysroot are board Buildroot, not Ubuntu/QEMU packages"])
            with tarfile.open(output / "payload.tar.gz", "w:gz") as archive:
                for file in sorted(stage.rglob("*")): archive.add(file, arcname=file.relative_to(stage).as_posix(), recursive=False)
            shutil.copyfile(build / "CMakeCache.txt", output / "CMakeCache.txt")
            shutil.copyfile(build / "compile_commands.json", output / "compile_commands.json")
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            report.update(result="failed", error=str(error))
            print("App measurement failure: " + str(error), flush=True)
        finally:
            report["finished_utc"] = datetime.now(timezone.utc).isoformat()
            save(output / "app-measurements.json", report)
    print(json.dumps({key: report.get(key) for key in ("result", "work", "missing_targets", "error")}), flush=True)
    return 1 if report["result"] == "failed" else 0


if __name__ == "__main__":
    raise SystemExit(main())
