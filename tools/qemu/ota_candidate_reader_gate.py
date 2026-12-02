"""Verify observations of the real guest gate; never grants install authority."""
import hashlib
import json
import re

SELECTORS = ('badca', 'tampered', 'missing', 'binding', 'unsupported', 'legacy', 'valid')
REQUEST = {'format', 'version', 'operation', 'selector', 'boot', 'policy_sha256', 'active_sha256',
           'bundle_sha256', 'bundle_bytes', 'issued_monotonic_ms', 'issued_boottime_ms', 'deadline_ms'}
PROOF = {'format', 'version', 'operation', 'selector', 'boot', 'reader_pid', 'request_sha256', 'active_sha256',
         'bundle_sha256', 'expected_image_sha256', 'image_sha256', 'decision', 'stage', 'signature_verified',
         'image_verified', 'metadata_bound', 'inventory_sha256', 'current_helper_sha256', 'candidate_helper_sha256',
         'current_note_sha256', 'candidate_note_sha256', 'namespace_private', 'mappings_restored', 'candidate_executed',
         'sampled_monotonic_ms', 'assessment', 'actual_writers_declared'}


def require(value, why):
    if not value: raise ValueError('candidate reader: ' + why)


def hexadecimal(value, length=64):
    return type(value) is str and re.fullmatch('[0-9a-f]{' + str(length) + '}', value) is not None and any(c != '0' for c in value)


