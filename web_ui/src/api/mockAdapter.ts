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
    case 'GET /api/v1/alarms/current': return Promise.resolve(ok({ alarms: [] }))
    case 'GET /api/v1/history': return Promise.resolve(ok({ rows: [], next_cursor: null }))
    case 'GET /api/v1/ota/status': return Promise.resolve(ok({ state: 'idle', version: null, staged: false }))
    case 'GET /api/v1/support/sessions': return Promise.resolve(ok({ sessions: [] }))
    default: return Promise.resolve(ok({ error: 'mock_not_implemented' }, 404))
  }
}
