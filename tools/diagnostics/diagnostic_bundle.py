#!/usr/bin/env python3
"""Project an offline Runtime lab capture into a bounded JSON report."""

import argparse
from collections import Counter
import json
import os
import re
import stat
import sys


MAX_LINE_BYTES = 64 * 1024
MAX_EVENTS = 3
MAX_PORTS_PER_KIND = 64
MAX_REPORT_BYTES = 64 * 1024
UINT32_MAX = (1 << 32) - 1
UINT64_MAX = (1 << 64) - 1

EVENT_ORDER = {"starting": 0, "started": 1, "stopped": 2, "failed": 2}
LIFECYCLES = {
    "created", "starting", "running", "degraded", "stopping", "stopped", "failed", "unknown",
}
FAILURES = {
    "invalid_state", "invalid_policy", "profile_failed", "lab_required", "epoch_failed",
    "resolution_failed", "registry_failed", "initialization_failed", "startup_timeout",
    "worker_failed", "heartbeat_expired", "publish_failed", "cancelled", "shutdown_timeout",
    "internal_error", "invalid_dependencies", "unknown",
}
PORT_KINDS = ("rs485", "ethernet")
PORT_ID = re.compile(r"[a-z][a-z0-9_-]{0,63}")
AVAILABILITY = {"unknown", "available", "unavailable", "not_applicable"}
PORT_HEALTH = {
    "not_started", "starting", "healthy", "degraded", "failed", "stopped", "not_applicable", "unknown",
}


class CaptureError(ValueError):
    """Always carries a fixed error code, never input text."""


def invalid():
    raise CaptureError("invalid_capture")


def uint(value, minimum=0, maximum=UINT64_MAX):
    if type(value) is not int or not minimum <= value <= maximum:
        invalid()
    return value


def choice(value, choices):
    if not isinstance(value, str) or value not in choices:
        invalid()
    return value


def optional(value, read):
    return None if value is None else read(value)


def boolean(value):
    if type(value) is not bool:
        invalid()
    return value


def obj(value):
    if not isinstance(value, dict):
        invalid()
    return value


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            invalid()
        result[key] = value
    return result


def parse_int(value):
    if len(value.lstrip("-")) > 20:
        invalid()
    return int(value)


def reject_constant(_):
    invalid()


def failure_code(value):
    return choice(obj(value).get("code"), FAILURES)


def summarize_ports(ports, counts):
    if not isinstance(ports, list) or len(ports) > 2 * MAX_PORTS_PER_KIND:
        invalid()
    groups = {kind: Counter() for kind in PORT_KINDS}
    seen = set()
    for entry in ports:
        port = obj(entry)
        kind = choice(port.get("kind"), PORT_KINDS)
        port_id = port.get("id")
        if not isinstance(port_id, str) or not PORT_ID.fullmatch(port_id) or (kind, port_id) in seen:
            invalid()
        seen.add((kind, port_id))
        key = (
            boolean(port.get("required")),
            optional(port.get("availability"), lambda value: choice(value, AVAILABILITY)),
            optional(port.get("health"), lambda value: choice(value, PORT_HEALTH)),
        )
        groups[kind][key] += 1
    if any(sum(groups[kind].values()) != counts[kind] for kind in PORT_KINDS):
        invalid()
    return {
        kind: [
            {"required": required, "availability": availability, "health": health, "count": count}
            for (required, availability, health), count in sorted(
                groups[kind].items(), key=lambda item: tuple(str(value) for value in item[0])
            )
        ]
        for kind in PORT_KINDS
    }


