#!/usr/bin/env bash
# Native x86_64 lab dependency; output stays in the explicitly supplied workspace.
set -euo pipefail
if [[ $# != 1 || "$1" != /* || "$(uname -m)" != x86_64 ]]; then
    printf 'usage: bash %s NEW_ABSOLUTE_WORK_DIRECTORY (Linux x86_64)\n' "$0" >&2
    exit 2
fi
repository=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
work=$(realpath -m "$1")
if [[ -e "$work/root" || -e "$work/libmodbus-3.1.10" ]]; then
    printf 'Use a new dependency work directory.\n' >&2
    exit 2
fi
mkdir -p "$work"
python3 - "$repository" "$work" <<'PY'
import hashlib
import io
import json
from pathlib import Path
import sys
import tarfile
import urllib.request

repository, work = map(Path, sys.argv[1:])
dependency = json.loads((repository / 'dependencies.lock.json').read_text())['dependencies']['libmodbus']
if dependency['version'] != '3.1.10':
    raise RuntimeError('unsupported libmodbus lab version')
cache = repository / '.cache/dependencies/libmodbus-v3.1.10.tar.gz'
if cache.is_file():
    data = cache.read_bytes()
else:
    with urllib.request.urlopen(dependency['url'], timeout=30) as response:
        data = response.read(16 * 1024 * 1024 + 1)
if len(data) > 16 * 1024 * 1024 or hashlib.sha256(data).hexdigest() != dependency['sha256']:
    raise RuntimeError('libmodbus archive hash/size mismatch')
(work / 'libmodbus.tar.gz').write_bytes(data)
with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as archive:
    if any(member.name != 'libmodbus-3.1.10' and not member.name.startswith('libmodbus-3.1.10/') for member in archive.getmembers()):
        raise RuntimeError('libmodbus archive layout mismatch')
    archive.extractall(work, filter='data')
PY
cd "$work/libmodbus-3.1.10"
./autogen.sh
./configure --prefix=/usr --libdir=/usr/lib/x86_64-linux-gnu --disable-static --enable-shared
make -j2
make DESTDIR="$work/root" install
test -f "$work/root/usr/lib/x86_64-linux-gnu/libmodbus.so"
