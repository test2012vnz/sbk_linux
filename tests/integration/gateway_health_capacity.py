"""Read-only guest observer of actual health resources; never effect authority."""
import hashlib
import json
import os
from pathlib import Path
import stat

MARKER = Path('/etc/sbk-health-capacity.json')
ROLES = ('binding', 'intent', 'plan', 'receipt', 'outcome', 'good')
NO_MARKER = object()


def digest(raw):
    return hashlib.sha256(raw).hexdigest()


def hex_text(value, length):
    return type(value) is str and len(value) == length and set(value) <= set('0123456789abcdef')


def marker(owner_sha256):
    assert hex_text(owner_sha256, 64), 'health capacity Owner SHA'
    return {'format': 'sbk.edge.qemu.health-capacity-lab', 'version': 1,
            'owner_sha256': owner_sha256, 'production_admission': False}


def owner_version(generation, configured, owner_sha256):
    if configured is NO_MARKER:
        return 4 if generation else 1
    assert generation and configured == marker(owner_sha256), 'explicit signed health capacity marker'
    assert configured['production_admission'] is False and type(configured['version']) is int
    return 5


def identity(info):
    return [info.st_dev, info.st_ino]


def stamp(info):
    return (info.st_dev, info.st_ino, info.st_mode, info.st_uid, info.st_gid,
            info.st_nlink, info.st_size, info.st_mtime_ns, info.st_ctime_ns)


def protected(path, maximum, uid, *, empty=False, permissions=0o600):
    descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | os.O_CLOEXEC)
    try:
        before = os.fstat(descriptor)
        assert stat.S_ISREG(before.st_mode) and stat.S_IMODE(before.st_mode) == permissions
        assert before.st_uid == before.st_gid == uid and before.st_nlink == 1
        assert (0 if empty else 1) <= before.st_size <= maximum, 'bounded protected health resource'
        chunks = []; remaining = before.st_size
        while remaining:
            chunk = os.read(descriptor, min(remaining, 65536)); assert chunk, 'health resource short read'
            chunks.append(chunk); remaining -= len(chunk)
        assert stamp(os.fstat(descriptor)) == stamp(before) == stamp(os.lstat(path)), 'health resource changed'
        return b''.join(chunks), identity(before), before
    finally:
        os.close(descriptor)


def decode(raw):
    def unique(pairs):
        value = dict(pairs); assert len(value) == len(pairs), 'health observer duplicate JSON key'
        return value
    return json.loads(raw, object_pairs_hook=unique)


def configured_owner_version(generation):
    if not os.path.lexists(MARKER):
        return owner_version(generation, NO_MARKER, '')
    raw, _, _ = protected(MARKER, 2048, 0, permissions=0o444)
    descriptor = os.open('/bin/rauc-health-owner-lab', os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC)
    with os.fdopen(descriptor, 'rb') as stream:
        sha256 = hashlib.file_digest(stream, 'sha256').hexdigest()
    return owner_version(generation, decode(raw), sha256)