def project_event(event):
    if (type(event.get("format_version")) is not int or event.get("format_version") != 1
            or event.get("mode") != "lab" or event.get("scope") != "runtime_lab"
            or event.get("simulated") is not True or event.get("resources_verified") is not False
            or event.get("ready_for_control") is not False):
        raise CaptureError("unsupported_capture")
    name = choice(event.get("event"), EVENT_ORDER)
    report = {
        "event": name,
        "health": {
            "lifecycle": optional(event.get("lifecycle"), lambda value: choice(value, LIFECYCLES)),
            "failure_code": optional(event.get("failure"), failure_code),
            "cleanup_complete": optional(event.get("cleanup_complete"), boolean),
            "cleanup_failure_code": optional(event.get("cleanup_failure"), failure_code),
            "exit_code": optional(event.get("exit_code"), lambda value: uint(value, maximum=255)),
        },
        "view": None,
    }
    profile, registry, counts, ports = (event.get(key) for key in ("profile", "registry", "port_counts", "ports"))
    if registry is None:
        if any(value is not None for value in (profile, counts, ports)):
            invalid()
        return report
    profile, registry, counts = obj(profile), obj(registry), obj(counts)
    counts = {kind: uint(counts.get(kind), maximum=MAX_PORTS_PER_KIND) for kind in PORT_KINDS}
    report["view"] = {
        "lifecycle": choice(registry.get("lifecycle"), LIFECYCLES),
        "profile_revision": uint(profile.get("revision"), minimum=1, maximum=UINT32_MAX),
        "generation": uint(registry.get("generation"), minimum=1),
        "status_revision": uint(registry.get("status_revision"), minimum=1),
        "port_counts": counts,
        "port_status": optional(ports, lambda value: summarize_ports(value, counts)),
        "resource_error_total": optional(event.get("resource_error_total"), uint),
    }
    return report


def read_capture(path):
    # Check the pinned inode before opening it for I/O. This avoids opening a
    # device/FIFO as data and keeps a filename swap from replacing the input.
    fd = os.open(path, os.O_PATH | os.O_NOFOLLOW | os.O_CLOEXEC)
    events = []
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode):
            raise CaptureError("input_not_regular")
        if info.st_size > MAX_EVENTS * MAX_LINE_BYTES:
            raise CaptureError("capture_limit")
        with open(f"/proc/self/fd/{fd}", "rb") as source:
            previous = -1
            while line := source.readline(MAX_LINE_BYTES + 1):
                if len(line) > MAX_LINE_BYTES or len(events) == MAX_EVENTS:
                    raise CaptureError("capture_limit")
                try:
                    event = json.loads(line.decode("utf-8"), object_pairs_hook=unique_object,
                                       parse_int=parse_int, parse_constant=reject_constant)
                except (UnicodeError, json.JSONDecodeError, RecursionError):
                    raise CaptureError("invalid_capture") from None
                report = project_event(obj(event))
                position = EVENT_ORDER[report["event"]]
                if position <= previous:
                    invalid()
                previous = position
                events.append(report)
    finally:
        os.close(fd)
    if not events:
        invalid()
    return events


class Parser(argparse.ArgumentParser):
    def error(self, _):
        self.exit(2, "diagnostic_bundle: usage_error (use --help)\n")


def main(argv=None):
    parser = Parser(prog="diagnostic_bundle", allow_abbrev=False, description=__doc__)
    parser.add_argument("capture", help="regular file containing Runtime lab JSON Lines v1")
    args = parser.parse_args(argv)
    try:
        events = read_capture(args.capture)
    except CaptureError as error:
        print(f"diagnostic_bundle: {error}", file=sys.stderr)
        return 3 if str(error) == "input_not_regular" else 4
    except OSError:
        print("diagnostic_bundle: input_io_error", file=sys.stderr)
        return 3

    report = {
        "format": "sbk.edge.diagnostic-bundle", "version": 1,
        "source": "runtime_lab_jsonl_v1", "freshness": "not_evaluated", "events": events,
    }
    payload = (json.dumps(report, separators=(",", ":")) + "\n").encode("ascii")
    if len(payload) > MAX_REPORT_BYTES:
        print("diagnostic_bundle: report_limit", file=sys.stderr)
        return 4
    try:
        remaining = memoryview(payload)
        while remaining:
            remaining = remaining[os.write(sys.stdout.fileno(), remaining):]
    except OSError:
        print("diagnostic_bundle: output_io_error", file=sys.stderr)
        return 5
    return 0


if __name__ == "__main__":
    sys.exit(main())
