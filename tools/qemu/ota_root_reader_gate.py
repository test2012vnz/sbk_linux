"""Bind actual Root reader observations to the measured images of this LAB run."""
import re


def verify(prepared, events):
    expected = prepared.get('root_readers')
    if not prepared.get('health_owner') or type(expected) is not dict or set(expected) != {'A', 'B'}:
        raise ValueError('actual Root reader source metadata required')
    pairs = [r for r in events if r['event'] == 'uboot_paired_image']
    gates = [r for r in events if r['event'] == 'uboot_root_reader_gate']
    installs = [r for r in events if r['event'] == 'uboot_signed_install']
    if not pairs or len(gates) != len(pairs) or len(installs) != 1:
        raise ValueError('Root reader gate/preflight count')
    images = {'A': installs[0]['active_sha256'], 'B': installs[0]['candidate_sha256']}
    required = {'event', 'version', 'boot', 'slot', 'decision', 'readers', 'inventory_sha256',
                'entries', 'before_journal_mutation', 'production_admission'}
    previous = -1
    for pair, gate in zip(pairs, gates):
        if set(gate) != required or type(gate['version']) is not int or gate['version'] != 1:
            raise ValueError('Root reader gate format')
        at = next(i for i, row in enumerate(events) if row is gate)
        pair_at = next(i for i, row in enumerate(events) if row is pair)
        if not previous < pair_at < at or (gate['boot'], gate['slot']) != (pair['boot'].replace('-', ''), pair['slot']):
            raise ValueError('Root reader gate order/context')
        previous = at
        if (type(gate['boot']) is not str or not re.fullmatch('[0-9a-f]{32}', gate['boot'])
                or gate['slot'] not in ('A', 'B') or gate['decision'] != 'compatible' or gate['before_journal_mutation'] is not True
                or gate['production_admission'] is not False or type(gate['entries']) is not int or not 1 <= gate['entries'] <= 256
                or type(gate['inventory_sha256']) is not str or not re.fullmatch('[0-9a-f]{64}', gate['inventory_sha256'])):
            raise ValueError('Root reader gate decision/inventory')
        rows = gate['readers']
        if type(rows) is not list or len(rows) != 2 or [r.get('slot') for r in rows] != ['A', 'B']:
            raise ValueError('Root reader actual pair')
        for row in rows:
            if set(row) != {'slot', 'image_sha256', 'helper_sha256', 'note_sha256'}:
                raise ValueError('Root reader observation fields')
            identity = row['slot']; measured = expected[identity]
            if (row['image_sha256'] != images[identity] or row['helper_sha256'] != measured['helper']['sha256']
                    or row['note_sha256'] != measured['note_sha256']):
                raise ValueError('Root reader actual image/helper/note binding')
    for index, row in enumerate(events):
        if row['event'] not in ('uboot_health_owner_started', 'uboot_health_retention'):
            continue
        before = [gate for gate in gates if gate['boot'] == row['boot'] and next(i for i, value in enumerate(events) if value is gate) < index]
        if not before:
            raise ValueError('Root journal owner/retention before reader gate')
    return {'native_root_reader_gate_verified': True, 'root_reader_gates': gates,
            'scope': 'actual installed A/B health-owner gate; signed-candidate install gate still open'}
