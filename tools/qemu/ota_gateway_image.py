"""Apply the measured stripped service package and per-slot kernel to LAB images."""
import json
from pathlib import Path
import shutil
import stat
from ota_uboot_lab import sha, boot_script, uimage_script

APPLICATIONS = {'runtime': 'bin/sbk-edge-runtime-service', 'manager': 'bin/sbk-edge-manager-config-lab', 'connector': 'bin/sbk-edge-connector', 'updater': 'bin/sbk-edge-update-lab'}


def package(path, runtime_sysroot):
    if path.is_symlink() or not stat.S_ISREG(path.stat().st_mode) or path.stat().st_size > 1024 * 1024: raise ValueError('gateway package metadata shape')
    metadata = json.loads(path.read_text())
    if metadata['format'] != 'sbk.edge.qemu-gateway-package' or type(metadata['version']) is not int or metadata['version'] not in (1, 2) or metadata['lab_only'] is not True or Path(metadata['runtime_sysroot']).resolve() != runtime_sysroot.resolve(): raise ValueError('gateway package format/runtime')
    declared = Path(metadata['stage']); root = declared.resolve(strict=True)
    if path.resolve().parent not in root.parents or declared.is_symlink(): raise ValueError('private package stage boundary')
    if {row['id']: row['path'] for row in metadata['applications']} != APPLICATIONS or len(metadata['applications']) != len(APPLICATIONS): raise ValueError('gateway application set')
    for item in metadata['closure']:
        relative = Path(item['destination']); source = root / relative
        if relative.is_absolute() or '..' in relative.parts or source.is_symlink() or source.resolve().parent not in [root / 'bin', root / 'lib'] or sha(source) != item['sha256'] or source.stat().st_size != item['bytes']: raise ValueError('gateway closure changed')
    for item in metadata['applications']:
        source = root / item['path']
        if sha(source) != item['sha256'] or source.stat().st_size != item['bytes']: raise ValueError('gateway app changed')
    if metadata['version'] == 1:
        if 'boot' in metadata: raise ValueError('gateway v1 boot runtime')
    else:
        boot = metadata['boot']
        if boot['format'] != 'sbk.edge.qemu.gateway-boot' or boot['version'] != 1 or boot['lab_only'] is not True or not 1 <= len(boot['files']) <= 2048: raise ValueError('gateway boot runtime shape')
        seen = set(); total = 0
        for item in boot['files']:
            relative = Path(item['destination']); source = root / relative
            if relative.is_absolute() or '..' in relative.parts or not relative.parts or relative.parts[0] not in ('bin', 'lib', 'usr', 'lab') or str(relative) in seen: raise ValueError('gateway boot runtime path')
            if source.is_symlink() or root not in source.resolve().parents or not source.is_file() or sha(source) != item['sha256'] or source.stat().st_size != item['bytes'] or item['mode'] not in (0o644, 0o755): raise ValueError('gateway boot runtime changed')
            seen.add(str(relative)); total += item['bytes']
        if total > 64 * 1024 * 1024: raise ValueError('gateway boot runtime bytes')
    return metadata


def stage(stage_root, metadata, kernel, release):
    source_root = Path(metadata['stage'])
    for item in metadata['closure']:
        source, destination = source_root / item['destination'], stage_root / item['destination']
        if destination.exists():
            if destination.is_symlink() or sha(destination) != item['sha256']: raise ValueError('conflicting gateway runtime closure')
        else:
            destination.parent.mkdir(mode=0o755, parents=True, exist_ok=True); destination.parent.chmod(0o755)
            shutil.copyfile(source, destination); destination.chmod(0o755)
    if metadata['version'] == 2:
        from ota_gateway_runtime import copy_file
        for item in metadata['boot']['files']:
            copy_file(stage_root, source_root / item['destination'], item['destination'], item['mode'])
        configuration = stage_root / 'etc/sbk-gateway-boot.json'
        configuration.write_text(json.dumps({'format': 'sbk.edge.qemu.gateway-boot', 'version': 1, 'lab_only': True}) + '\n'); configuration.chmod(0o444)
    boot = stage_root / 'boot'; boot.mkdir(mode=0o755); boot.chmod(0o755)
    shutil.copyfile(kernel, boot / 'Image'); (boot / 'Image').chmod(0o444)
    image = {'format': 'sbk.edge.qemu.slot-image', 'version': 1, 'layout': 'qemu-slot-kernel-v1',
        'kernel': {'path': 'boot/Image', 'bytes': kernel.stat().st_size, 'sha256': sha(kernel), 'release': release}, 'applications': metadata['applications']}
    manifest = stage_root / 'etc/sbk-image-integrity.json'; manifest.write_text(json.dumps(image, indent=2) + '\n'); manifest.chmod(0o400)
    return image


def paired_boot(stage_root, *, transient_scratch=False):
    image = stage_root / 'Image'
    if image.is_symlink() or not image.is_file(): raise ValueError('shared boot Image boundary')
    image.unlink()
    text = boot_script(paired_kernel=True, transient_scratch=transient_scratch); (stage_root / 'boot.scr').write_bytes(uimage_script(text))
    return text
