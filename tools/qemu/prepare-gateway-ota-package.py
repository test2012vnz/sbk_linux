#!/usr/bin/env python3
"""Install/strip four actual ARM services into a private, measured LAB package."""
import argparse
import json
import os
from pathlib import Path
import subprocess
from ota_probe_package import stage_executable, arm64, sha

REPO = Path(__file__).resolve().parents[2]
APPLICATIONS = {'runtime': 'sbk-edge-runtime-service', 'manager': 'sbk-edge-manager-config-lab', 'connector': 'sbk-edge-connector', 'updater': 'sbk-edge-update-lab'}


def prepare(build, sysroot, output, rtu_deb, gateway_boot_packages=None):
    output = output.resolve()
    if Path('/var/tmp') not in output.parents or output.exists(): raise ValueError('fresh private package output required')
    output.mkdir(mode=0o700); install = output / 'installed'; environment = dict(os.environ)
    environment['LD_LIBRARY_PATH'] = str(build / 'toolchain/usr/lib/x86_64-linux-gnu')
    for component in ['RuntimeService', 'GatewayDevelopment', 'Connector', 'UpdateDevelopment']:
        with (output / ('install-' + component + '.log')).open('xb') as log:
            subprocess.run(['cmake', '--install', str(build), '--prefix', str(install), '--strip', '--component', component], env=environment, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=60)
    extra = {}; dependencies = []
    if rtu_deb:
        locked = json.loads((REPO / 'dependencies.lock.json').read_text())['dependencies']['qemu_modbus_runtime']; expected = locked['sha256']
        if rtu_deb.is_symlink() or not rtu_deb.is_file() or rtu_deb.stat().st_size != locked['bytes'] or sha(rtu_deb) != expected: raise ValueError('locked libmodbus runtime package')
        rtu = output / 'rtu'; rtu.mkdir(mode=0o700)
        subprocess.run(['dpkg-deb', '-x', str(rtu_deb), str(rtu)], check=True, timeout=30)
        library = (rtu / 'usr/lib/aarch64-linux-gnu/libmodbus.so.5').resolve(strict=True)
        if rtu not in library.parents or not arm64(library): raise ValueError('libmodbus ABI/path')
        extra['libmodbus.so.5'] = library
        dependencies.append({'package_sha256': expected, 'path': str(library), 'sha256': sha(library)})
    stage = output / 'stage'; stage.mkdir(mode=0o700); (stage / 'bin').mkdir(mode=0o755)
    applications, closure, original = [], [], {}
    locations = {'runtime': 'sbk-edge-runtime-service', 'manager': 'tests/sbk-edge-manager-config-lab', 'connector': 'apps/connector/sbk-edge-connector', 'updater': 'apps/update-agent/sbk-edge-update-lab'}
    for identity, name in APPLICATIONS.items():
        executable = install / 'bin' / name
        built = build / locations[identity]; original[identity] = {'path': str(built), 'bytes': built.stat().st_size, 'sha256': sha(built)}
        record = stage_executable(stage, executable, sysroot, name, extra)
        closure.extend(record['files']); applications.append({'id': identity, 'path': 'bin/' + name, 'bytes': executable.stat().st_size, 'sha256': sha(executable)})
    result = {'format': 'sbk.edge.qemu-gateway-package', 'version': 1, 'lab_only': True, 'stage': str(stage), 'applications': applications, 'closure': closure, 'dependencies': dependencies, 'runtime_sysroot': str(sysroot.resolve()), 'build_artifacts': original}
    if gateway_boot_packages is not None:
        from ota_gateway_runtime import prepare as prepare_runtime
        result['boot'] = prepare_runtime(stage, output, gateway_boot_packages, sysroot, build, install, extra)
        result['version'] = 2
    (output / 'gateway-package.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({'applications': applications, 'installed_bytes': sum(item['bytes'] for item in applications)}), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ['build', 'runtime-sysroot', 'output']: parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--rtu-deb', type=Path)
    parser.add_argument('--gateway-boot-packages', type=Path, help='Explicit LAB Python/runtime and four-service startup')
    args = parser.parse_args(); os.umask(0o077); prepare(args.build.resolve(), args.runtime_sysroot.resolve(), args.output, args.rtu_deb, args.gateway_boot_packages)
