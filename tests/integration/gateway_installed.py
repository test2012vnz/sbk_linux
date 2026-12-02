"""Opt-in native signed MODEL assessment in the actual updater. No boot/install proof."""
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import shutil
import subprocess
import time
import uuid
import weakref


def sha(path):
    value = hashlib.sha256()
    with Path(path).open("rb") as stream:
        while chunk := stream.read(128 * 1024):
            value.update(chunk)
    return value.hexdigest()


class InstalledFixture:
    def __init__(self, info, binary, commands, tools):
        self.report = {}
        self.reference = None
        self.root = info["root"] / "installed-assessment"
        self.root.mkdir(mode=0o750); os.chown(self.root, 0, 21001)
        self.private = self.root / "lab-signing-private"; self.private.mkdir(mode=0o700)
        self.vault = self.root / "updater"; self.vault.mkdir(mode=0o700); os.chown(self.vault, 21005, 21005)
        self.uid = info["catalog_credentials"]
        self.credentials = info["credential_module"]
        repo = Path(__file__).resolve().parents[2]
        reader = json.loads(Path(tools["reader_json"]).read_text())
        tool = json.loads(Path(reader["tool_json"]).read_text())
        lock = json.loads((repo / "dependencies.lock.json").read_text())["dependencies"]["rauc"]
        assert reader["source"] == tool["source"] == lock
        assert sha(reader["reader"]) == reader["reader_sha256"] and sha(tool["tool"]) == tool["tool_sha256"]
        # Build caches are Root-private. Provision a separate readonly deployment
        # of the pinned reader/runtime libraries for the unprivileged updater.
        public_tools = self.root / "verifier-tools"; public_tools.mkdir(mode=0o750); os.chown(public_tools, 0, 21001)
        public_reader = public_tools / "reader"; shutil.copyfile(reader["reader"], public_reader); public_reader.chmod(0o755)
        assert sha(public_reader) == reader["reader_sha256"]
        library_source = Path(reader["environment"]["LD_LIBRARY_PATH"])
        assert library_source.is_absolute() and ":" not in str(library_source)
        public_libraries = public_tools / "lib"; public_libraries.mkdir(mode=0o750); os.chown(public_libraries, 0, 21001)
        copied_libraries = 0
        for library in library_source.iterdir():
            if library.name.startswith("lib") and ".so" in library.name and library.is_file():
                stamp = library.stat(); assert stamp.st_uid == 0 and not (stamp.st_mode & 0o22)
                deployed = public_libraries / library.name; shutil.copyfile(library, deployed); deployed.chmod(0o644)
                assert sha(deployed) == sha(library)
                copied_libraries += 1
        assert copied_libraries > 0
        environment = {**os.environ, **tool["environment"], "LC_ALL": "C"}
        self.helper = tools["stage_helper"]
        self.ordinal = 0

        def run(argv, credentials=False):
            self.ordinal += 1
            # Fresh bounded command logs; never print private key material.
            with (self.private / f"command-{self.ordinal}.stdout").open("xb") as stdout, (self.private / f"command-{self.ordinal}.stderr").open("xb") as stderr:
                result = subprocess.run(list(map(str, argv)), stdout=stdout, stderr=stderr, env=environment, timeout=35,
                    preexec_fn=(lambda: self.credentials.enter_credentials(self.uid)) if credentials else None)
            detail = (self.private / f"command-{self.ordinal}.stdout").read_bytes()[:16].decode(errors="replace").strip() if credentials else "root LAB command"
            assert result.returncode == 0, ("installed fixture command", self.ordinal, result.returncode, detail)

        self.run = run
        run(["openssl", "req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
             "-keyout", self.private / "ca.key", "-out", self.private / "ca.pem", "-subj", "/CN=sbk-LAB-installed-main",
             "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign"])
        run(["openssl", "req", "-new", "-newkey", "rsa:2048", "-nodes", "-keyout", self.private / "signer.key",
             "-out", self.private / "signer.csr", "-subj", "/CN=sbk-LAB-model-release"])
        (self.private / "signer.ext").write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n")
        run(["openssl", "x509", "-req", "-in", self.private / "signer.csr", "-CA", self.private / "ca.pem", "-CAkey", self.private / "ca.key",
             "-CAcreateserial", "-days", "1", "-extfile", self.private / "signer.ext", "-out", self.private / "signer.pem"])
        keyring = self.vault / "public-ca.pem"; shutil.copyfile(self.private / "ca.pem", keyring)
        keyring.chmod(0o600); os.chown(keyring, self.uid["uid"], self.uid["gid"])
        (self.private / "system.conf").write_text("[system]\ncompatible=sbk.edge.native.signed-model\nbootloader=noop\nbundle-formats=verity\n"
            "[keyring]\npath=" + str(self.private / "ca.pem") + "\ncheck-purpose=codesign\nuse-bundle-signing-time=false\n")
        executables = {name: Path(commands[name][0]).resolve() for name in ("manager", "runtime", "connector")}
        executables["update-agent"] = Path(binary).resolve()
        self.build = Path(os.path.commonpath([str(path.parent) for path in executables.values()]))
        assert str(self.build).startswith("/var/tmp/") and self.build.stat().st_uid == 0
        fallback = self.root / "fallback-files"; fallback.mkdir(mode=0o750); os.chown(fallback, 0, 21001)
        fallback_files = {}
        for name, source in executables.items():
            fallback_files[name] = fallback / name; shutil.copyfile(source, fallback_files[name]); fallback_files[name].chmod(0o644)
        self.products, self.artifacts, self.stages = {}, {}, {}
        for ordinal, role in enumerate(("candidate", "current", "fallback"), 1):
            product = json.loads((repo / "tests/fixtures/update/release-storage-v1.json").read_text())
            product["release_id"] = "sbk-edge-linux.c4d5-" + role; product["build_id"] = "c4d5-signed-model-not-rootfs"
            product["allowed_sources"] = ["sbk-edge-linux.c4d5-current"]
            product["recovery"]["allowed_fallbacks"] = ["sbk-edge-linux.c4d5-fallback"]
            product["platform"]["compatible"] = "sbk.edge.native.signed-model"
            product["platform"]["abi"] = {"x86_64": "x86_64-linux-gnu", "aarch64": "aarch64-linux-gnu"}[platform.machine()]
            product["platform"]["libc"] = "glibc-" + platform.libc_ver()[1]
            for component in product["components"]:
                component["sha256"] = sha(executables[component["id"]])
            content = self.private / (role + "-content"); content.mkdir(mode=0o700)
            manifest = content / "sbk-release.json"; manifest.write_text(json.dumps(product, indent=2) + "\n")
            (content / "rootfs.img").write_bytes(b"MODEL-NOT-BOOTABLE\n" + random.Random(104).randbytes(64 * 1024))
            (content / "manifest.raucm").write_text("[update]\ncompatible=sbk.edge.native.signed-model\nversion=0.2.0\n[bundle]\nformat=verity\n"
                "[image.rootfs]\nfilename=rootfs.img\n[meta.sbk-edge]\nrelease-manifest-sha256=" + sha(manifest) + "\n")
            bundle = self.vault / (role + ".raucb")
            run([tool["tool"], "--conf=" + str(self.private / "system.conf"), "bundle", "--cert=" + str(self.private / "signer.pem"),
                 "--key=" + str(self.private / "signer.key"), "--mksquashfs-args=-processors 2", content, bundle])
            bundle.chmod(0o600); os.chown(bundle, self.uid["uid"], self.uid["gid"])
            identity = {"job": f"{ordinal:032x}", "sha256": sha(bundle), "bytes": str(bundle.stat().st_size)}
            stage = self.vault / (role + "-stage"); stage.mkdir(mode=0o700); os.chown(stage, self.uid["uid"], self.uid["gid"])
            run([self.helper, stage, bundle, identity["job"], identity["sha256"], identity["bytes"]], credentials=True)
            self.products[role], self.artifacts[role], self.stages[role] = product, identity, stage
        records = {}
        for role, tree, files in [("current", self.build, executables), ("fallback", fallback, fallback_files)]:
            record = json.loads((repo / "tests/fixtures/update/installed-reference-v1.json").read_text())
            record.update({"release_id": self.products[role]["release_id"], "manifest_sha256": self._manifest_digest(role),
                "bundle_sha256": self.artifacts[role]["sha256"], "role": role, "slot": "model-" + role,
                "components": [{"id": name, "path": str(path.relative_to(tree))} for name, path in files.items()]})
            record_path = tree / ("sbk-c4d5-" + uuid.uuid4().hex + ".json")
            with record_path.open("x") as output: json.dump(record, output)
            record_path.chmod(0o644)
            if role == "current":
                self.reference = record_path
                self.cleanup_reference = weakref.finalize(self, record_path.unlink, missing_ok=True)
            records[role] = {"root": str(tree), "path": record_path.name}
        deployment = json.loads((repo / "tests/fixtures/update/platform-deployment-v1.json").read_text())
        deployment["platform"] = self.products["current"]["platform"]
        (self.root / "platform.json").write_text(json.dumps(deployment)); (self.root / "platform.json").chmod(0o644)
        trust = json.loads((repo / "tests/fixtures/update/installed-trust-v1.json").read_text())
        pin = lambda path: {"path": str(path), "sha256": sha(path)}
        trust["verifier"] = {"reader": pin(public_reader), "sandbox": pin(tools["sandbox"]), "unsquashfs": pin(Path(shutil.which("unsquashfs")).resolve()),
            "keyring": pin(keyring), "library_directory": str(public_libraries)}
        trust["platform"] = {"root": str(self.root), "path": "platform.json"}; trust["candidate_stage"] = str(self.stages["candidate"])
        for role in ("current", "fallback"):
            trust[role] = {"stage_root": str(self.stages[role]), "artifact": self.artifacts[role], "files": records[role]}
        self.bootstrap = self.root / "trust.json"; self.bootstrap.write_text(json.dumps(trust)); self.bootstrap.chmod(0o640); os.chown(self.bootstrap, 0, 21001)
        self.command = "installed-catalog " + " ".join(self.artifacts["candidate"][key] for key in ("job", "sha256", "bytes"))

    def _manifest_digest(self, role):
        return sha(self.private / (role + "-content") / "sbk-release.json")

    def observe_busy(self, client):
        result = client.send(self.command, event="update_installed_catalog")
        assert not result["ready"] and result["error"] == 11, result
        self.report["busy_before_confirm"] = True

    def observe_confirmed(self, client):
        def request(command): return client.send(command, event="update_installed_catalog", timeout=35)
        began = time.monotonic()
        actual = request(self.command)
        if not actual["ready"]:
            value = json.loads(self.publication.read_text()); now = int(time.monotonic() * 1000)
            def age(proof): return now - proof["sampled_ms"] if isinstance(proof, dict) and "sampled_ms" in proof else None
            diagnostic = {"response": actual, "elapsed_seconds": time.monotonic() - began,
                "publisher_age_ms": age(value.get("process_evidence")), "sample_age_ms": age(value),
                "services": {name: {"pid": service.get("pid"), "ready": service.get("ready"), "paused": service.get("paused"),
                    "process_age_ms": age(service.get("process_evidence")), "health": service.get("health", {}).get("state")}
                    for name, service in value["services"].items()}}
            client.send(value)
            ordinary = client.send("storage-catalog", event="update_source_catalog")
            diagnostic["ordinary_source_after_failure"] = {key: ordinary[key] for key in ("ready", "error")}
            print("OTA_INSTALLED_FAILURE " + json.dumps(diagnostic), flush=True)
        assert actual["ready"] and actual["current_process_files_verified"] and actual["startup_receipt_producer_verified"], actual
        assert actual["storage_decision"] == 1 and actual["startup_requirements"] == 7 and all(actual["basics"].values()), actual
        assert actual["target_decision"] == "unknown" and not any(actual[key] for key in ("catalog_complete", "persisted_startup_verified", "install_authority")), actual
        assert actual["bootstrap_sha256"] == sha(self.bootstrap), actual
        self.report["assessment"] = actual
        malformed = request(self.command + " verified=true"); assert not malformed["ready"] and malformed["error"] == 1, malformed
        wrong = dict(self.artifacts["candidate"]); wrong["sha256"] = "f" * 64
        rejected = request("installed-catalog " + " ".join(wrong[key] for key in ("job", "sha256", "bytes")))
        assert not rejected["ready"] and rejected["error"] == 3, rejected
        self.report["malformed_and_wrong_candidate_blocked"] = True
        original = self.reference.read_bytes()
        copied_image = self.build / ("sbk-c4d5-image-" + uuid.uuid4().hex)
        try:
            reference = json.loads(original)
            component = next(item for item in reference["components"] if item["id"] == "update-agent")
            shutil.copyfile(self.build / component["path"], copied_image); copied_image.chmod(0o644)
            component["path"] = copied_image.name
            self.reference.write_text(json.dumps(reference))
            rejected = request(self.command)
            assert not rejected["ready"] and rejected["error"] == 7, rejected
            self.report["same_bytes_wrong_running_inode_blocked"] = True
        finally:
            self.reference.write_bytes(original); copied_image.unlink(missing_ok=True)
        recovered = request(self.command); assert recovered["ready"] and recovered["current_process_files_verified"], recovered
        self.report["fresh_assessment_after_restore"] = True
        # Identical bytes still replace the Root inode: no query may silently repin it.
        replacement = self.bootstrap.with_name("new-trust.json"); shutil.copyfile(self.bootstrap, replacement)
        replacement.chmod(0o640); os.chown(replacement, 0, 21001); replacement.replace(self.bootstrap)
        rejected = request(self.command); assert not rejected["ready"] and rejected["error"] == 2, rejected
        self.report["bootstrap_replace_blocked"] = True

    def close(self):
        if self.reference is not None:
            self.cleanup_reference()