def verify(prepared, policy, events):
    require(prepared.get('candidate_reader_gate') is True and type(policy['version']) is int and policy['version'] == 3
            and policy['reader_gate'] is True, 'explicit policy3 gate')
    gates = [r for r in events if r['event'] == 'uboot_candidate_reader_gate']
    dispatch = [r for r in events if r['event'] == 'uboot_candidate_reader_dispatch']
    activation = [r for r in events if r['event'] == 'uboot_root_activation_reader_gate']
    installs = [r for r in events if r['event'] == 'uboot_signed_install']
    trials = [r for r in events if r['event'] == 'uboot_installed_trial']
    require(len(gates) == 7 and len(dispatch) == len(activation) == len(installs) == 1 and trials, 'gate cardinality')
    install = installs[0]; operation, boot = install['operation'], install['boot']
    require(hexadecimal(operation, 32) and re.fullmatch('[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}', boot)
            and install['version'] == 2 and type(install['version']) is int, 'install identity/receipt2')
    images = {r['name']: r for r in prepared['disks']}
    active, inactive = images['A']['initial_sha256'], images['B']['initial_sha256']
    require(install['active_sha256'] == active and install['candidate_sha256'] == policy['image_sha256'], 'installed bytes')
    position = lambda value: next(i for i, row in enumerate(events) if row is value)
    require([r['request']['selector'] for r in gates] == list(SELECTORS)
            and position(gates[-1]) < position(dispatch[0]) < position(install) < position(activation[0]) < position(trials[0]), 'gate/write/activation order')
    previous, pids, unchanged = -1, set(), None
    for which, gate in zip(SELECTORS, gates, strict=True):
        expected_fields = {'event', 'request', 'proof', 'reader_quiesced', 'production_admission'}
        if which != 'valid': expected_fields |= {'inactive_sha256', 'nor_sha256', 'inventory_sha256', 'persistent_unchanged'}
        require(set(gate) == expected_fields and gate['reader_quiesced'] is True and gate['production_admission'] is False, 'quiescent event')
        q, proof = gate['request'], gate['proof']
        require(set(q) == REQUEST and set(proof) == PROOF and q['format'] == 'sbk.edge.qemu.candidate-reader-request'
                and type(q['version']) is int and q['version'] == 1, 'closed request/proof fields')
        require((q['operation'], q['boot'], q['active_sha256']) == (operation, boot, active)
                and q['policy_sha256'] == prepared['install_policy_sha256'], 'request current policy scope')
        measured = prepared['candidate_reader_bundles'][which]
        require(q['bundle_sha256'] == measured['sha256'] == policy['reader_bundles'][which]
                and type(q['bundle_bytes']) is int and q['bundle_bytes'] == measured['bytes'] and 4096 < q['bundle_bytes'] <= 256 * 1024 * 1024, 'actual bundle binding')
        for field in ('issued_monotonic_ms', 'issued_boottime_ms', 'deadline_ms'):
            require(type(q[field]) is int and 0 <= q[field] <= (2**63 - 1) // 4, 'request clock type')
        require(q['issued_monotonic_ms'] >= previous and q['issued_boottime_ms'] >= q['issued_monotonic_ms']
                and q['deadline_ms'] == q['issued_monotonic_ms'] + 90000, 'original request clock')
        expected_image = policy['reader_denials'].get(which, policy['image_sha256'])
        require(proof['format'] == 'sbk.edge.qemu.candidate-reader-result' and type(proof['version']) is int and proof['version'] == 1
                and type(proof['reader_pid']) is int and 1 < proof['reader_pid'] <= 2**31 - 1 and proof['reader_pid'] not in pids, 'reader result identity')
        pids.add(proof['reader_pid'])
        for field in ('operation', 'selector', 'boot', 'active_sha256', 'bundle_sha256'):
            require(proof[field] == q[field], 'result/request binding')
        canonical = json.dumps(q, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()
        require(proof['request_sha256'] == hashlib.sha256(canonical).hexdigest() and proof['expected_image_sha256'] == expected_image, 'request and image digest')
        require(proof['namespace_private'] is True and proof['mappings_restored'] is True and proof['candidate_executed'] is False, 'namespace/cleanup/nonexecution')
        stage = 'accepted' if which == 'valid' else 'bundle' if which in ('badca', 'tampered') else 'policy' if which == 'unsupported' else 'reader'
        signature, image, metadata = stage != 'bundle', stage not in ('bundle', 'image'), stage in ('policy', 'accepted')
        require(proof['stage'] == stage and proof['decision'] == ('compatible' if which == 'valid' else 'denied')
                and proof['signature_verified'] is signature and proof['image_verified'] is image and proof['metadata_bound'] is metadata, 'denial stage/verification')
        require(proof['image_sha256'] == (expected_image if image else None), 'actual signed image')
        if metadata:
            candidate = prepared['candidate_reader_fixtures']['unsupported'] if which == 'unsupported' else prepared['root_readers']['B']
            current = prepared['root_readers']['A']
            require(proof['current_helper_sha256'] == current['helper']['sha256'] and proof['current_note_sha256'] == current['note_sha256']
                    and proof['candidate_helper_sha256'] == candidate['helper']['sha256'] and proof['candidate_note_sha256'] == candidate['note_sha256'], 'actual ELF/helper/note binding')
            require(hexadecimal(proof['inventory_sha256']) and proof['assessment'] == ('incompatible' if which == 'unsupported' else 'compatible')
                    and proof['actual_writers_declared'] is (which == 'valid'), 'actual writer/reader floor')
        else:
            require(all(proof[key] is None for key in ('current_helper_sha256', 'candidate_helper_sha256', 'current_note_sha256', 'candidate_note_sha256', 'inventory_sha256', 'actual_writers_declared'))
                    and proof['assessment'] == 'not_evaluated', 'no unverified source claim')
        sampled = proof['sampled_monotonic_ms']
        require(type(sampled) is int and q['issued_monotonic_ms'] <= sampled < q['deadline_ms'], 'result original deadline')
        previous = sampled
        if which != 'valid':
            require(gate['persistent_unchanged'] is True and gate['inactive_sha256'] == inactive and hexadecimal(gate['nor_sha256'])
                    and hexadecimal(gate['inventory_sha256']), 'denial persistent-state proof')
            actual = gate['inactive_sha256'], gate['nor_sha256'], gate['inventory_sha256']
            if unchanged is None: unchanged = actual
            require(actual == unchanged, 'negative batch changed persistent state')
    accepted, sent = gates[-1], dispatch[0]
    require(set(sent) == {'event', 'operation', 'boot', 'bundle_sha256', 'sampled_monotonic_ms', 'deadline_ms', 'reader_quiesced', 'production_admission'}
            and (sent['operation'], sent['boot'], sent['bundle_sha256']) == (operation, boot, policy['reader_bundles']['valid'])
            and type(sent['sampled_monotonic_ms']) is int and type(sent['deadline_ms']) is int
            and accepted['proof']['sampled_monotonic_ms'] <= sent['sampled_monotonic_ms'] < sent['deadline_ms'] == accepted['request']['deadline_ms']
            and sent['reader_quiesced'] is True and sent['production_admission'] is False, 'dispatch original admission')
    fresh = activation[0]
    require(set(fresh) == {'event', 'version', 'boot', 'slot', 'install_operation', 'inventory_sha256', 'readers', 'assessment', 'actual_writers_declared', 'rollback_slot', 'production_admission'}
            and type(fresh['version']) is int and fresh['version'] == 1 and fresh['boot'] == boot and fresh['slot'] == fresh['rollback_slot'] == 'A'
            and fresh['install_operation'] == operation and hexadecimal(fresh['inventory_sha256']) and fresh['assessment'] == 'compatible'
            and fresh['actual_writers_declared'] is True and fresh['production_admission'] is False, 'fresh activation gate')
    require(type(fresh['readers']) is list and [r['slot'] for r in fresh['readers']] == ['A', 'B'], 'actual activation pair')
    for row in fresh['readers']:
        slot = row['slot']; measured = prepared['root_readers'][slot]
        require(set(row) == {'slot', 'image_sha256', 'helper_sha256', 'note_sha256'} and row['image_sha256'] == (active if slot == 'A' else policy['image_sha256'])
                and row['helper_sha256'] == measured['helper']['sha256'] and row['note_sha256'] == measured['note_sha256'], 'activation image/ELF/note binding')
    return {'signed_candidate_reader_gate_verified': True, 'candidate_reader_gates': gates,
            'scope': 'actual signed candidate/install/activation and installed Root reader LAB; repeated and production OTA open',
            'candidate_reader_dispatch': sent, 'activation_root_reader_gate_verified': True,
            'activation_root_reader_gate': fresh, 'candidate_helper_executed': False,
            'candidate_denial_state_scope': 'guest full B/NOR/inventory observations per fixture; terminal disks independently audited'}
