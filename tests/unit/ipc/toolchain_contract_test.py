"""Probe compiler bootstrap without fetching/building application dependencies."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

repo, cmake = Path(sys.argv[1]), sys.argv[2]
presets = json.loads((repo / "CMakePresets.json").read_text())
tsan = next(p for p in presets["configurePresets"] if p["name"] == "linux-tsan")["cacheVariables"]
cxx = tsan["CMAKE_CXX_COMPILER"]
cc = tsan.get("CMAKE_C_COMPILER")
assert cc, "TSan preset must select both compilers before any dependency is loaded"
gcc = shutil.which("gcc")
if not shutil.which(cc) or not shutil.which(cxx) or not gcc:
    print("SKIP: compiler-policy probes require the optional Clang 19 TSan toolchain and GCC")
    sys.exit(77)

with tempfile.TemporaryDirectory(prefix="sbk-toolchain-") as temp:
    root = Path(temp)
    source = root / "source"
    source.mkdir()
    (source / "CMakeLists.txt").write_text(
        'cmake_minimum_required(VERSION 3.25)\nproject(compiler_probe LANGUAGES CXX)\n'
        'set(SBK_EDGE_ENABLE_THREAD_SANITIZER ON)\n'
        f'include("{(repo / "cmake/CompilerPolicy.cmake").as_posix()}")\n'
        'file(WRITE "${CMAKE_BINARY_DIR}/pair.txt" '
        '"${CMAKE_C_COMPILER_ID};${CMAKE_C_COMPILER_VERSION};${CMAKE_CXX_COMPILER_ID};${CMAKE_CXX_COMPILER_VERSION}")\n'
    )
    for name, compiler_c, succeeds in (("preset", cc, True), ("inferred", None, True), ("mixed", gcc, False), ("mixed-env", None, False)):
        build = root / name
        args = [cmake, "-S", str(source), "-B", str(build), "-G", "Ninja", f"-DCMAKE_CXX_COMPILER={cxx}"]
        if compiler_c:
            args.append(f"-DCMAKE_C_COMPILER={compiler_c}")
        env = os.environ.copy()
        env.pop("CC", None)
        env.pop("CXX", None)
        if name == "mixed-env":
            env["CC"] = gcc
        result = subprocess.run(args, capture_output=True, text=True, timeout=30, env=env)
        log = result.stdout + result.stderr
        if succeeds:
            assert result.returncode == 0, (name, log)
            c_id, c_ver, cxx_id, cxx_ver = (build / "pair.txt").read_text().split(";")
            assert c_id == cxx_id == "Clang", (name, c_id, cxx_id)
            assert c_ver.split(".")[0] == cxx_ver.split(".")[0], (name, c_ver, cxx_ver)
        else:
            assert result.returncode != 0 and "SBK_EDGE_TSAN_COMPILER_PAIR" in log, log
            assert not (build / "pair.txt").exists()
        print(f"{name}: passed")
