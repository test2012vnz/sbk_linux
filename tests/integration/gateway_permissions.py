"""Shared native/QEMU provisioning fixture; no host account database changes."""

import importlib.util
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys


def module(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


def stage_native_inputs(root, executables, hardware, profiles):
    """Stage the native fixture before processes switch to their service UIDs."""
    info = root.lstat()
    if (os.geteuid() != 0 or root.parent != Path('/tmp') or info.st_uid != 0
            or not stat.S_ISDIR(info.st_mode) or stat.S_IMODE(info.st_mode) != 0o700):
        raise RuntimeError('native fixture requires a private root-owned directory in /tmp')

    def fixture_directory(name):
        directory = root / name
        directory.mkdir(mode=0o700)
        directory.chmod(0o755)
        return directory

    def copy_input(source, target, mode):
        with Path(source).open('rb') as original, target.open('xb') as copied:
            shutil.copyfileobj(original, copied)
        target.chmod(mode)
        return target

    binary_root = fixture_directory('bin')
    binaries = [copy_input(path, binary_root / Path(path).name, 0o555) for path in executables]
    inputs = fixture_directory('inputs')
    hardware_path = copy_input(hardware, inputs / 'hardware.json', 0o444)
    profile_paths = [copy_input(path, inputs / Path(path).name, 0o444) for path in profiles]

    # The CTest opt-in transport build uses a pinned shared libmodbus .so.
    # Resolve the known soname in the same loader search order as the original.
    loader_path = os.environ.get('LD_LIBRARY_PATH', '')
    for element in loader_path.split(os.pathsep):
        if not element:
            continue
        source = Path(element) / 'libmodbus.so.5'
        if source.is_file():
            library_root = fixture_directory('lib')
            copy_input(source, library_root / source.name, 0o444)
            os.environ['LD_LIBRARY_PATH'] = str(library_root) + os.pathsep + loader_path
            break

    return binaries, hardware_path, profile_paths


def prepare(info, deployment, provision_script, supervisor_script, *, manager_stores=None):
    if os.geteuid() != 0:
        raise RuntimeError("credential fixture requires isolated Linux root")
    supervisor = module(supervisor_script, "credential_supervisor")
    provisioner = module(provision_script, "credential_provisioner")
    root = info["root"]
    root.chmod(0o755)
    info["manager_settings"]["fixtures"] = str(root / "fixtures")
    (root / "fixtures").chmod(0o755)
    # Guest init uses umask 0077. Only this lab's nonsecret JSON inputs are shared.
    for path in [*root.glob("*.json"), *(root / "fixtures").glob("*.json")]:
        if path.name != "maintenance.json":
            path.chmod(0o644)
    target = root / "deployment"
    target.mkdir(mode=0o755, exist_ok=True)
    target.chmod(0o755)
    identities = {"manager": {"uid": 21001, "gid": 21001, "groups": []},
                  "runtime": {"uid": 21002, "gid": 21002, "groups": [21001]},
                  "connector": {"uid": 21003, "gid": 21003, "groups": [21002, 21001] if info.get("time_service") else [21002]},
                  "net-agent": {"uid": 21004, "gid": 21004, "groups": [21001],
                                "capabilities": ["net_admin", "net_raw", "net_bind_service"]}}
    if info.get("catalog_service"):
        identities["updater"] = {"uid": 21005, "gid": 21005, "groups": [21001]}
    entries = []

    def directory(name, service, mode=0o700):
        owner = identities[service]
        entries.append({"path": name, "kind": "directory", "uid": owner["uid"], "gid": owner["gid"], "mode": mode})
        return target / name

    def key(source, directory_name, name, service):
        owner = identities[service]
        entries.append({"path": directory_name + "/" + name, "kind": "file", "uid": owner["uid"], "gid": owner["gid"],
                        "mode": 0o600, "source": str(source), "policy": "immutable"})

    manager_keys, runtime_keys = info["paths"]["manager-keys"], info["paths"]["runtime-keys"]
    manager_vault = directory("manager-keys", "manager")
    for name in ("server.secret", "server.public", "observer.public", "network.public", "runtime.public"):
        key(manager_keys / name, "manager-keys", name, "manager")
    if info.get("time_service"):
        key(manager_keys / "time-reader.public", "manager-keys", "time-reader.public", "manager")
        time_principal = "connector-catalog" if info.get("archive_catalog_service") else "time-reader"
        if info.get("archive_catalog_service"):
            key(manager_keys / "connector-catalog.public", "manager-keys", "connector-catalog.public", "manager")
        time_vault = directory("connector-time-keys", "connector")
        for name in (time_principal + ".secret", time_principal + ".public", "server.public"):
            key(manager_keys / name, "connector-time-keys", name, "connector")
    if info.get("catalog_service"):
        key(manager_keys / "catalog.public", "manager-keys", "catalog.public", "manager")
        catalog_vault = directory("updater-catalog-keys", "updater")
        for name in ("catalog.secret", "catalog.public", "server.public"):
            key(manager_keys / name, "updater-catalog-keys", name, "updater")
    runtime_vault = directory("runtime-keys", "runtime")
    for name in ("server.secret", "allowed.public", "connector.public"):
        key(runtime_keys / name, "runtime-keys", name, "runtime")
    runtime_manager = directory("runtime-manager-keys", "runtime")
    for name in ("runtime.secret", "runtime.public", "server.public"):
        key(manager_keys / name, "runtime-manager-keys", name, "runtime")
    connector_vault = directory("connector-keys", "connector")
    for original, renamed in (("connector.secret", "connector.secret"), ("connector.public", "connector.public"), ("server.public", "server.public")):
        key(runtime_keys / original, "connector-keys", renamed, "connector")
    network_vault = directory("network-keys", "net-agent")
    for name in ("network.secret", "network.public", "server.public"):
        key(manager_keys / name, "network-keys", name, "net-agent")
    if manager_stores is not None:
        if set(manager_stores) != {"store", "polling_store"}:
            raise ValueError("explicit COW Manager stores required")
        for path in manager_stores.values():
            value = path.lstat()
            if not path.is_absolute() or not stat.S_ISDIR(value.st_mode) or value.st_uid != 21001 or value.st_gid != 21001 or stat.S_IMODE(value.st_mode) != 0o700:
                raise ValueError("existing COW Manager store identity")
    for name in ("store", "polling-store"):
        info["paths"][name] = manager_stores[name.replace("-", "_")] if manager_stores is not None else directory(name, "manager")
    if info.get("time_service"):
        info["time_policy_store"] = directory("time-store", "manager")
        manager_input = json.loads(Path(deployment["services"][0]["command"][-1]).read_text())
        entries.append({"path": "time-seed.json", "kind": "file", "uid": 0, "gid": 0, "mode": 0o644,
                        "source": manager_input["time_policy"], "policy": "preserve"})
    manager_endpoint = directory("manager-rpc", "manager", 0o750)
    if info.get("catalog_service"):
        info["catalog_endpoint"], info["catalog_keys"] = manager_endpoint, catalog_vault
        info["catalog_hardware"] = root / "fixtures/lab-2eth.hardware.json"
        info["catalog_credentials"] = supervisor.credentials(identities["updater"], "updater")
    runtime_endpoint = directory("runtime-rpc", "runtime", 0o750)
    archive = directory("archive", "connector")
    entries.append({"path": "polling-factory.json", "kind": "file", "uid": 0, "gid": 0, "mode": 0o644,
                    "source": info["manager_settings"]["polling_factory"], "policy": "preserve"})
    manifest = {"schema_version": 1, "root": str(target), "entries": entries}
    provisioner.provision(manifest)
    identity = (target / "identity.json").read_bytes()
    protected = {target / entry["path"]: (target / entry["path"]).read_bytes() for entry in entries if entry["kind"] == "file"}
    provisioner.provision(manifest)
    if (target / "identity.json").read_bytes() != identity or any(path.read_bytes() != data for path, data in protected.items()):
        raise RuntimeError("provisioning changed identity/keys")
    # Manager-owned stores stay only in the persistent deployment tree.
    manager = json.loads(Path(deployment["services"][0]["command"][-1]).read_text())
    manager.update(keys=str(manager_vault), endpoint=str(manager_endpoint), store=str(info["paths"]["store"]),
                   polling_store=str(info["paths"]["polling-store"]), polling_factory=str(target / "polling-factory.json"))
    if info.get("time_service"):
        from gateway_time import managed_time_settings
        manager.pop("time_policy", None)
        manager["schema_version"] = 2
        manager["time_store"] = managed_time_settings(info["time_policy_store"], target / "time-seed.json", json.loads(identity)["device_id"])
    Path(deployment["services"][0]["command"][-1]).write_text(json.dumps(manager))
    runtime = json.loads(info["runtime_settings"].read_text())
    runtime.update(runtime_endpoint=str(runtime_endpoint), runtime_keys=str(runtime_vault),
                   manager_endpoint=str(manager_endpoint), manager_keys=str(runtime_manager))
    info["runtime_settings"].write_text(json.dumps(runtime))
    for binding in json.loads(Path(runtime["bindings"]).read_text())["rs485"]:
        device = Path(binding["path"])
        if not stat.S_ISCHR(device.stat().st_mode):
            raise RuntimeError("fixture binding must be a PTY")
        os.chown(device, identities["runtime"]["uid"], identities["runtime"]["gid"])
        device.chmod(0o600)
    connector = json.loads(info["connector_settings"].read_text())
    connector["runtime_ipc"].update(endpoint_directory=str(runtime_endpoint), secret_key_file=str(connector_vault / "connector.secret"),
                                   public_key_file=str(connector_vault / "connector.public"), server_key_file=str(connector_vault / "server.public"))
    connector["iec104"]["archive"]["path"] = str(archive / "evn.db")
    if info.get("time_service"):
        connector["time_ipc"].update(endpoint_directory=str(manager_endpoint), secret_key_file=str(time_vault / (time_principal + ".secret")),
            public_key_file=str(time_vault / (time_principal + ".public")), server_key_file=str(time_vault / "server.public"))
    info["connector_settings"].write_text(json.dumps(connector))
    info["paths"]["manager-rpc"] = manager_endpoint
    info["paths"]["manager-keys"] = network_vault
    for service in deployment["services"]:
        service["credentials"] = supervisor.credentials(identities[service["id"]], service["id"])
    deployment["maintenance_reader_gid"] = identities["manager"]["gid"]
    deployment["process_evidence"] = {"services": ["manager", "runtime", "connector"], "reader_gid": identities["manager"]["gid"]}
    info["network_credentials"] = identities["net-agent"]
    info["provisioning_identity"] = identity
    info["deployment_root"] = target
    info["service_identities"] = identities
    info["credential_module"] = supervisor
    info["provisioning_check"] = {"idempotent": True, "denied_operations": 0}


def verify(info, state):
    target, identities = info["deployment_root"], info["service_identities"]
    for name in ("manager", "runtime", "connector"):
        status = Path(f"/proc/{state[name]['pid']}/status").read_text()
        uid_line = next(line for line in status.splitlines() if line.startswith("Uid:"))
        if {int(value) for value in uid_line.split()[1:]} != {identities[name]["uid"]} or "NoNewPrivs:\t1" not in status or "CapEff:\t0000000000000000" not in status:
            raise RuntimeError("service identity was not dropped")
    # These operations run in actual child UIDs, without capabilities.
    for name, forbidden, flags in (("connector", target / "manager-keys/server.secret", os.O_RDONLY),
                             ("runtime", target / "connector-keys/connector.secret", os.O_RDONLY),
                             ("manager", target / "archive/evn.db", os.O_WRONLY | os.O_APPEND),
                             ("connector", info["paths"]["polling-store"] / "not-authorized.tmp", os.O_WRONLY | os.O_CREAT | os.O_EXCL)):
        credential = identities[name]
        code = 'import os,sys\ntry:\n os.open(sys.argv[1],int(sys.argv[2]))\nexcept PermissionError: sys.exit(0)\nsys.exit(1)'
        child = subprocess.run([sys.executable, "-B", "-c", code, str(forbidden), str(flags)], preexec_fn=lambda: info["credential_module"].enter_credentials(credential),
                               timeout=3, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        if child.returncode:
            raise RuntimeError("cross-service file permission probe failed: " + name + " " + forbidden.name)
    time_denied = 0
    if info.get("time_policy_store"):
        path = info["time_policy_store"] / "store.json"
        if not path.is_file():
            raise RuntimeError("time-policy store was not enrolled")
        for name in ("runtime", "connector"):
            code = 'import os,sys\ntry:\n os.open(sys.argv[1],os.O_RDONLY)\nexcept PermissionError: sys.exit(0)\nsys.exit(1)'
            child = subprocess.run([sys.executable, "-B", "-c", code, str(path)], timeout=3, capture_output=True,
                preexec_fn=lambda: info["credential_module"].enter_credentials(identities[name]))
            if child.returncode:
                raise RuntimeError("time-policy cross-service read was permitted")
            time_denied += 1
    if (target / "identity.json").read_bytes() != info["provisioning_identity"]:
        raise RuntimeError("factory reset changed identity")
    return {"idempotent": True, "denied_operations": 4, "identity_sha256": hashlib.sha256(info["provisioning_identity"]).hexdigest(),
            "time_store_denied_operations": time_denied,
            "uids": {name: identities[name]["uid"] for name in ("manager", "runtime", "connector")}}
