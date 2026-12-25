"""Create a private startup account file. Passwords are read from the terminal."""
import argparse
import getpass
import hashlib
import json
import os
from pathlib import Path
import secrets
import stat


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--account", action="append", required=True, metavar="ID:ROLE")
    args = parser.parse_args()
    if len(args.account) > 16:
        parser.error("At most 16 accounts")
    parent = args.output.parent.resolve(strict=True)
    info = parent.stat()
    if info.st_uid != os.geteuid() or stat.S_IMODE(info.st_mode) != 0o700:
        parser.error("Output parent must be owned by this user with mode 0700")
    users = []
    for specification in args.account:
        identity, separator, role = specification.partition(":")
        if not separator or not identity or len(identity) > 64 or any(c not in "abcdefghijklmnopqrstuvwxyz0123456789_-" for c in identity):
            parser.error("Invalid account ID")
        if role not in ("viewer", "operator", "admin", "restricted") or identity in [u["id"] for u in users]:
            parser.error("Invalid role or duplicate ID")
        password = getpass.getpass(f"Password for {identity}: ")
        if not 12 <= len(password.encode()) <= 128 or password != getpass.getpass("Confirm password: "):
            parser.error("Passwords must match and contain 12..128 UTF-8 bytes")
        salt = secrets.token_bytes(16)
        digest = hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 600000)
        users.append({"id": identity, "role": role, "disabled": False,
                      "salt_hex": salt.hex(), "password_hash_hex": digest.hex()})
        del password
    descriptor = os.open(parent / args.output.name, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
    with os.fdopen(descriptor, "w") as output:
        json.dump({"schema_version": 1, "users": users}, output)
        output.flush()
        os.fsync(output.fileno())
    print("Created private Web account file")


if __name__ == "__main__":
    main()
