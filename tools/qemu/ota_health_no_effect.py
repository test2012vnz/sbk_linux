"""Verify all no-effect extra owners/probes, then common per-boot health invariants."""
import hashlib
import json
from ota_health_trial import verify_native_health_trial


def require(value, why):
    if not value: raise ValueError('native no-effect: ' + why)


def canonical_sha(value):
    raw = json.dumps(value, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode() + b'\n'
    return hashlib.sha256(raw).hexdigest()


def verify_no_effect(prepared, policy, first, cold, mode, gateway):
    require(mode == 'fallback' and prepared.get('health_owner') and not prepared.get('health_recovery'), 'explicit isolated mode')
    events = first['events'] + cold['events']
    select = lambda name: [row for row in events if row['event'] == name]
    boots = select('uboot_signed_install_boot'); require([r['slot'] for r in boots] == ['A','B','A','A'], 'actual fallback/cold sequence')
    boot = boots[1]['boot']; compact = lambda value: value.replace('-', '')
    starts, pairs = select('uboot_health_owner_started'), select('uboot_paired_image')
    require(len(starts) == 6 and len(pairs) == 8, 'all successful owner launches and both rejected native constructors')
    grouped = {row['boot']: [r for r in starts if r['boot'] == compact(row['boot'])] for row in boots}
    require([len(grouped[row['boot']]) for row in boots] == [1,3,1,1], 'per-boot launch counts')
    require([len([p for p in pairs if p['boot'] == row['boot']]) for row in boots] == [1,5,1,1], 'per-boot native preflights')
    b = grouped[boot]
    require(len({r['job'] for r in b}) == len({r['native_admission_sha256'] for r in b}) == 1, 'original native job/admission retained')
    require(len({r['updater_pid'] for r in b}) == 3, 'actual main PIDs changed')
    resumes, denied = select('uboot_health_no_effect_resume'), select('uboot_health_no_effect_denial')
    expiry, cuts = select('uboot_health_precommit_expired'), select('uboot_health_no_effect_cut')
    snapshots, proofs = select('uboot_health_no_effect_snapshot'), select('uboot_health_no_effect_verified')
    require(len(resumes) == len(denied) == 2 and len(expiry) == len(cuts) == len(snapshots) == len(proofs) == 1, 'fault/recovery/probe cardinality')
    expiry, cut, snap, proof = expiry[0], cuts[0], snapshots[0], proofs[0]
    op = proof['operation']; intent, outcome = snap['intent'], snap['outcome']
    require(proof['boot'] == snap['boot'] == intent['boot'] == outcome['boot'] == boot, 'record boot')
    require({row['operation'] for row in [*resumes,*denied,expiry,cut,snap,proof,intent,outcome]} == {op}, 'operation identity')
    require(intent['version'] == 4 and intent['action'] == 'rauc-healthy-B' and outcome['version'] == 1 and outcome['outcome'] == 'unchanged_observed', 'distinct unsuccessful outcome')
    require(intent['format'] == 'sbk.edge.nor-guard-lab-intent' and outcome['format'] == 'sbk.edge.nor-guard-lab-no-effect', 'record types')
    require(canonical_sha(intent) == snap['sha256']['intent'] == outcome['intent_sha256'] and canonical_sha(outcome) == snap['sha256']['outcome'], 'raw canonical checksums')
    require(intent['before'] == snap['raw_nor_sha256'] == outcome['observed_sha256'] == expiry['before'] == cut['observed_sha256'] == proof['before_resume_nor_sha256'], 'exact original sector unchanged')
    require(intent['after'] != intent['before'] and outcome['child_quiesced'] is True and outcome['no_regrant'] is True and outcome['completion_ack_used'] is False and outcome['production_admission'] is False, 'no false success/ACK authority')
    require(expiry['issued_ms'] == intent['issued_monotonic_ms'] <= expiry['validated_ms'] < intent['deadline_ms'] == expiry['deadline_ms'] <= expiry['expired_ms'], 'grant valid then original expiry')
    require(0 < intent['deadline_ms'] - intent['issued_monotonic_ms'] <= 500 and expiry['grant_dispatches'] == cut['grant_dispatches'] == 1, 'main500ms grant count')
    require(cut['writer_exit'] != 0 and cut['child_quiesced'] is True and cut['outcome_published'] is False, 'actual writer denied/quiesced before owner exit')
    q = json.loads(intent['context']['request']); admission = json.loads(intent['context']['admission'])
    require(q['version'] == admission['version'] == 1 and q['method'] == 'confirm' and q['operation'] == op and q['binding'] == admission['observation']['binding'], 'original v1 request/admission')
    require(q['binding']['job'] == proof['job'] == b[0]['job'] and q['boot'] == compact(boot) and q['binding']['slot'] == 'B' and
        intent['context']['requester']['pid'] == proof['old_updater_pid'] == b[0]['updater_pid'] and
        intent['context']['native_admission_sha256'] == b[0]['native_admission_sha256'], 'actual main/native admission scope')
    require([r['updater_pid'] for r in resumes] == proof['new_updater_pids'] == [r['updater_pid'] for r in b[1:]], 'two actual resumes')
    require(all(r['boot'] == compact(boot) and r['origin_updater_pid'] == b[0]['updater_pid'] and r['job'] == b[0]['job'] and
        r['physical_dispatches_this_process'] == 0 and r['no_regrant'] is True and r['response_version'] == 2 and
        r['intent_sha256'] == outcome['intent_sha256'] and r['observed_sha256'] == intent['before'] for r in resumes), 'fresh readback, no physical regrant')
    require({r['probe'] for r in denied} == {'intent_hash','conflicting_receipt'} and all(r['boot'] == boot and r['before_main_launch'] is True and r['physical_regrant'] is False and r['raw_nor_sha256'] == intent['before'] for r in denied), 'both bad constructors fail closed')
    require(proof['same_boot_resumes'] == 2 and proof['new_main_confirm_calls'] == 0 and proof['physical_regrant'] is False and proof['core_intent_unchanged'] is True and proof['partial_staging_injected'] is True, 'stable terminal/journal after partial staging')
    observations = select('uboot_gateway_health'); require(len(observations) == 4, 'one gateway result per boot')
    unconfirmed = observations[1]['native_confirmation']; status = unconfirmed['main_status']
    require(unconfirmed['confirmed'] is False and unconfirmed['resumed'] is True and status['phase'] == 8 and status['journal_phase'] == 2 and status['confirm_calls'] == 0 and status['operation'] == op, 'main terminal is not healthy confirmation')
    gc = [r for r in select('uboot_health_gc_manifest') if r['transaction']['version'] == 2]
    require(len(gc) == 1 and gc[0]['boot'] == compact(boots[2]['boot']), 'next-boot outcome GC2')
    tx = gc[0]['transaction']; require(gc[0]['sha256'] == canonical_sha(tx), 'durable GC2 manifest checksum')
    entries = {r['name']: r for r in tx['files']}
    for leaf in ('intent','outcome'):
        entry = entries['healthy-' + op + '-' + leaf + '.json']
        require(entry['boot'] == boot and entry['operation'] == op and entry['sha256'] == snap['sha256'][leaf], 'GC2 exact original pair')
    # Extra evidence stays in the report. Common invariants use only the final
    # live owner/native preflight for each boot, never rewritten fault outcomes.
    final_starts = {key: value[-1] for key,value in grouped.items()}
    final_pairs = {row['boot']: [p for p in pairs if p['boot'] == row['boot']][-1] for row in boots}
    selected = {id(r) for r in [*final_starts.values(),*final_pairs.values()]}
    def common(value):
        return {**value, 'events':[r for r in value['events'] if r['event'] not in ('uboot_health_owner_started','uboot_paired_image') or id(r) in selected]}
    report = verify_native_health_trial(prepared,policy,common(first),common(cold),mode,gateway,negative_fault='precommit_expired')
    report.update(native_no_effect_recovery_verified=True, no_effect=proof, no_effect_snapshot=snap,
        no_effect_resumes=resumes,no_effect_denials=denied,no_effect_expiry=expiry,no_effect_cut=cut,
        all_owner_starts=starts,all_paired_images=pairs,outcome_gc_manifest=gc[0])
    if 'root_readers' in prepared:
        from ota_root_reader_gate import verify
        report.update(verify(prepared,events))
    return report
