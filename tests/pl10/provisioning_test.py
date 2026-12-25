"""Private provisioning output, hash parameters and refusal to overwrite."""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import secrets
import sys
import tempfile
from unittest.mock import patch

source = Path(sys.argv[1])
spec = importlib.util.spec_from_file_location("provision", source / "tools/provision-web-users.py")
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
with tempfile.TemporaryDirectory(prefix="pl10-provision-") as temporary:
    root = Path(temporary)
    root.chmod(0o700)
    output = root / "users.json"
    password = secrets.token_urlsafe(24)
    arguments = ["provision", "--output", str(output), "--account", "reader:viewer"]
    with patch.object(sys, "argv", arguments), patch.object(module.getpass, "getpass", return_value=password):
        captured = io.StringIO()
        with contextlib.redirect_stdout(captured):
            module.main()
        assert password not in captured.getvalue()
        data = json.loads(output.read_text())
        account = data["users"][0]
        expected = hashlib.pbkdf2_hmac("sha256", password.encode(), bytes.fromhex(account["salt_hex"]), 600000)
        assert expected.hex() == account["password_hash_hex"]
        assert output.stat().st_mode & 0o777 == 0o600
        assert account["role"] == "viewer" and not account["disabled"]
        before = output.read_bytes()
        try:
            module.main()
            raise AssertionError("Existing account file overwritten")
        except FileExistsError:
            pass
        assert output.read_bytes() == before
        root.chmod(0o755)
        with contextlib.redirect_stderr(io.StringIO()):
            try:
                module.main()
                raise AssertionError("Unsafe output parent accepted")
            except SystemExit as error:
                assert error.code == 2
        root.chmod(0o700)
print("PASS provisioning private mode, KDF, no secret output, no overwrite and unsafe parent rejection")
