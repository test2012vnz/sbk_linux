"""Exercise two real SG33CX package revisions on one simulated RS485 bus."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import selectors
import shutil
import subprocess


PROFILE = "sungrow.string-inverter"
POINT = "ac.active_power.total"
WATTS = {1: 28_000, 2: 42_000}
REGISTERS = {1: 5030, 2: 5032}
CUTS = ("before-write", "before-replace", "after-replace", "after-sync")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encode(value):
    return json.dumps(value, separators=(",", ":"), sort_keys=True).encode()


def write_package(root, name, profile, digest=None):
    directory = root / name
    directory.mkdir(mode=0o700, exist_ok=True)
    manifest = encode({"format": "sbk.device-profile-package", "package_schema_version": 1,
                       "profile_id": PROFILE, "profile_revision": json.loads(profile)["profile_revision"],
                       "profile_sha256": sha(profile) if digest is None else digest})
    (directory / "manifest.json").write_bytes(manifest)
    (directory / "profile.json").write_bytes(profile)
    return {"manifest_sha256": sha(manifest), "profile_sha256": sha(profile),
            "revision": json.loads(profile)["profile_revision"]}


class Peer:
    def __init__(self, simulator, hardware):
        self.proc = subprocess.Popen([simulator, "serve-mx02", hardware], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, text=True)

    def __enter__(self):
        try:
            ready = self.read()
            assert ready["event"] == "ready", ready
            self.pty = ready["pty"]
            return self
        except BaseException:
            self.stop(False)
            raise

    def read(self):
        with selectors.DefaultSelector() as selector:
            selector.register(self.proc.stdout, selectors.EVENT_READ)
            assert selector.select(timeout=10), "MX02 simulator response timeout"
            return json.loads(self.proc.stdout.readline())

    def command(self, value):
        self.proc.stdin.write(value + "\n")
        self.proc.stdin.flush()
        result = self.read()
        assert result["event"] == "stats" and not result["failed"], result
        return result

    def stop(self, verify):
        try:
            if self.proc.poll() is None:
                self.proc.stdin.write("quit\n")
                self.proc.stdin.flush()
                self.proc.wait(timeout=5)
            if verify:
                assert self.proc.returncode == 0
        finally:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait(timeout=5)
            self.proc.stdin.close()
            self.proc.stdout.close()

    def __exit__(self, typ, _error, _traceback):
        self.stop(typ is None)


class Scenario:
    def __init__(self, args, peer):
        self.a, self.peer = args, peer
        self.root = args.root
        self.store = self.root / "store"
        self.input = self.root / "input"
        self.memory = []
        self.root.mkdir(parents=True, mode=0o700, exist_ok=True)
        self.store.mkdir(mode=0o700, exist_ok=True)
        self.input.mkdir(mode=0o700, exist_ok=True)
        a, b = args.profile_a.read_bytes(), args.profile_b.read_bytes()
        self.refs = {1: write_package(self.input, "a", a), 2: write_package(self.input, "b", b)}
        write_package(self.input, "wrong-hash", b, "0" * 64)
        write_package(self.input, "revision-conflict", b + b"\n")

    def call(self, action, candidate=None, store=None, cut=None, code=0):
        args = [self.a.lab, action, self.store if store is None else store, self.a.hardware, self.peer.pty]
        if candidate is not None:
            args += [self.input, candidate]
        if cut is not None:
            args += [cut]
        child = subprocess.run(args, capture_output=True, text=True, timeout=12)
        assert child.returncode == code, (args, child.returncode, child.stdout, child.stderr)
        if code == 87:
            assert not child.stdout, child.stdout
            return None
        return json.loads(child.stdout)

    def stored(self, root=None):
        root = self.store if root is None else root
        path = root / "selection.json"
        data = path.read_bytes()
        selected = json.loads(data)
        for ref in (selected["active"], selected["previous"]):
            if ref is None:
                continue
            assert ref == self.refs[ref["revision"]], ref
            folder = root / f"revision-{ref['revision']}"
            assert sha((folder / "profile.json").read_bytes()) == ref["profile_sha256"]
            assert sha((folder / "manifest.json").read_bytes()) == ref["manifest_sha256"]
        return {"selection": selected, "selection_sha256": sha(data)}

    def sample(self, result, revision, generation, outcome, root=None):
        assert result["outcome"] == outcome, result
        selected = self.stored(root)
        assert selected["selection"] == result["selection"]
        assert result["selection"]["active"] == self.refs[revision]
        assert result["selection"]["generation"] == generation
        observation = result["observation"]
        assert observation["profile"] == self.refs[revision]
        assert observation["runtime_epoch"] != "0" * 32 and len(observation["runtime_epoch"]) == 32
        self.validate_rows(observation["rows"], revision)
        result["selection_sha256"] = selected["selection_sha256"]
        if self.a.phase != "native":
            values = observation["live_memory_kib"]
            assert values["MemAvailable"] * 4 >= values["MemTotal"] and values["SwapTotal"] == 0, values
            self.memory.append({"at": outcome, "kib": values})
        return result

    @staticmethod
    def validate_rows(rows, revision):
        expected = {"energy.generated.daily": 1200, "energy.generated.total": 74_565_000,
                    "ac.voltage.l1_n": 230, POINT: WATTS[revision], "ac.frequency": 50}
        assert len(rows) == 5 and {row["point"]: row["value"] for row in rows} == expected, rows
        assert all(row["quality"] == "good" and row["instance"] == 0 for row in rows)
        power, = [row for row in rows if row["point"] == POINT]
        assert power["unit"] == "W" and power["register"] == REGISTERS[revision], power

    def apply(self):
        seeded = self.sample(self.call("seed", "a"), 1, 1, "seeded")
        baseline = self.stored()
        bus = self.peer.command("stats")
        denied = self.call("apply", "wrong-hash", code=2)
        assert denied["reason"] == "package_validation"
        preview = self.call("preview", "b")
        assert preview["selection"] == baseline["selection"] and preview["candidate"] == self.refs[2]
        self.validate_rows(preview["active_preview"], 1)
        self.validate_rows(preview["candidate_preview"], 2)
        changed = [candidate["point"] for original, candidate in zip(preview["active_preview"], preview["candidate_preview"])
                   if original != candidate]
        assert changed == [POINT]
        assert self.peer.command("stats") == bus and self.stored() == baseline

        self.peer.command("wrong-identity")
        recovered = self.sample(self.call("apply", "b"), 1, 1, "trial_rejected_recovered")
        assert self.stored() == baseline and not (self.store / "revision-2").exists()
        fault_bus = self.peer.command("stats")
        assert fault_bus["identities"] - bus["identities"] == 2 and fault_bus["telemetry"] - bus["telemetry"] == 1
        assert recovered["observation"]["runtime_epoch"] != seeded["observation"]["runtime_epoch"]

        if self.a.phase == "native":
            shutil.copytree(self.store, self.root / "confirmed-a")
        applied = self.sample(self.call("apply", "b"), 2, 2, "applied")
        assert applied["selection"]["previous"] == self.refs[1]
        bus = self.peer.command("stats")
        active_b = self.stored()
        assert self.call("apply", "b")["outcome"] == "already_active"
        assert self.call("apply", "revision-conflict", code=2)["reason"] == "selected_package_integrity"
        assert self.peer.command("stats") == bus and self.stored() == active_b
        (self.root / "apply-epochs.json").write_bytes(encode([seeded["observation"]["runtime_epoch"],
                                                           applied["observation"]["runtime_epoch"]]))
        if self.a.phase == "native":
            shutil.copytree(self.store, self.root / "confirmed-b")
        return {"seeded": seeded, "invalid_package": denied, "preview": preview,
                "recovered": recovered, "applied": applied, "probe_counters": fault_bus}

    def rollback(self):
        reopened = self.sample(self.call("inspect"), 2, 2, "active")
        epochs = json.loads((self.root / "apply-epochs.json").read_bytes())
        assert reopened["observation"]["runtime_epoch"] not in epochs
        rolled = self.sample(self.call("rollback"), 1, 3, "rolled_back")
        assert rolled["selection"]["previous"] == self.refs[2]
        assert rolled["observation"]["runtime_epoch"] != reopened["observation"]["runtime_epoch"]
        epochs.append(rolled["observation"]["runtime_epoch"])
        (self.root / "apply-epochs.json").write_bytes(encode(epochs))
        return {"reopened_b": reopened, "rolled_back_a": rolled}

    def reopen(self):
        before = self.stored()
        closed = self.sample(self.call("inspect"), 1, 3, "active")
        assert closed["observation"]["runtime_epoch"] not in json.loads((self.root / "apply-epochs.json").read_bytes())
        assert self.stored() == before
        return {"reopened_a": closed}

    def cuts(self):
        results = {}
        for action, baseline_name, previous, target, generation in (("apply", "confirmed-a", 1, 2, 1),
                                                                   ("rollback", "confirmed-b", 2, 1, 2)):
            for cut in CUTS:
                root = self.root / f"fault-{action}-{cut}"
                shutil.copytree(self.root / baseline_name, root)
                initial = self.stored(root)
                target_candidate = "b" if action == "apply" else None
                self.call(action, target_candidate, root, cut, code=87)
                before_replace = cut in ("before-write", "before-replace")
                current = previous if before_replace else target
                observed = self.sample(self.call("inspect", store=root), current,
                                       generation + int(not before_replace), "active", root)
                assert (self.stored(root) == initial) is before_replace
                if before_replace:
                    outcome = "applied" if action == "apply" else "rolled_back"
                    self.sample(self.call(action, target_candidate, root), target, generation + 1, outcome, root)
                assert not (root / "selection.next").exists()
                results[f"{action}-{cut}"] = observed
        for name, damage in (("active", "revision-2/profile.json"),
                             ("previous", "revision-1/profile.json"),
                             ("selector", "selection.json")):
            root = self.root / f"corrupt-{name}"
            shutil.copytree(self.root / "confirmed-b", root)
            path = root / damage
            path.write_bytes(path.read_bytes() + b" ")
            old = (root / "selection.json").read_bytes()
            bus = self.peer.command("stats")
            assert self.call("inspect", store=root, code=2)["outcome"] == "rejected"
            assert self.call("rollback", store=root, code=2)["outcome"] == "rejected"
            assert self.peer.command("stats") == bus and (root / "selection.json").read_bytes() == old
            results[f"corrupt-{name}"] = {"kept_closed": True}
        return results


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser()
    parser.add_argument("--phase", choices=("native", "apply", "rollback", "reopen"), required=True)
    for key in ("root", "lab", "simulator", "hardware", "profile-a", "profile-b"):
        parser.add_argument(f"--{key}", type=lambda p: Path(p).resolve(), required=True)
    args = parser.parse_args()
    phases = ("apply", "rollback", "reopen", "cuts") if args.phase == "native" else (args.phase,)
    with Peer(args.simulator, args.hardware) as peer:
        scenario = Scenario(args, peer)
        result = {phase: getattr(scenario, phase)() for phase in phases}
        result["memory_checks"] = scenario.memory
    print(json.dumps(result, separators=(",", ":")), flush=True)


if __name__ == "__main__":
    main()
