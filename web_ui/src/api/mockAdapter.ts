import type { Capabilities, NetworkConfig } from './types'

/** Chỉ được nạp khi VITE_USE_MOCK=true (xem main.ts) hoặc trong Vitest. Không bao giờ là fallback. */
type Json = unknown
const ok = (body: Json, status = 200) => new Response(JSON.stringify(body), { status, headers: { 'Content-Type': 'application/json' } })

export const mockCapabilities: Capabilities = {
  profile_id: 'mock-2rs485-2eth',
  rs485: [{ id: 'rs485-1', availability: 'available', status_usable: true }, { id: 'rs485-2', availability: 'available', status_usable: true }],
  ethernet: [{ id: 'eth-1', availability: 'available', status_usable: true, carrier: 'up' }, { id: 'eth-2', availability: 'available', status_usable: true, carrier: 'down' }],
  digital_inputs: [], digital_outputs: [], analog_inputs: [], can_buses: []
}
const network: NetworkConfig = {
  revision: 1, apply_state: 'applied',
  ethernet: [
    { id: 'eth-1', role: 'wan', mode: 'dhcp', address: '', prefix: 24, gateway: '' },
    { id: 'eth-2', role: 'lan', mode: 'static', address: '192.168.10.1', prefix: 24, gateway: '' }
  ]
}

export function mockFetch(input: string, init?: RequestInit): Promise<Response> {
  const method = init?.method ?? 'GET'
  const path = input.split('?')[0] ?? ''
  const key = `${method} ${path}`
  switch (key) {
    case 'GET /api/v1/auth/session': return Promise.resolve(ok({ authenticated: true, username: 'admin', role: 'admin' }))
    case 'POST /api/v1/auth/session': return Promise.resolve(ok({ authenticated: true, username: 'admin', role: 'admin' }))
    case 'DELETE /api/v1/auth/session': return Promise.resolve(new Response(null, { status: 204 }))
    case 'GET /api/v1/hardware/capabilities': return Promise.resolve(ok(mockCapabilities))
    case 'GET /api/v1/telemetry/snapshot':
      return Promise.resolve(ok({ sampled_utc_ms: Date.now(), points: [
        { id: 'pv.power', group: 'pv', unit: 'kW', value: 42.5, quality: 'GOOD', age_ms: 800 },
        { id: 'pcc.power', group: 'pcc', unit: 'kW', value: 12.1, quality: 'STALE', age_ms: 15000 },
        { id: 'load.power', group: 'load', unit: 'kW', value: null, quality: 'UNAVAILABLE', age_ms: null },
        { id: 'bess.soc', group: 'bess', unit: '%', value: 66, quality: 'GOOD', age_ms: 1200 }] }))
    case 'GET /api/v1/devices': return Promise.resolve(ok({ devices: [{ id: 'inv-1', bus_id: 'rs485-1', profile: 'inverter', poll_state: 'polling', quality: 'GOOD', age_ms: 700 }] }))
    case 'GET /api/v2/network': return Promise.resolve(ok(network))
    case 'GET /api/v1/vpn/status': return Promise.resolve(ok({ ipsec: { state: 'established', child_sas: 1 }, cert_not_after_utc_ms: Date.now() + 90 * 864e5, uplink: { active: 'eth-1', failover_state: 'primary' } }))
    case 'POST /api/v1/alarms/ack': return Promise.resolve(ok({ result: 'acknowledged' }))
    case 'GET /api/v1/alarms/current': return Promise.resolve(ok({ manager_epoch: '00112233445566778899aabbccddeeff', active: { rule_id: 1, rule_revision: '1', occurrence_id: '42', acknowledged: false }, can_ack: true, source_state: 'good', production_kw: 123.4, sample_age_ms: 100, sample_max_age_ms: 5000 }))
    case 'GET /api/v1/history': {
      // Chỉ chạy khi VITE_USE_MOCK=true: chuỗi công suất ngày mô phỏng (PV hình chuông, tải nền, lưới = tải - PV).
      const q = new URLSearchParams(input.split('?')[1] ?? '')
      const from = Number(q.get('from_utc_ms')), to = Number(q.get('to_utc_ms')), series = q.get('series') ?? ''
      const rows: { utc_ms: number; value: number; quality: 'GOOD' }[] = []
      for (let t = from; t < Math.min(to, from + 86400000) && rows.length < 96; t += 900000) {
        const h = (t - from) / 3600000, sun = Math.max(0, Math.sin(((h - 6) / 12) * Math.PI))
        const pv = 60 * sun, load = 25 + 10 * Math.sin((h / 24) * 2 * Math.PI * 2)
        const value = series === 'pv.power' ? pv : series === 'load.power' ? load : load - pv
        rows.push({ utc_ms: t, value: Math.round(value * 10) / 10, quality: 'GOOD' })
      }
      return Promise.resolve(ok({ rows, next_cursor: null }))
    }
    default: return mockRouterV1(method, path, init?.body)
  }
}

