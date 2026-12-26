import { describe, expect, it } from 'vitest'
import { alarmBody, EPOCH, mountAt, settle, type Handler } from './helpers'

const base: Record<string, Handler> = {
  'GET /api/v1/alarms/current': { body: alarmBody(null) },
  'GET /api/v1/vpn/status': { body: { ipsec: { state: 'down', child_sas: 0 }, cert_not_after_utc_ms: null, uplink: { active: null, failover_state: 'none' } } }
}
const accounts = { accounts: [{ id: 'admin', role: 'admin', disabled: false, has_active_session: true }, { id: 'op1', role: 'operator', disabled: false, has_active_session: false }], audit: [] }
const click = async (w: { get: (s: string) => { trigger: (e: string) => Promise<void> } }, id: string) => { await w.get(`[data-testid=${id}]`).trigger('click'); await settle() }
const submitForm = async (w: { get: (s: string) => { trigger: (e: string) => Promise<void> } }, id: string) => { await w.get('[data-testid='+id+']').trigger('submit'); await settle() }
const storageDump = () => JSON.stringify([Object.entries(window.localStorage), Object.entries(window.sessionStorage)])
const bodyText = (v: unknown) => JSON.stringify(v ?? null)

describe('OP04 accounts and TLS', () => {
  it('admin sees accounts, gets 409 last_active_admin_protected, validates TLS and clears key_pem', async () => {
    const { wrapper, calls } = await mountAt('/system', { routes: { ...base,
      'GET /api/v1/auth/accounts': { body: accounts },
      'POST /api/v1/auth/accounts/state': { status: 409, body: { error: 'last_active_admin_protected' } },
      'POST /api/v1/tls/validate': (_u, init) => String(init?.body).includes('BAD')
        ? { status: 400, body: { valid: false, reason: 'key_mismatch', subject: '', sha256_fingerprint_hex: '', not_before_epoch: 0, not_after_epoch: 0, key_bits: 0 } }
        : { body: { valid: true, reason: 'ok', subject: 'CN=x', sha256_fingerprint_hex: 'ab', not_before_epoch: 1, not_after_epoch: 2, key_bits: 2048 } } } })
    expect(wrapper.findAll('[data-testid^=acct-row-]')).toHaveLength(2)
    await click(wrapper, 'acct-toggle-admin'); await click(wrapper, 'confirm-ok')
    expect(calls.find((c) => c.url === '/api/v1/auth/accounts/state')?.body).toEqual({ username: 'admin', disabled: true })
    expect(wrapper.get('[data-testid=error-banner]').text()).toContain('last active admin')
    await wrapper.get('[data-testid=tls-cert]').setValue('CERT'); await wrapper.get('[data-testid=tls-key]').setValue('KEY')
    await submitForm(wrapper, 'tls-card')
    expect(wrapper.get('[data-testid=tls-valid]').text()).toBe('Valid')
    expect((wrapper.get('[data-testid=tls-key]').element as HTMLTextAreaElement).value).toBe('')
    await wrapper.get('[data-testid=tls-cert]').setValue('CERT'); await wrapper.get('[data-testid=tls-key]').setValue('BAD')
    await submitForm(wrapper, 'tls-card')
    expect(wrapper.get('[data-testid=tls-reason]').text()).toBe('key_mismatch')
    expect(wrapper.get('[data-testid=tls-valid]').text()).toBe('Invalid')
    expect(storageDump()).not.toMatch(/KEY|BAD/)
  })
  it('viewer has no admin controls and no account request is sent', async () => {
    const { wrapper, calls } = await mountAt('/system', { role: 'viewer', routes: base })
    expect(wrapper.find('[data-testid=admin-locked]').exists()).toBe(true)
    expect(wrapper.find('[data-testid=accounts-card]').exists()).toBe(false)
    expect(wrapper.find('[data-testid=tls-card]').exists()).toBe(false)
    expect(calls.some((c) => c.url === '/api/v1/auth/accounts')).toBe(false)
  })
  it('password change sends the contract field names and clears the inputs', async () => {
    const { wrapper, calls } = await mountAt('/system', { routes: { ...base, 'GET /api/v1/auth/accounts': { body: accounts }, 'POST /api/v1/auth/password': { body: { status: 'ok' } } } })
    await wrapper.get('[data-testid=pw-current]').setValue('old'); await wrapper.get('[data-testid=pw-next]').setValue('new')
    await submitForm(wrapper, 'pw-form')
    expect(calls.find((c) => c.url === '/api/v1/auth/password')?.body).toEqual({ current_password: 'old', new_password: 'new' })
    expect((wrapper.get('[data-testid=pw-next]').element as HTMLInputElement).value).toBe('')
  })
})

