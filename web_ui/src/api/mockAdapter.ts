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
  const path = input.split('?')[0]
  const key = `${method} ${path}`
  switch (key) {
    case 'GET /api/v1/auth/session': return Promise.resolve(ok({ username: 'admin', role: 'admin' }))
    case 'POST /api/v1/auth/session': return Promise.resolve(ok({ username: 'admin', role: 'admin' }))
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
    case 'GET /api/v1/alarms/current': return Promise.resolve(ok({ alarms: [{ id: 'mock-1', severity: 'warning', text: 'Mẫu: PV inverter mất liên lạc (dữ liệu mô phỏng)', raised_utc_ms: Date.now() - 600000, acked: false }] }))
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
    case 'GET /api/v1/ota/status': return Promise.resolve(ok({ state: 'idle', version: null, staged: false }))
    case 'GET /api/v1/support/sessions': return Promise.resolve(ok({ sessions: [] }))
    default: return Promise.resolve(ok({ error: 'mock_not_implemented' }, 404))
  }
}
