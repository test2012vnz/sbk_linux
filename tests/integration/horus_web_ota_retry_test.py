"""Check same-job Web retry guards without invoking Root or changing a disk."""

import io
import json
import runpy
from contextlib import nullcontext
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch


SCRIPT = Path(__file__).resolve().parents[2] / "packaging/service/sbk-horus-web-ota.py"


class HorusWebRetryTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.stage = Path(self.temporary.name)
        self.control = self.stage / "control"
        self.control.mkdir()
        self.candidate = self.stage / "candidate/ready"
        self.candidate.mkdir(parents=True)
        module = runpy.run_path(str(SCRIPT))
        self.code = module["handle"].__globals__
        self.job = {"job": "1" * 32, "sha256": "2" * 64, "bytes": 48_965_992,
                    "target": "slot-a", "manifest": "3" * 64, "state": "install_failed"}
        self.request = f"installed-catalog {self.job['job']} {self.job['sha256']} {self.job['bytes']}"
        self.code.update(STAGE=self.stage, CONTROL=self.control, REQUEST=self.control / "web-upload.json",
                         UPLOAD=self.control / "incoming.raucb", PART=self.control / ".web-upload.part",
                         read=lambda path: json.loads(path.read_bytes()), STATE=self.control / "web-state.json",
                         candidate_lock=nullcontext)
        self.code["REQUEST"].write_text(json.dumps(self.request))
        self.identity = {"format": "sbk.edge.staged-artifact.v1", "job": self.job["job"],
                         "sha256": self.job["sha256"], "bytes": self.job["bytes"]}
        (self.candidate / "identity.json").write_text(json.dumps(self.identity))
        self.code["STATE"].write_text(json.dumps(self.job))

    def install(self):
        peer = Mock()
        peer.getsockopt.return_value = self.code["struct"].pack("3i", 100, 1104, 1104)
        peer.makefile.return_value = io.BytesIO(f"install {self.job['job']}\n".encode())
        self.code["handle"](peer)
        return peer.sendall.call_args.args[0]

    def test_same_job_reenters_signed_verification_and_then_requires_install_request(self):
        (self.control / "install-plan.json").write_text(json.dumps({"job_id": "4" * 32}))
        (self.control / "install-request.json").write_text(json.dumps({"candidate": f"installed-catalog {'4' * 32} {'5' * 64} 123"}))
        self.assertEqual(self.install(), bytes([40]))
        self.assertEqual(self.code["load_state"]()["state"], "verifying")
        self.assertEqual(self.install(), bytes([3]))
        command = Mock(return_value=json.dumps({"event": "horus_ota_web_verified", "job": self.job["job"],
                                                "target": "A", "manifest": self.job["manifest"]}).encode())
        with patch.dict(self.code, command=command):
            self.code["verify"](self.code["load_state"]())
        command.assert_called_once_with(self.code["ROOT"], "verify-web-candidate")
        self.assertEqual(self.code["load_state"]()["state"], "verified")
        self.assertEqual(self.install(), bytes([42]))

    def test_effect_lineage_even_without_an_arm_receipt_blocks_retry(self):
        for fields in ({"generation": 3}, {"source": "slot-b"}, {"armed": False}):
            with self.subTest(fields=fields):
                self.code["STATE"].write_text(json.dumps(self.job | fields))
                self.assertEqual(self.install(), bytes([3]))

    def test_partial_plan_or_request_publication_blocks_retry(self):
        for name, marker in (("install-plan.json", {"job_id": self.job["job"]}),
                             ("install-request.json", {"candidate": self.request})):
            with self.subTest(name=name):
                path = self.control / name
                path.write_text(json.dumps(marker))
                self.assertEqual(self.install(), bytes([3]))
                path.unlink()

    def test_candidate_fence_or_mismatched_identity_blocks_retry(self):
        marker = self.stage / "candidate.ota-job"
        marker.touch()
        self.assertEqual(self.install(), bytes([3]))
        marker.unlink()
        (self.candidate / "identity.json").write_text(json.dumps(self.identity | {"sha256": "0" * 64}))
        self.assertEqual(self.install(), bytes([3]))

    def test_mismatched_signed_target_fails_verification(self):
        self.assertEqual(self.install(), bytes([40]))
        command = Mock(return_value=json.dumps({"event": "horus_ota_web_verified", "job": self.job["job"],
                                                "target": "B", "manifest": self.job["manifest"]}).encode())
        with patch.dict(self.code, command=command):
            self.code["verify"](self.code["load_state"]())
        self.assertEqual(self.code["load_state"]()["state"], "verification_failed")

    def test_new_owner_between_retry_and_verification_blocks_root(self):
        self.assertEqual(self.install(), bytes([40]))
        (self.stage / "candidate.ota-job").touch()
        command = Mock()
        with patch.dict(self.code, command=command):
            self.code["verify"](self.code["load_state"]())
        command.assert_not_called()
        self.assertEqual(self.code["load_state"]()["state"], "install_failed")


if __name__ == "__main__":
    unittest.main()