describe('MX10 support sessions', () => {
  it('creates a session with a one-time token, hides it, and revokes via ConfirmDialog', async () => {
    const row = { session_id: 's1', issued_by: 'admin', support_actor: 'eng', ticket_id: 'T-1', scopes: ['read'], remaining_ttl_s: 100, request_count: 0 }
    const { wrapper, calls } = await mountAt('/support', { routes: { ...base,
      'GET /api/v1/support/sessions': { body: { active_support_sessions: [row], audit: [] } },
      'POST /api/v1/support/sessions': { status: 201, body: { session_id: 's1', token: 'SECRET-TOKEN', ttl_seconds: 600 } },
      'DELETE /api/v1/support/sessions/s1': { body: { revoked: 1 } } } })
    await wrapper.get('[data-testid=support-actor]').setValue('eng'); await wrapper.get('[data-testid=support-ticket]').setValue('T-1')
    await submitForm(wrapper, 'support-form')
    expect(wrapper.get('[data-testid=support-token]').text()).toBe('SECRET-TOKEN')
    expect(calls.find((c) => c.method === 'POST' && c.url === '/api/v1/support/sessions')?.body).toEqual({ support_actor: 'eng', ticket_id: 'T-1', scopes: ['read'], ttl_seconds: 3600 })
    expect(storageDump()).not.toContain('SECRET-TOKEN')
    await click(wrapper, 'support-token-hide')
    expect(wrapper.find('[data-testid=support-token-box]').exists()).toBe(false)
    await click(wrapper, 'support-revoke-s1')
    expect(calls.some((c) => c.method === 'DELETE')).toBe(false)
    await click(wrapper, 'confirm-ok')
    expect(calls.some((c) => c.method === 'DELETE' && c.url === '/api/v1/support/sessions/s1')).toBe(true)
  })
})

const status = (over: object = {}) => ({ hardware_profile_hash: 'hw', binding_digest: 'd'.repeat(64), inventory_gate: 'passed', preflight_gate: 'passed', shadow_gate: 'pending', invalidation_reason: 'binding_changed', consecutive_good_cycles: 3, required_good_cycles: 10, control_enable_eligible: false, binding_count: 1, devices: [{ device_id: 'inv-1', preflight_passed: true, preflight_rtt_ms: 5, preflight_reason: '' }], ...over })

describe('OP06 / MX01 commissioning', () => {
  it('shows gates and invalidation, 409 report_not_ready, then report_sha256 when eligible', async () => {
    let eligible = false
    const { wrapper } = await mountAt('/commissioning', { routes: { ...base,
      'GET /api/v1/commissioning/status': () => ({ body: status({ control_enable_eligible: eligible }) }),
      'GET /api/v1/commissioning/report': () => eligible
        ? { body: { schema_version: 1, report_id: 'rpt-1', site_id: 's', generated_at_utc: 't', hardware_profile_hash: 'hw', binding_digest: 'd', control_enable_eligible: true, gates: {}, devices: [{ device_id: 'inv-1', role: 'pv_inverter', profile_id: 'p', transport: 'rs485', bus_id: 'rs485-1', unit_id: 1, rated_kw: 50 }], report_sha256: 'f'.repeat(64) } }
        : { status: 409, body: { error: 'report_not_ready' } } } })
    expect(wrapper.get('[data-testid=gate-shadow]').text()).toContain('3 / 10')
    expect(wrapper.get('[data-testid=invalidation]').text()).toContain('binding_changed')
    expect(wrapper.get('[data-testid=eligible]').text()).toBe('Not yet eligible to enable control')
    await click(wrapper, 'report-load')
    expect(wrapper.find('[data-testid=report-not-ready]').exists()).toBe(true)
    eligible = true
    await click(wrapper, 'report-load')
    expect(wrapper.find('[data-testid=report-not-ready]').exists()).toBe(false)
    expect(wrapper.get('[data-testid=report-sha]').text()).toBe('f'.repeat(64))
    expect(wrapper.get('[data-testid=report-device]').text()).toContain('pv_inverter')
  })
})

const job = (stage: string) => ({ stage, job_id: 'j1', release_id: 'r', target_version: '2.1.0', artifact_sha256: 'a'.repeat(64), artifact_bytes: 10, target_slot: 'B', active_slot: 'A', last_good_slot: 'A', progress_percent: 100, boot_attempts_used: 0, max_boot_attempts: 3, error_code: '', error_detail: '', revision: 1, stage_entered_at_ms: 1 })
const otaBody = (stage: string) => ({ current_version: '2.0.0', last_good_version: '1.9.0', active_slot: 'A', inactive_slot: 'B', last_good_slot: 'A', candidate_version: '2.1.0', current_job: job(stage), recent_jobs: [job('reported')] })

