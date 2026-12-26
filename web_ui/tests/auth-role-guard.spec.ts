import { describe, expect, it, vi } from 'vitest'
import { mountAt, settle } from './helpers'
import { session } from '../src/stores/session'

// vue-router tự ghi vị trí cuộn (không phải dữ liệu của app); mọi khóa khác đều bị cấm.
function expectNoAppStorage() {
  expect(localStorage.length).toBe(0)
  expect(Object.keys(sessionStorage).filter((k) => k !== 'vue-router:scroll')).toEqual([])
  expect(JSON.stringify({ ...localStorage, ...sessionStorage })).not.toContain('secret-pass')
}

const network = { revision: 1, apply_state: 'applied', ethernet: [{ id: 'eth-1', role: 'wan', mode: 'dhcp', address: '', prefix: 24, gateway: '' }] }
const routes = {
  'GET /api/v2/network': { body: network },
  'GET /api/v1/vpn/status': { body: { ipsec: { state: 'down', child_sas: 0 }, cert_not_after_utc_ms: null, uplink: { active: null, failover_state: 'none' } } },
  'GET /api/v1/alarms/current': { body: { alarms: [{ id: 'a1', severity: 'warning', text: 'x', raised_utc_ms: 0, acked: false }] } }
}

describe('role guard', () => {
  it.each([
    ['viewer', true, true, true],
    ['operator', false, false, true],
    ['admin', false, false, false]
  ] as const)('%s: ack disabled=%s control disabled=%s network disabled=%s', async (role, ackOff, controlOff, netOff) => {
    const alarms = await mountAt('/alarms', { role, routes })
    expect(alarms.wrapper.get('[data-testid=alarm-ack]').attributes('disabled') !== undefined).toBe(ackOff)
    const control = await mountAt('/control', { role, routes })
    expect(control.wrapper.get('[data-testid=target]').attributes('disabled') !== undefined).toBe(controlOff)
    const net = await mountAt('/network', { role, routes })
    expect(net.wrapper.get('[data-testid=net-apply]').attributes('disabled') !== undefined).toBe(netOff)
    expect(net.wrapper.get('[data-testid=net-eth-1]').attributes('disabled') !== undefined).toBe(netOff)
  })

  it('401 clears the session and goes to /login', async () => {
    const { router } = await mountAt('/', { routes: { 'GET /api/v1/telemetry/snapshot': { status: 401 }, 'GET /api/v1/alarms/current': { status: 401 }, 'GET /api/v1/vpn/status': { status: 401 } } })
    await settle()
    expect(session.user).toBeNull()
    // Lazy route chunks resolve on a real macrotask, so wait for the navigation instead of flushing microtasks.
    await vi.waitFor(() => expect(router.currentRoute.value.name).toBe('login'))
  })

  it('redirects anonymous visitors to /login and keeps storage empty', async () => {
    const { router } = await mountAt('/ports', { role: null, routes: { 'GET /api/v1/auth/session': { status: 401 } } })
    expect(router.currentRoute.value.name).toBe('login')
        expectNoAppStorage()
  })

  it('does not write credentials to storage on login', async () => {
    const { wrapper } = await mountAt('/login', { role: null, routes: { 'POST /api/v1/auth/session': { body: { username: 'u', role: 'viewer' } }, 'GET /api/v1/auth/session': { status: 401 } } })
    await wrapper.get('[data-testid=username]').setValue('u')
    await wrapper.get('[data-testid=password]').setValue('secret-pass')
    await wrapper.get('form').trigger('submit')
    await settle()
    expect(session.user?.role).toBe('viewer')
        expectNoAppStorage()
    expect(location.href).not.toContain('secret-pass')
  })
})
