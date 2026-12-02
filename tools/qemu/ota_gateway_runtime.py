"""Bounded, pinned Python/fixtures for the explicit four-service QEMU LAB."""
import json
import os
from pathlib import Path
import shutil
import subprocess
from ota_probe_package import arm64, sha, stage_executable

REPO = Path(__file__).resolve().parents[2]


def package_file(root, source):
    """Resolve package-absolute links inside the extracted root, never host /."""
    root = root.resolve(strict=True)
    for _ in range(8):
        source = Path(os.path.abspath(source))
        if root not in source.parents: raise ValueError('package link escapes runtime root')
        if not source.is_symlink():
            resolved = source.resolve(strict=True)
            if root not in resolved.parents or not resolved.is_file(): raise ValueError('package file boundary')
            return resolved
        target = Path(os.readlink(source))
        source = root / target.relative_to('/') if target.is_absolute() else source.parent / target
    raise ValueError('package symlink cycle/depth')


def copy_file(stage, source, relative, mode=0o644):
    path = Path(relative)
    if path.is_absolute() or '..' in path.parts or not path.parts or source.is_symlink() or not source.is_file():
        raise ValueError('gateway runtime file boundary')
    if not 0 <= source.stat().st_size <= 32 * 1024 * 1024: raise ValueError('gateway runtime file cap')
    target = stage / path
    # The private output tree is created by this packager, never caller supplied.
    for directory in [target.parent, *target.parent.parents]:
        if directory == stage: break
        if directory.is_symlink(): raise ValueError('gateway runtime directory symlink')
    target.parent.mkdir(mode=0o755, parents=True, exist_ok=True)
    for directory in [target.parent, *target.parent.parents]:
        if directory == stage: break
        directory.chmod(0o755)
    if target.exists():
        if target.is_symlink() or sha(target) != sha(source): raise ValueError('gateway runtime conflict')
    else: shutil.copyfile(source, target)
    target.chmod(mode)
    return {'source': str(source), 'destination': str(path), 'bytes': target.stat().st_size, 'sha256': sha(target), 'mode': mode}


def prepare(stage, output, packages, sysroot, build, installed, extra):
    policy = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['qemu_gateway_python']
    if policy['lab_only'] is not True or policy['architecture'] != 'arm64': raise ValueError('Python LAB policy')
    raw = output / 'python-runtime'; raw.mkdir(mode=0o700)
    for item in policy['packages']:
        source = packages / item['name']
        if source.is_symlink() or not source.is_file() or source.stat().st_size != item['bytes'] or sha(source) != item['sha256']:
            raise ValueError('pinned Python runtime package ' + item['name'])
        subprocess.run(['dpkg-deb', '-x', str(source), str(raw)], check=True, timeout=30)
    libraries = dict(extra)
    for source in (raw / 'usr/lib/aarch64-linux-gnu').glob('lib*.so*'):
        resolved = source.resolve(strict=True)
        if raw not in resolved.parents or not arm64(resolved): raise ValueError('Python library boundary/ABI')
        libraries[source.name] = resolved
    closure = stage_executable(stage, raw / 'usr/bin/python3.12', sysroot, 'python3', libraries)['files']
    files = []
    standard = raw / 'usr/lib/python3.12'
    for source in sorted(standard.rglob('*')):
        if source.is_dir(): continue
        if len(files) >= 2048: raise ValueError('Python stdlib count')
        relative = source.relative_to(raw)
        source = package_file(raw, source)
        files.append(copy_file(stage, source, relative))
        if source.suffix == '.so':
            closure.extend(stage_executable(stage, source, sysroot, 'python_extension', libraries,
                destination=relative, interpreter_required=False)['files'])
    if sum(item['bytes'] for item in files) > 48 * 1024 * 1024: raise ValueError('Python stdlib bytes')
    for leaf in ('sbk-edge-supervisor.py', 'sbk-edge-provision.py'):
        files.append(copy_file(stage, installed / 'libexec/sbk-edge' / leaf, 'lab/packaging/service/' + leaf))
    for leaf in ('runtime_polling_test.py', 'manager_polling_test.py', 'gateway_boot_test.py',
                 'gateway_permissions.py', 'gateway_time.py', 'gateway_catalog.py',
                  'gateway_update.py', 'gateway_ota_health.py', 'gateway_image_boot.py', 'gateway_rauc_health.py', 'gateway_rauc_recovery.py', 'gateway_rauc_no_effect.py'):
        files.append(copy_file(stage, REPO / 'tests/integration' / leaf, 'lab/tests/integration/' + leaf))
    files.append(copy_file(stage, REPO / 'tests/qemu/nb03_iec104_master.py', 'lab/tests/qemu/nb03_iec104_master.py'))
    for leaf in ('schneider-pm5300-v1.json', 'sungrow-sg33cx-v1.json', 'eh12-emu-v1.json'):
        files.append(copy_file(stage, REPO / 'configs/device-profiles' / leaf, 'lab/configs/device-profiles/' + leaf))
    files.append(copy_file(stage, REPO / 'tests/fixtures/config/site/site.json', 'lab/tests/fixtures/config/site/site.json'))
    hardware = output / 'gateway.hardware.json'
    document = json.loads((REPO / 'configs/lab/lab-2rs485-2eth.hardware.json').read_text())
    # Explicit LAB topology only; business code continues to read hardware.json.
    macs = {'eth_1': '52:54:00:ab:00:01', 'eth_2': '52:54:00:ab:00:02'}
    if {port['id'] for port in document['ethernet_ports']} != set(macs): raise ValueError('gateway LAB topology')
    for port in document['ethernet_ports']: port['match'] = {'mac_address': macs[port['id']]}
    hardware.write_text(json.dumps(document, indent=2) + '\n')
    files.append(copy_file(stage, hardware, 'lab/hardware.json'))
    simulators = {'gateway-key-tool': 'apps/runtime/sbk-edge-ipc-lab',
                  'gateway-rtu-simulator': 'libs/protocols/modbus/sbk-edge-dv01-rtu-lab',
                  'gateway-tcp-simulator': 'libs/protocols/modbus/sbk-edge-dv02-tcp-lab'}
    originals = {}
    for name, location in simulators.items():
        source = build / location
        target = output / name
        shutil.copyfile(source, target)
        tool_environment = dict(os.environ, LD_LIBRARY_PATH=str(build / 'toolchain/usr/lib/x86_64-linux-gnu'))
        subprocess.run([str(build / 'toolchain/usr/bin/aarch64-linux-gnu-strip'), str(target)], env=tool_environment, check=True, timeout=15)
        closure.extend(stage_executable(stage, target, sysroot, name, libraries)['files'])
        originals[name] = {'path': str(source), 'bytes': source.stat().st_size, 'sha256': sha(source)}
    # Unique destinations, with matching contents when Python extensions share libs.
    unique = {}
    for item in files + closure:
        previous = unique.get(item['destination'])
        if previous and (previous['sha256'], previous['bytes']) != (item['sha256'], item['bytes']): raise ValueError('runtime file conflict')
        unique[item['destination']] = {**item, 'mode': (stage / item['destination']).stat().st_mode & 0o777}
    if len(unique) > 2048 or sum(item['bytes'] for item in unique.values()) > 64 * 1024 * 1024: raise ValueError('gateway boot runtime budget')
    return {'format': 'sbk.edge.qemu.gateway-boot', 'version': 1, 'lab_only': True,
            'files': list(unique.values()), 'packages': policy['packages'], 'simulator_artifacts': originals}
