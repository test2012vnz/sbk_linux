"""Deterministic health proof/window contract and boundary regressions."""
import copy
from pathlib import Path
import unittest
import json
import time
import os
import signal
from gateway_permissions import module


class ServiceHealth(unittest.TestCase):
    def test_fallback_preflight_accepts_only_the_matching_held_source_plan(self):
        plan = 'a' * 64
        checks = {'owner_available': False, 'polling_available': True, 'reset_idle': True}
        manager = {'state': 'degraded', 'checks': checks, 'scope': {'held_source_plan': plan}}
        publication = {'health': {'generation_consistent': True}, 'services': {
            'manager': {'health': manager}, 'runtime': {'health': {'state': 'healthy'}},
            'connector': {'health': {'state': 'healthy'}},
        }}
        ready = self.supervisor.fallback_source_ready
        self.assertTrue(ready(publication, plan))
        self.assertFalse(ready(publication, None))
        self.assertFalse(ready(publication, 'b' * 64))
        checks['reset_idle'] = False
        self.assertFalse(ready(publication, plan))
        checks['reset_idle'] = True
        publication['services']['connector']['health']['state'] = 'degraded'
        self.assertFalse(ready(publication, plan))

    def test_startup_receipt_requires_the_component_schema_integer_and_nonzero_raw_hash(self):
        supervisor = module(Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py", "startup_receipt_contract")
        value = {"schema_id": "sbk.manager.run-config", "schema_version": 2, "sha256": "a" * 64}
        self.assertEqual(supervisor.startup_receipt(value, "manager"), value)
        self.assertIsNone(supervisor.startup_receipt(value, "runtime"))
        for version in (True, 1.0, "1", 0, 3):
            self.assertIsNone(supervisor.startup_receipt(value | {"schema_version": version}, "manager"))
        self.assertIsNone(supervisor.startup_receipt(value | {"sha256": "0" * 64}, "manager"))
        self.assertIsNone(supervisor.startup_receipt(value | {"extra": True}, "manager"))

    def test_startup_receipt_is_stdout_only_and_does_not_survive_a_child_restart(self):
        from startup_reset_review_test import SupervisorReview
        fixture = SupervisorReview(); fixture.setUp(); self.addCleanup(fixture.doCleanups)
        receipt = {"schema_id": "sbk.manager.run-config", "schema_version": 2, "sha256": "a" * 64}
        with fixture.process() as (_, gateway):
            gateway.wait(lambda state: len(state) == 3 and all(service["ready"] for service in state.values()))
            self.assertNotIn("startup", gateway.snapshot()["manager"])
            gateway.send("manager", json.dumps({"stderr": {"event": "listening", "startup": receipt}}))
            fixture.drain_for(gateway)
            self.assertNotIn("startup", gateway.snapshot()["manager"])
            gateway.send("manager", json.dumps({"event": "listening", "startup": receipt}))
            gateway.wait(lambda state: state["manager"].get("startup") == receipt)
            pid = gateway.snapshot()["manager"]["pid"]; os.kill(pid, signal.SIGTERM)
            gateway.wait(lambda state: state["manager"]["ready"] and state["manager"]["pid"] != pid)
            self.assertNotIn("startup", gateway.snapshot()["manager"])

    def setUp(self):
        self.supervisor = module(Path(__file__).resolve().parents[2] / "packaging/service/sbk-edge-supervisor.py", "health_supervisor")

    def event(self, component="runtime", sequence=1, sampled=10000, generation="epoch-1"):
        return {"version": 1, "component": component, "sequence": sequence, "sampled_ms": sampled, "generation": generation,
                "checks": {name: True for name in self.supervisor.HEALTH_CHECKS[component]}, "scope": self.scope(component)}

    @staticmethod
    def scope(component):
        config = {"config_epoch": "1" * 32, "config_generation": "2" * 32, "revision": 1}
        runtime = {"runtime_epoch": "3" * 32, "revision": 1}
        return config if component == "manager" else runtime if component == "connector" else config | runtime

    def test_invalid_duplicate_and_missing_check_do_not_extend_proof(self):
        for change in (lambda value: value.update(version=True), lambda value: value.update(sampled_ms=20000),
                       lambda value: value.update(sampled_ms=5000), lambda value: value.update(sequence=0),
                       lambda value: value["checks"].clear(), lambda value: value["checks"].update(config_current=1)):
            proof = self.supervisor.HealthProof({"component": "runtime", "timeout_ms": 2000})
            value = self.event(); change(value)
            self.assertFalse(proof.accept(value, 10.0))
            self.assertEqual(proof.snapshot(10.0, True)["state"], "unavailable")
        proof = self.supervisor.HealthProof({"component": "runtime", "timeout_ms": 2000})
        self.assertTrue(proof.accept(self.event(), 10.0))
        self.assertFalse(proof.accept(self.event(), 11.0))
        self.assertEqual(proof.snapshot(11.0, True)["state"], "unavailable")

    def test_recent_report_is_not_fresh_telemetry_and_alive_process_is_not_health(self):
        proof = self.supervisor.HealthProof({"component": "runtime", "timeout_ms": 2000})
        value = self.event(); value["checks"]["telemetry_good"] = False
        self.assertTrue(proof.accept(value, 10.0))
        self.assertEqual(proof.snapshot(10.1, True)["state"], "degraded")
        self.assertEqual(proof.snapshot(12.1, True)["reason"], "report_expired")
        self.assertEqual(proof.snapshot(10.1, False)["state"], "unavailable")

    def test_typed_ota_scope_and_producer_sequence_are_preserved(self):
        proof = self.supervisor.HealthProof({"component": "manager", "timeout_ms": 2000})
        value = self.event("manager")
        value["scope"].update(hardware_sha256="a" * 64, site_epoch="b" * 32, site_generation="c" * 32, site_revision=1)
        self.assertTrue(proof.accept(value, 10))
        self.assertEqual(proof.snapshot(10.1, True)["sequence"], 1)
        self.assertEqual(proof.snapshot(10.1, True)["scope"], value["scope"])
        for key, item in (("hardware_sha256", "a" * 32), ("site_revision", True), ("site_epoch", "0" * 32)):
            invalid = copy.deepcopy(value); invalid["sequence"] = 2; invalid["scope"][key] = item
            self.assertFalse(proof.accept(invalid, 10.2))
        connector = self.supervisor.HealthProof({"component": "connector", "timeout_ms": 2000})
        value = self.event("connector")
        value["scope"].update(archive_schema=1, archive_identity="d" * 32, archive_address=4660, archive_profile="evn.2026-v1")
        self.assertTrue(connector.accept(value, 10))
        for key, item in (("archive_schema", 2), ("archive_address", 65535), ("archive_profile", "unknown")):
            invalid = copy.deepcopy(value); invalid["sequence"] = 2; invalid["scope"][key] = item
            self.assertFalse(connector.accept(invalid, 10.2))

    def test_managed_time_scope_is_atomic_typed_and_manager_owned(self):
        value = self.event("manager")
        fields = {"time_policy_store": "a" * 32, "time_policy_epoch": "b" * 32, "time_policy_generation": "c" * 32, "time_policy_revision": 1}
        value["scope"].update(fields); value["checks"]["time_policy_applied"] = True
        proof = self.supervisor.HealthProof({"component": "manager", "timeout_ms": 2000})
        self.assertTrue(proof.accept(value, 10))
        for key in fields:
            invalid = copy.deepcopy(value); del invalid["scope"][key]
            self.assertFalse(self.supervisor.HealthProof({"component": "manager", "timeout_ms": 2000}).accept(invalid, 10))
        invalid = copy.deepcopy(value); invalid["scope"]["time_policy_revision"] = True
        self.assertFalse(self.supervisor.HealthProof({"component": "manager", "timeout_ms": 2000}).accept(invalid, 10))
        invalid = self.event("runtime"); invalid["scope"].update(fields); invalid["checks"]["time_policy_applied"] = True
        self.assertFalse(self.supervisor.HealthProof({"component": "runtime", "timeout_ms": 2000}).accept(invalid, 10))
        pending = copy.deepcopy(value); pending["sequence"] = 2; pending["sampled_ms"] = 10100; pending["checks"]["time_policy_applied"] = False
        self.assertTrue(proof.accept(pending, 10.1)); self.assertEqual(proof.snapshot(10.1, True)["state"], "degraded")

    def test_candidate_window_restarts_on_generation_pid_fault_and_maintenance(self):
        window = self.supervisor.HealthWindow(500)
        evidence = {name: {"pid": index + 1, "health": {"component": name, "state": "healthy", "generation": "epoch-1", "scope": self.scope(name)}}
                    for index, name in enumerate(self.supervisor.HEALTH_CHECKS)}
        self.assertFalse(window.evaluate({}, 10.0, False)["trial_candidate"])
        self.assertFalse(window.evaluate(evidence, 10.0, False)["trial_candidate"])
        self.assertTrue(window.evaluate(evidence, 10.6, False)["trial_candidate"])
        evidence["runtime"]["health"]["generation"] = "epoch-2"
        self.assertFalse(window.evaluate(evidence, 10.7, False)["trial_candidate"])
        self.assertTrue(window.evaluate(evidence, 11.3, False)["trial_candidate"])
        evidence["runtime"]["pid"] = 99
        self.assertFalse(window.evaluate(evidence, 11.4, False)["trial_candidate"])
        self.assertFalse(window.evaluate(evidence, 12.0, True)["trial_candidate"])
        self.assertFalse(window.evaluate(evidence, 12.1, False)["trial_candidate"])
        self.assertTrue(window.evaluate(evidence, 12.7, False)["trial_candidate"])
        evidence["connector"]["health"]["scope"]["runtime_epoch"] = "4" * 32
        mismatch = window.evaluate(evidence, 12.8, False)
        self.assertFalse(mismatch["trial_candidate"])
        self.assertFalse(mismatch["generation_consistent"])
        evidence["connector"]["health"]["scope"]["runtime_epoch"] = "3" * 32
        self.assertFalse(window.evaluate(evidence, 12.9, False)["trial_candidate"])
        self.assertTrue(window.evaluate(evidence, 13.5, False)["trial_candidate"])
        evidence["connector"]["health"]["state"] = "unavailable"
        self.assertFalse(window.evaluate(evidence, 13.6, False)["trial_candidate"])

    def test_time_epoch_generation_must_match_and_restart_window(self):
        window = self.supervisor.HealthWindow(500)
        evidence = {name: {"pid": i + 1, "health": {"component": name, "state": "healthy", "generation": "epoch", "scope": self.scope(name)}}
                    for i, name in enumerate(self.supervisor.HEALTH_CHECKS)}
        for name in ("manager", "connector"):
            evidence[name]["health"]["scope"].update(time_epoch="5" * 32, time_generation=1)
        self.assertFalse(window.evaluate(evidence, 10, False)["trial_candidate"])
        self.assertTrue(window.evaluate(evidence, 11, False)["trial_candidate"])
        evidence["manager"]["health"]["scope"]["time_generation"] = 2
        self.assertFalse(window.evaluate(evidence, 12, False)["generation_consistent"])
        evidence["connector"]["health"]["scope"]["time_generation"] = 2
        self.assertFalse(window.evaluate(evidence, 13, False)["trial_candidate"])
        self.assertTrue(window.evaluate(evidence, 14, False)["trial_candidate"])
        evidence["manager"]["health"]["scope"]["time_epoch"] = "6" * 32
        self.assertFalse(window.evaluate(evidence, 15, False)["trial_candidate"])

    def test_stdout_only_proof_and_duplicate_cannot_keep_candidate(self):
        from startup_reset_review_test import SupervisorReview
        fixture = SupervisorReview()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        config = json.loads(fixture.config.read_text())
        config["health"] = {"stable_ms": 500}
        for service in config["services"]:
            service["health"] = {"component": service["id"], "timeout_ms": 10000}
        fixture.config.write_text(json.dumps(config))
        with fixture.process() as (_, gateway):
            gateway.wait(lambda state: len(state) == 3 and all(item["ready"] for item in state.values()))
            value = self.event("manager", sampled=int(time.monotonic() * 1000)) | {"event": "service_health"}
            gateway.send("manager", json.dumps({"stderr": value}))
            fixture.drain_for(gateway)
            self.assertEqual(gateway.snapshot()["manager"]["health"]["state"], "unavailable")
            for name in self.supervisor.HEALTH_CHECKS:
                value = self.event(name, sampled=int(time.monotonic() * 1000)) | {"event": "service_health"}
                gateway.send(name, json.dumps(value))
            gateway.wait(lambda state: gateway.health()["trial_candidate"])
            duplicate = self.event("runtime", sampled=int(time.monotonic() * 1000)) | {"event": "service_health"}
            gateway.send("runtime", json.dumps(duplicate))
            gateway.wait(lambda state: state["runtime"]["health"]["reason"] == "invalid_report")
            self.assertFalse(gateway.health()["trial_candidate"])


if __name__ == "__main__":
    unittest.main()
