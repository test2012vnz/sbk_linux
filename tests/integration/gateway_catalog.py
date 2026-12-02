"""Bounded black-box catalog client shared by native and QEMU; metadata only."""
import json
import hashlib
import os
from pathlib import Path
import select
import subprocess
import sys
import time


def prepare_catalog(info, manager):
    keys = info["paths"]["manager-keys"]
    if not (keys / "catalog.secret").exists():
        subprocess.run([info["manager"], "catalog-key", str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)
    manager["catalog_ipc"] = True
    info["catalog_service"] = True


def prepare_archive_catalog(info, manager):
    keys = info["paths"]["manager-keys"]
    if not (keys / "connector-catalog.secret").exists():
        subprocess.run([info["manager"], "archive-key", str(keys)], check=True, timeout=5, stdout=subprocess.DEVNULL)
    connector = json.loads(info["connector_settings"].read_text())
    connector["archive_catalog"] = {"hardware": str(info["root"] / "fixtures/lab-2eth.hardware.json")}
    info["connector_settings"].write_text(json.dumps(connector))
    manager["archive_catalog"] = {"connector_config": str(info["connector_settings"])}
    info["archive_catalog_service"] = True


class CatalogClient:
    def __init__(self, binary, endpoint, keys, hardware, credentials=None, credential_module=None, require_archive=False, require_time_policy=False, shared_client=None):
        self.require_archive = require_archive
        self.require_time_policy = require_time_policy
        self.args = [str(binary), "--development-catalog-archive" if require_archive else "--development-catalog", str(endpoint), str(keys), str(hardware)]
        if require_time_policy:
            self.args.append("--require-time-policy")
        self.credentials, self.credential_module = credentials, credential_module
        self.child = None
        self.buffer = bytearray()
        self.sent = 0
        self.shared_client = shared_client

    def start(self):
        if self.shared_client is not None:
            assert self.require_archive and self.require_time_policy and self.shared_client.ready["storage_catalog_enabled"]
            self.child = self.shared_client.child
            return self.shared_client.ready
        assert self.child is None
        self.child = subprocess.Popen(self.args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
            preexec_fn=(lambda: self.credential_module.enter_credentials(self.credentials)) if self.credentials else None)
        ready = self.event("catalog_ready")
        assert ready["config_owners_only"] == (not self.require_archive and not self.require_time_policy) and not ready["install_authority"]
        assert ready["requires_archive"] == self.require_archive and not ready["catalog_complete"]
        assert ready["requires_time_policy"] == self.require_time_policy
        if self.credentials:
            status = Path(f"/proc/{self.child.pid}/status").read_text()
            uid = self.credentials["uid"]
            assert f"Uid:\t{uid}\t{uid}\t{uid}\t{uid}" in status, status
            assert "CapEff:\t0000000000000000" in status and "NoNewPrivs:\t1" in status
        return ready

    def event(self, expected, timeout=3):
        deadline = time.monotonic() + timeout
        while True:
            if b"\n" in self.buffer:
                line, _, remaining = self.buffer.partition(b"\n"); self.buffer[:] = remaining
                item = json.loads(line); assert item["event"] == expected, item; return item
            assert time.monotonic() < deadline, (expected, self.child.poll())
            if select.select([self.child.stdout], [], [], 0.05)[0]:
                chunk = os.read(self.child.stdout.fileno(), 4096)
                if not chunk:
                    self.child.wait(timeout=2)
                    raise EOFError((expected, self.child.returncode, self.child.stderr.read()))
                self.buffer.extend(chunk); assert len(self.buffer) <= 32768

    def capture(self):
        self.sent += 1
        if self.shared_client is not None:
            result = self.shared_client.send("manager-catalog", event="update_manager_catalog")
            expected_sequence = self.shared_client.sent
        else:
            self.child.stdin.write(b"capture\n"); self.child.stdin.flush()
            result = self.event("catalog_result")
            expected_sequence = self.sent
        assert result["input_sequence"] == expected_sequence and result["config_owners_only"] == (not self.require_archive and not self.require_time_policy) and not result["install_authority"]
        assert result["requires_archive"] == self.require_archive and not result["catalog_complete"]
        assert result["requires_time_policy"] == self.require_time_policy
        if result["ready"]:
            assert result["failure"] == "none" and len(result["owners"]) == 2
            assert [item["owner"] for item in result["owners"]] == ["primary", "polling"]
            assert result["captured_ns"] < result["valid_until_ns"]
            assert all(0 <= item["sampled_ns"] <= result["captured_ns"] and item["sequence"] > 0 for item in result["owners"])
            if self.require_time_policy:
                policy = result["time_policy"]
                assert policy["owner"] == "time_policy" and policy["version"]["binding"] == "time-policy-v1"
                assert policy["sequence"] > 0 and 0 <= policy["sampled_ns"] <= result["captured_ns"]
                assert result["valid_until_ns"] <= policy["sampled_ns"] + 500_000_000
                assert policy["hardware_sha256"] == result["owners"][0]["hardware_sha256"]
                assert policy["documents"] == [{"name": "time.json", "schema_id": "sbk.config.time", "schema_version": "1"}]
                assert policy["generation_metadata_format"] == 2 and policy["store_metadata_format"] in (2, 3)
            if self.require_archive:
                archive = result["archive"]
                assert archive["sampled_ns"] <= result["captured_ns"] < result["valid_until_ns"] <= archive["valid_until_ns"]
                assert archive["sequence"] > 0 and len(archive["branch"]) == 32 and int(archive["branch"], 16)
                assert archive["hardware_sha256"] == result["owners"][0]["hardware_sha256"] and archive["lineage_format"] == 1
        else:
            assert result["failure"] != "none" and "owners" not in result and "archive" not in result and "time_policy" not in result
        return result

    def healthy(self, gateway=None, timeout=8):
        deadline = time.monotonic() + timeout
        while True:
            result = self.capture()
            if result["ready"] and result["valid_until_ns"] > time.clock_gettime_ns(time.CLOCK_MONOTONIC) + 1_000_000:
                return result
            assert time.monotonic() < deadline, result
            if gateway:
                gateway.drain(0.1)
            else:
                time.sleep(0.1)

    def stop(self):
        if self.shared_client is not None:
            return
        if self.child is None:
            return
        if self.child.poll() is None:
            try:
                self.child.stdin.write(b"quit\n"); self.child.stdin.flush(); self.child.wait(timeout=3)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                self.child.kill(); self.child.wait(timeout=3)
        for stream in (self.child.stdin, self.child.stdout, self.child.stderr):
            stream.close()


def persistent_owners(result):
    return {item["owner"]: {key: item[key] for key in ("version", "hardware_sha256", "content_sha256", "generation_metadata_format", "store_metadata_format", "documents")}
            for item in result["owners"]}


def persistent_time_policy(result):
    policy = result["time_policy"]
    return {key: policy[key] for key in ("version", "hardware_sha256", "content_sha256", "generation_metadata_format", "store_metadata_format", "documents")}


def verify_time_policy(gateway, info, result):
    """Root test oracle only; updater itself receives metadata through IPC."""
    status = gateway.command("manager", "time-policy-status", "time_policy_status")
    assert status["managed"] and status["phase"] == "ready" and status["applied"] == status["persisted"], status
    active = status["applied"]
    expected = {"store": active["store_id"], "binding": active["binding_id"], "epoch": active["config_epoch"],
                "revision": active["revision"], "generation": active["generation_id"]}
    policy = result["time_policy"]
    assert policy["version"] == expected and policy["producer"] == status["instance"]
    directory = info["time_policy_store"] / "generations" / active["generation_id"]
    manifest = json.loads((directory / "manifest.json").read_text())
    store = json.loads((info["time_policy_store"] / "store.json").read_text())
    assert manifest["format"] == "sbk.config.generation" and policy["generation_metadata_format"] == manifest["format_version"] == 2
    assert store["format"] == "sbk.config.store" and policy["store_metadata_format"] == store["format_version"]
    assert manifest["store_id"] == active["store_id"] and manifest["config_epoch"] == active["config_epoch"]
    assert int(manifest["revision"]) == active["revision"] and manifest["generation_id"] == active["generation_id"]
    assert policy["content_sha256"] == manifest["content_digest"] and policy["hardware_sha256"] == manifest["hardware_profile_digest"]
    assert len(manifest["files"]) == 1
    document = manifest["files"][0]
    assert policy["documents"] == [{key: document[key] for key in ("name", "schema_id", "schema_version")}]
    assert document["name"] == "time.json" and document["schema_id"] == "sbk.config.time" and document["schema_version"] == "1"
    raw = (directory / "time.json").read_bytes()
    assert len(raw) == document["bytes"] and hashlib.sha256(raw).hexdigest() == document["sha256"] == status["active_sha256"]
    return persistent_time_policy(result)


def verify_permissions(info):
    """Open only, under actual service UIDs; do not print key contents."""
    target = info["deployment_root"]
    probes = [("updater", target / "manager-keys/server.secret", os.O_RDONLY),
              ("manager", target / "updater-catalog-keys/catalog.secret", os.O_RDONLY),
              ("updater", target / "polling-store/not-authorized-catalog.tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL)]
    if info.get("archive_catalog_service"):
        probes.extend([("updater", target / "connector-time-keys/connector-catalog.secret", os.O_RDONLY),
                       ("connector", target / "updater-catalog-keys/catalog.secret", os.O_RDONLY)])
    if info.get("time_policy_store"):
        probes.extend([("updater", info["time_policy_store"] / "store.json", os.O_RDONLY),
                       ("updater", info["time_policy_store"] / "not-authorized-catalog.tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL)])
    code = 'import os,sys\ntry:\n fd=os.open(sys.argv[1],int(sys.argv[2])); os.close(fd)\nexcept PermissionError: sys.exit(0)\nsys.exit(1)'
    for service, path, flags in probes:
        credentials = info["service_identities"][service]
        response = subprocess.run([sys.executable, "-B", "-c", code, str(path), str(flags)],
            preexec_fn=lambda: info["credential_module"].enter_credentials(credentials), timeout=3, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        assert response.returncode == 0, (service, path.name, response.returncode)
    return len(probes)
