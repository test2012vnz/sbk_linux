"""Freeze the whole v1 descriptor so untested tag/type/enum changes cannot slip in."""
import hashlib
from pathlib import Path
import sys

descriptor, baseline = map(Path, sys.argv[1:])
expected = baseline.read_text(encoding="ascii").strip()
assert len(expected) == 64 and set(expected) <= set("0123456789abcdef")
actual = hashlib.sha256(descriptor.read_bytes()).hexdigest()
assert actual == expected, "IPC v1 descriptor changed: review wire compatibility before updating the baseline"
print("Whole v1 descriptor matches frozen schema baseline")
