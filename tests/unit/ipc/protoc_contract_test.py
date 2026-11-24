"""Verify build-time rejection of a mismatched generator without rebuilding it."""
import hashlib
from pathlib import Path
import subprocess
import sys

cmake, source, tool, release = sys.argv[1:]
digest = hashlib.sha256(Path(tool).read_bytes()).hexdigest()
script = str(Path(source) / "libs/ipc/check-protoc.cmake")
for expected_version, expected_hash, marker in [
    (release, digest, None),
    ("0.0-invalid", digest, "SBK_EDGE_PROTOC_VERSION_MISMATCH"),
    (release, "0" * 64, "SBK_EDGE_HOST_PROTOC_HASH_MISMATCH"),
]:
    result = subprocess.run([cmake, "-DPROTOC=" + tool, "-DEXPECTED_VERSION=" + expected_version,
                             "-DEXPECTED_SHA256=" + expected_hash, "-P", script],
                            capture_output=True, text=True, timeout=15)
    if marker:
        assert result.returncode != 0 and marker in result.stderr, marker
    else:
        assert result.returncode == 0, "locked generator rejected"
print("Generator exact version/hash gates: 3/3")
