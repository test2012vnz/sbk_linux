"""Read-only OTA projection checks against real local service reports."""
import hashlib
import json
import subprocess


def config_context_values(scope):
    values = ["sbk.edge.ota-service-config.v1", scope["site_epoch"], scope["site_generation"], scope["site_revision"],
              scope["config_epoch"], scope["config_generation"], scope["revision"]]
    if "time_policy_store" in scope:
        values.append(["sbk.edge.time-policy.v1", scope["time_policy_store"], scope["time_policy_epoch"],
                       scope["time_policy_generation"], scope["time_policy_revision"]])
    return values


def probe_health(gateway, info, phase, healthy):
    tool = info.get("ota_health_probe")
    if tool is None:
        return
    # Pin exactly the same bytes for the independent digest check and C++ probe.
    # This fixture file is not a persistent config and grants no OTA authority.
    raw = gateway.state.read_bytes()
    target = info["root"] / "ota-health-observation.json"
    target.write_bytes(raw)
    result = subprocess.run([str(tool), str(target)], capture_output=True, text=True, timeout=5)
    assert result.returncode in (0, 3), (phase, result.returncode, result.stderr)
    projected = json.loads(result.stdout) if result.returncode == 0 else {"state": "unavailable_context"}
    assert (projected["state"] == 0) is healthy, (phase, projected)
    if healthy:
        services = json.loads(raw)["services"]
        m = services["manager"]["health"]["scope"]
        c = services["connector"]["health"]["scope"]
        digest = lambda values: hashlib.sha256(json.dumps(values, separators=(",", ":")).encode()).hexdigest()
        expected_config = digest(config_context_values(m))
        expected_data = digest(["sbk.edge.ota-service-data.v1", c["archive_schema"], c["archive_identity"],
                                c["archive_address"], c["archive_profile"]])
        assert projected["hardware"] == m["hardware_sha256"]
        assert projected["config"] == expected_config and projected["data"] == expected_data, projected
        assert projected["sampled_ms"] == min(s["health"]["sampled_ms"] for s in services.values()), projected
    info.setdefault("ota_health_observations", {})[phase] = projected