describe('RL07 OTA jobs', () => {
  it('cancel is enabled at deferred and locked at installing; 409 maintenance shows deferred', async () => {
    let stage = 'deferred'
    const { wrapper, calls } = await mountAt('/ota', { routes: { ...base,
      'GET /api/v1/ota/jobs': () => ({ body: otaBody(stage) }),
      'POST /api/v1/ota/jobs/j1/maintenance': { status: 409, body: { status: 'deferred', accepted: false, reason: 'maintenance_denied', stage: 'deferred', job_id: 'j1', revision: 2 } } } })
    expect(wrapper.get('[data-testid=ota-current]').text()).toBe('2.0.0')
    expect(wrapper.get('[data-testid=ota-stage]').text()).toBe('deferred')
    expect((wrapper.get('[data-testid=ota-cancel]').element as HTMLButtonElement).disabled).toBe(false)
    await click(wrapper, 'ota-maintenance'); await click(wrapper, 'confirm-ok')
    expect(wrapper.get('[data-testid=ota-result]').text()).toContain('deferred')
    expect(calls.find((c) => c.url.endsWith('/maintenance'))?.body).toEqual({})
    stage = 'installing'
    await wrapper.get('[data-testid=ota-form]').trigger('submit'); await settle()
    const refreshed = await mountAt('/ota', { routes: { ...base, 'GET /api/v1/ota/jobs': { body: otaBody('installing') } } })
    expect((refreshed.wrapper.get('[data-testid=ota-cancel]').element as HTMLButtonElement).disabled).toBe(true)
    expect(refreshed.wrapper.find('[data-testid=ota-cancel-note]').exists()).toBe(true)
  })
  it('submitOtaJob never sends a source key', async () => {
    const { wrapper, calls } = await mountAt('/ota', { routes: { ...base, 'GET /api/v1/ota/jobs': { body: otaBody('reported') }, 'POST /api/v1/ota/jobs': { status: 201, body: { status: 'accepted', accepted: true, stage: 'offered', job_id: 'n1' } } } })
    for (const [id, v] of [['ota-job-id', 'n1'], ['ota-idem', 'k1'], ['ota-release', 'r2'], ['ota-version', '2.2.0'], ['ota-sha', 'b'.repeat(64)], ['ota-bytes', '99']]) await wrapper.get(`[data-testid=${id}]`).setValue(v)
    await wrapper.get('[data-testid=ota-form]').trigger('submit'); await settle()
    const sent = calls.find((c) => c.method === 'POST' && c.url === '/api/v1/ota/jobs')
    expect(sent).toBeTruthy()
    expect(bodyText(sent?.body)).not.toContain('source')
    expect(sent?.body).toMatchObject({ job_id: 'n1', artifact_bytes: 99 })
  })
})

describe('SettingsView sub-tabs', () => {
  it('switches across 5 sub-tabs without duplicating PageHeader', async () => {
    const { wrapper } = await mountAt('/settings', { routes: { ...base,
      'GET /api/v1/auth/accounts': { body: accounts }, 'GET /api/v1/support/sessions': { body: { active_support_sessions: [], audit: [] } },
      'GET /api/v1/commissioning/status': { body: status() }, 'GET /api/v1/ota/jobs': { body: otaBody('deferred') }, 'GET /api/v2/network': { body: { revision: 1, ethernet: [], apply_state: 'applied' } } } })
    for (const t of ['system', 'network', 'support', 'commissioning', 'ota']) {
      await click(wrapper, `tab-${t}`)
      expect(wrapper.find('.page-header').exists()).toBe(false)
      expect(wrapper.get(`[data-testid=tab-${t}]`).attributes('aria-selected')).toBe('true')
    }
    expect(wrapper.find('[data-testid=ota-slots]').exists()).toBe(true)
  })
})

describe('503 service unavailable', () => {
  it('commissioning and ota_jobs show an explicit error and never fall back to mock data', async () => {
    const c = await mountAt('/commissioning', { routes: { ...base, 'GET /api/v1/commissioning/status': { status: 503, body: { error: 'service_unavailable' } } } })
    expect(c.wrapper.get('[data-testid=error-banner]').text()).toContain('503')
    expect(c.wrapper.get('[data-testid=error-code]').text()).toContain('Service unavailable')
    expect(c.wrapper.find('[data-testid=gate-inventory]').exists()).toBe(false)
    const o = await mountAt('/ota', { routes: { ...base, 'GET /api/v1/ota/jobs': { status: 503, body: { error: 'service_unavailable' } } } })
    expect(o.wrapper.get('[data-testid=error-banner]').text()).toContain('503')
    expect(o.wrapper.find('[data-testid=ota-slots]').exists()).toBe(false)
  })
})