def observe(state, journal, generation, operation, revision, boot, *, uid=0):
    """Capture actual original inodes after native confirmation, without writes."""
    assert type(generation) is int and 0 < generation <= 0xffffffff
    assert type(revision) is int and revision > 0 and hex_text(operation, 32)
    directory = Path(state) / ('health-capacity-' + str(generation)); journal = Path(journal)
    actual_directory = os.lstat(directory)
    assert stat.S_ISDIR(actual_directory.st_mode) and stat.S_IMODE(actual_directory.st_mode) == 0o700
    assert actual_directory.st_uid == actual_directory.st_gid == uid
    final_raw, final_id, _ = protected(directory / 'manifest.json', 65536, uid)
    early_raw, _, _ = protected(directory / 'preallocation.json', 65536, uid)
    final, early = decode(final_raw), decode(early_raw)
    assert final['format'] == 'sbk.edge.qemu.health-capacity' and type(final['version']) is int and final['version'] == 2
    assert early['format'] == 'sbk.edge.qemu.health-preallocation' and type(early['version']) is int and early['version'] == 1
    assert final['preallocation_sha256'] == digest(early_raw) and final_id == early['manifest_file']
    assert final['directory'] == early['directory'] == identity(actual_directory)
    _, lock_id, _ = protected(directory / 'owner.lock', 0, uid, empty=True)
    _, journal_lock, _ = protected(journal / 'owner.lock', 0, uid, empty=True)
    assert final['lease'] == early['lease'] == lock_id
    assert final['journal'] == early['journal'] == identity(os.lstat(journal))
    assert final['journal_lease'] == early['journal_lease'] == journal_lock
    assert final['files'] == early['files'] and 1 <= len(final['files']) <= 4
    assert all(type(row) is list and len(row) == 6 for row in final['files'])
    assert final['scope']['generation'] == generation
    for leaf, key in [('intent', 'install_intent_sha256'), ('receipt', 'install_receipt_sha256')]:
        raw, _, _ = protected(journal / f'install-{generation}-{leaf}.json', 4096, uid)
        assert final['scope'][key] == digest(raw), 'health installed scope'
    found = []
    for index in range(len(final['files'])):
        path = directory / f's{index}-binding.json'
        if not os.path.lexists(path):
            continue
        raw, node, _ = protected(path, 16384, uid); binding = decode(raw)
        assert node == final['files'][index][0] and type(binding['index']) is int and binding['index'] == index
        assert binding['format'] == 'sbk.edge.qemu.health-capacity-binding' and type(binding['version']) is int and binding['version'] == 1
        assert binding['manifest_sha256'] == digest(final_raw)
        if binding['operation'] == operation:
            found.append((index, binding, node))
    assert len(found) == 1, 'one actual bound health session'
    index, binding, binding_id = found[0]
    paths = {'intent': journal / f'healthy-{operation}-intent.json',
             'plan': journal / f'health-plan-{operation}.json',
             'receipt': journal / f'healthy-{operation}-receipt.json',
             'good': journal / f'last-good-{generation}-{revision}.json'}
    nodes = {'binding': binding_id}; bodies = {}
    for role, path in paths.items():
        raw, node, _ = protected(path, 4096, uid); nodes[role] = node; bodies[role] = raw
        assert node == final['files'][index][ROLES.index(role)], 'health original ' + role + ' inode'
    intent, receipt, good = (decode(bodies[key]) for key in ('intent', 'receipt', 'good'))
    assert binding['intent'] == bodies['intent'].decode() and intent['operation'] == receipt['operation'] == good['operation'] == operation
    assert intent['boot'] == receipt['boot'] == good['boot'] == boot
    assert good['generation'] == generation and good['revision'] == revision
    raw, nodes['outcome'], info = protected(directory / f's{index}-outcome.reserve', 4096, uid, empty=True)
    assert not raw and info.st_blocks * 512 >= 4096 and nodes['outcome'] == final['files'][index][4]
    assert not os.path.lexists(directory / 'manifest.next') and not os.path.lexists(directory / 'preallocation.next')
    return {'generation': generation, 'operation': operation, 'revision': revision, 'boot': boot,
            'session': index, 'manifest_sha256': digest(final_raw), 'preallocation_sha256': digest(early_raw),
            'manifest_inode': final_id, 'files': nodes, 'actual_inode_observation': True}


def verify_event_order(events, generation, job, boot):
    names = ('uboot_generation_candidate_gate', 'uboot_generation_health_capacity_ready',
             'uboot_generation_target_disabled', 'uboot_generation_installed', 'uboot_generation_activated')
    positions = []
    for name in names:
        matching = [(i, row) for i, row in enumerate(events) if row.get('event') == name]
        assert len(matching) == 1, 'capacity event cardinality: ' + name
        positions.append(matching[0][0])
    assert positions == sorted(positions), 'capacity must precede disarm/install/activation'
    ready = events[positions[1]]
    assert ready['generation'] == generation and ready['job'] == job and ready['boot'] == boot
    assert ready['sessions'] == 4 and type(ready['sessions']) is int and ready['production_admission'] is False
    assert hex_text(ready['preallocation_sha256'], 64)
    return ready['preallocation_sha256']