// --- WebApiRouter v1 (OP04, MX10, OP06/MX01, RL07): dữ liệu mô phỏng có trạng thái trong bộ nhớ, chỉ cho dev/test ---
const accounts = [
  { id: 'admin', role: 'admin', disabled: false, has_active_session: true },
  { id: 'operator1', role: 'operator', disabled: false, has_active_session: false },
  { id: 'viewer1', role: 'viewer', disabled: true, has_active_session: false }
]
let supports: { session_id: string; issued_by: string; support_actor: string; ticket_id: string; scopes: string[]; remaining_ttl_s: number; request_count: number }[] = []
const otaJob = { stage: 'deferred', job_id: 'job-mock-1', release_id: 'rel-2', target_version: '2.1.0', artifact_sha256: 'a'.repeat(64), artifact_bytes: 1048576, target_slot: 'B', active_slot: 'A', last_good_slot: 'A', progress_percent: 100, boot_attempts_used: 0, max_boot_attempts: 3, error_code: '', error_detail: '', revision: 4, stage_entered_at_ms: 1 }
function mockRouterV1(method: string, path: string, rawBody: unknown): Promise<Response> {
  const body = typeof rawBody === 'string' && rawBody ? (JSON.parse(rawBody) as Record<string, unknown>) : {}
  const r = (b: Json, s = 200) => Promise.resolve(ok(b, s))
  if (method === 'POST' && path === '/api/v1/auth/password') return r({ status: 'ok' })
  if (method === 'GET' && path === '/api/v1/auth/accounts') return r({ accounts, audit: [{ sequence: 1, kind: 'password_reset', actor: 'admin', target_user: 'operator1', zone: 'local_lan', detail: 'ok' }] })
  if (method === 'POST' && path === '/api/v1/auth/accounts/reset-password') return r({ status: 'ok' })
  if (method === 'POST' && path === '/api/v1/auth/accounts/state') {
    const a = accounts.find((x) => x.id === body.username)
    if (!a) return r({ error: 'not_found' }, 404)
    if (typeof body.disabled === 'boolean') a.disabled = body.disabled
    if (typeof body.role === 'string') a.role = body.role
    return r({ status: 'ok' })
  }
  if (method === 'POST' && path === '/api/v1/tls/validate') {
    const good = String(body.cert_pem ?? '').includes('BEGIN CERTIFICATE')
    return r({ valid: good, reason: good ? 'ok' : 'cert_parse_failed', subject: good ? 'CN=mock.local' : '', sha256_fingerprint_hex: good ? 'ab'.repeat(32) : '', not_before_epoch: 1700000000, not_after_epoch: 1900000000, key_bits: good ? 2048 : 0 }, good ? 200 : 400)
  }
  if (method === 'GET' && path === '/api/v1/support/sessions') return r({ active_support_sessions: supports, audit: [] })
  if (method === 'POST' && path === '/api/v1/support/sessions') {
    const id = 'sup-' + (supports.length + 1)
    supports.push({ session_id: id, issued_by: 'admin', support_actor: String(body.support_actor), ticket_id: String(body.ticket_id), scopes: (body.scopes as string[]) ?? [], remaining_ttl_s: Number(body.ttl_seconds ?? 3600), request_count: 0 })
    return r({ session_id: id, token: 'mock-one-time-token', ttl_seconds: Number(body.ttl_seconds ?? 3600) }, 201)
  }
  if (method === 'DELETE' && path.startsWith('/api/v1/support/sessions/')) {
    const id = decodeURIComponent(path.slice('/api/v1/support/sessions/'.length))
    const n = id === 'all' ? supports.length : supports.filter((s) => s.session_id === id).length
    if (n === 0) return r({ error: 'not_found' }, 404)
    supports = id === 'all' ? [] : supports.filter((s) => s.session_id !== id)
    return r({ revoked: n })
  }
  if (method === 'GET' && path === '/api/v1/commissioning/status') {
    return r({ hardware_profile_hash: 'hw-mock', binding_digest: 'd'.repeat(64), inventory_gate: 'passed', preflight_gate: 'passed', shadow_gate: 'pending', invalidation_reason: '', consecutive_good_cycles: 3, required_good_cycles: 10, control_enable_eligible: false, binding_count: 1, devices: [{ device_id: 'inv-1', preflight_passed: true, preflight_rtt_ms: 12, preflight_reason: '' }] })
  }
  if (method === 'POST' && path === '/api/v1/commissioning/bindings') return r({ binding_digest: 'e'.repeat(64), digest_changed: true, binding_count: Array.isArray(body.bindings) ? body.bindings.length : 0 })
  if (method === 'GET' && path === '/api/v1/commissioning/report') return r({ error: 'report_not_ready' }, 409)
  if (method === 'GET' && path === '/api/v1/ota/jobs') return r({ current_version: '2.0.0', last_good_version: '2.0.0', active_slot: 'A', inactive_slot: 'B', last_good_slot: 'A', candidate_version: '2.1.0', current_job: otaJob, recent_jobs: [] })
  if (method === 'POST' && path === '/api/v1/ota/jobs') return r({ status: 'accepted', accepted: true, idempotent_replay: false, reason: '', stage: 'offered', job_id: body.job_id, revision: 1 }, 201)
  if (method === 'POST' && /\/api\/v1\/ota\/jobs\/[^/]+\/(maintenance|cancel)$/.test(path)) return r({ status: 'ok', accepted: true, reason: '', stage: path.endsWith('cancel') ? 'cancelled' : 'installing', job_id: otaJob.job_id, revision: 5 })
  return r({ error: 'mock_not_implemented' }, 404)
}
