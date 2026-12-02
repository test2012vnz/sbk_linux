"""Signed-candidate negative fixtures; mutate only the fresh private B staging tree."""
import json
from pathlib import Path
import shutil
from ota_probe_package import arm64, sha
from ota_root_readers import measure

LEGACY_SHA256 = '1022599a5addc57fe9ec78510c98eb41015bb283ec45589fadd6fd4e4ab86d88'


def reader_fixtures(output, stage, limited, legacy, rebuild, size):
    if stage.resolve(strict=True) != output.resolve(strict=True) / 'stages/B' or stage.is_symlink():
        raise ValueError('candidate fixture staging boundary')
    limited, legacy = Path(limited).resolve(strict=True), Path(legacy).resolve(strict=True)
    if not arm64(limited) or not arm64(legacy) or sha(legacy) != LEGACY_SHA256:
        raise ValueError('measured limited reader and genuine historical ARM64 helper required')
    helper, metadata, release = (stage / name for name in
        ('bin/rauc-health-owner-lab', 'etc/sbk-root-reader.json', 'etc/sbk-release'))
    original, original_metadata, original_release = helper.read_bytes(), metadata.read_bytes(), release.read_bytes()
    normal = measure(helper)
    images, declarations = {}, {}
    for which in ('missing', 'binding', 'unsupported', 'legacy'):
        try:
            release.write_text('candidate-u3d5a\n')
            if which == 'missing':
                metadata.unlink()
            else:
                value = json.loads(original_metadata)
                if which == 'binding':
                    value['helper']['sha256'] = 'f' * 64
                elif which == 'unsupported':
                    shutil.copyfile(limited, helper); helper.chmod(0o755)
                    value = measure(helper)
                    expected = json.loads(json.dumps(normal['support']))
                    item = next(row for row in expected['formats'] if row['id'] == 'sbk.edge.native-health-gc')
                    item['read'] = item['write'] = {'min': 1, 'max': 1}
                    if value['support'] != expected:
                        raise ValueError('limited fixture must differ only in GC1 ceiling')
                    declarations[which] = value
                else:
                    shutil.copyfile(legacy, helper); helper.chmod(0o755)
                    value['helper'].update(bytes=helper.stat().st_size, sha256=sha(helper))
                    # Intentionally retain the current note assertion: actual old ELF
                    # has no declaration. The guest must reject the actual ELF.
                    declarations[which] = {'helper_sha256': sha(helper), 'historical': True}
                metadata.chmod(0o600); metadata.write_text(json.dumps(value, indent=2) + '\n'); metadata.chmod(0o444)
            images[which] = rebuild(output, 'candidate-' + which, stage, size)
        finally:
            helper.write_bytes(original); helper.chmod(0o755)
            if metadata.exists(): metadata.chmod(0o600)
            metadata.write_bytes(original_metadata); metadata.chmod(0o444)
            release.write_bytes(original_release)
    if measure(helper) != normal:
        raise ValueError('candidate fixture restoration failed')
    return images, declarations