describe('commissioning bindings form', () => {
  const fill = async (w: Awaited<ReturnType<typeof mountAt>>['wrapper'], device: string) => {
    await click(w, 'bind-add')
    for (const [id, v] of [['bind-device', device], ['bind-profile', 'sungrow-sg'], ['bind-version', '1.0'], ['bind-bus', 'rs485-1'], ['bind-unit', '3'], ['bind-kw', '50']]) await w.get(`[data-testid=${id}]`).setValue(v)
    await w.get('[data-testid=bind-role]').setValue('pv_inverter')
  }
  it('admin saves an RS485 binding via ConfirmDialog, sees the new digest and re-reads status', async () => {
    let digest = 'd'.repeat(64)
    const { wrapper, calls } = await mountAt('/commissioning', { routes: { ...base,
      'GET /api/v1/commissioning/status': () => ({ body: status({ binding_digest: digest, invalidation_reason: digest.startsWith('e') ? 'binding_changed' : '' }) }),
      'POST /api/v1/commissioning/bindings': () => { digest = 'e'.repeat(64); return { body: { status: 'ok', binding_digest: digest, digest_changed: true, binding_count: 1 } } } } })
    expect((wrapper.get('[data-testid=bind-hash]').element as HTMLInputElement).value).toBe('hw')
    await fill(wrapper, 'inv-9')
    await wrapper.get('[data-testid=bind-form]').trigger('submit'); await settle()
    expect(calls.some((c) => c.method === 'POST')).toBe(false)
    const before = calls.filter((c) => c.url === '/api/v1/commissioning/status').length
    await click(wrapper, 'confirm-ok')
    expect(calls.find((c) => c.method === 'POST' && c.url === '/api/v1/commissioning/bindings')?.body).toEqual({ hardware_profile_hash: 'hw', bindings: [{ device_id: 'inv-9', role: 'pv_inverter', profile_id: 'sungrow-sg', profile_version: '1.0', transport: 'rs485', unit_id: 3, rated_kw: 50, bus_id: 'rs485-1' }] })
    expect(wrapper.get('[data-testid=bind-new-digest]').text()).toBe('e'.repeat(64))
    expect(calls.filter((c) => c.url === '/api/v1/commissioning/status').length).toBe(before + 1)
    expect(wrapper.get('[data-testid=invalidation]').text()).toContain('binding_changed')
  })
  it('shows reason and detail for 409 duplicate_device_id', async () => {
    const { wrapper } = await mountAt('/commissioning', { routes: { ...base, 'GET /api/v1/commissioning/status': { body: status() },
      'POST /api/v1/commissioning/bindings': { status: 409, body: { error: 'binding_rejected', reason: 'duplicate_device_id', detail: 'inv-9' } } } })
    await fill(wrapper, 'inv-9')
    await wrapper.get('[data-testid=bind-form]').trigger('submit'); await settle(); await click(wrapper, 'confirm-ok')
    expect(wrapper.get('[data-testid=bind-reason]').text()).toBe('duplicate_device_id')
    expect(wrapper.get('[data-testid=bind-error]').text()).toContain('409')
    expect(wrapper.get('[data-testid=bind-error]').text()).toContain('inv-9')
  })
  it('modbus_tcp rows send host/port and viewer/operator cannot save', async () => {
    const tcp = await mountAt('/commissioning', { routes: { ...base, 'GET /api/v1/commissioning/status': { body: status() }, 'POST /api/v1/commissioning/bindings': { body: { status: 'ok', binding_digest: 'x', digest_changed: false, binding_count: 1 } } } })
    await click(tcp.wrapper, 'bind-add')
    await tcp.wrapper.get('[data-testid=bind-transport]').setValue('modbus_tcp')
    expect(tcp.wrapper.find('[data-testid=bind-bus]').exists()).toBe(false)
    for (const [id, v] of [['bind-device', 'm1'], ['bind-profile', 'p'], ['bind-version', '1'], ['bind-host', '10.0.0.5'], ['bind-port', '502']]) await tcp.wrapper.get(`[data-testid=${id}]`).setValue(v)
    await tcp.wrapper.get('[data-testid=bind-form]').trigger('submit'); await settle(); await click(tcp.wrapper, 'confirm-ok')
    expect(tcp.calls.find((c) => c.method === 'POST')?.body).toMatchObject({ bindings: [{ transport: 'modbus_tcp', host: '10.0.0.5', port: 502 }] })
    expect(JSON.stringify(tcp.calls.find((c) => c.method === 'POST')?.body)).not.toContain('bus_id')
    for (const role of ['viewer', 'operator'] as const) {
      const v = await mountAt('/commissioning', { role, routes: { ...base, 'GET /api/v1/commissioning/status': { body: status() } } })
      expect(v.wrapper.find('[data-testid=bind-form]').exists()).toBe(false)
      expect(v.wrapper.find('[data-testid=bind-save]').exists()).toBe(false)
      expect(v.wrapper.find('[data-testid=admin-locked]').exists()).toBe(true)
    }
  })
})
