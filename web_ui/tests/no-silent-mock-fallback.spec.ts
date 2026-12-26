import { describe, expect, it } from 'vitest'
import { mountAt } from './helpers'
import { mockCapabilities } from '../src/api/mockAdapter'

const failures = [
  ['503', { status: 503, body: { error: 'down' } }],
  ['TypeError: Failed to fetch', { fail: new TypeError('Failed to fetch') }]
] as const

describe('no silent mock fallback', () => {
  it.each(failures)('Dashboard shows an error on %s and no mock data', async (_n, reply) => {
    const { wrapper } = await mountAt('/', { routes: { 'GET /api/v1/telemetry/snapshot': reply, 'GET /api/v1/alarms/current': reply, 'GET /api/v1/vpn/status': reply } })
    expect(wrapper.find('[data-testid=error-banner]').exists()).toBe(true)
    expect(wrapper.text()).not.toContain('pv.power')
    expect(wrapper.findAll('[data-testid=point-value]')).toHaveLength(0)
  })
  it.each(failures)('Ports shows an error on %s and no mock ports', async (_n, reply) => {
    const { wrapper } = await mountAt('/ports', { routes: { 'GET /api/v1/hardware/capabilities': reply } })
    expect(wrapper.find('[data-testid=error-banner]').exists()).toBe(true)
    expect(wrapper.findAll('[data-testid=port-card]')).toHaveLength(0)
    for (const p of mockCapabilities.rs485) expect(wrapper.text()).not.toContain(p.id)
  })
  it.each(failures)('Network shows an error on %s and no mock config', async (_n, reply) => {
    const { wrapper } = await mountAt('/network', { routes: { 'GET /api/v2/network': reply, 'GET /api/v1/vpn/status': reply } })
    expect(wrapper.find('[data-testid=error-banner]').exists()).toBe(true)
    expect(wrapper.find('[data-testid=net-apply]').exists()).toBe(false)
    expect(wrapper.text()).not.toContain('192.168.10.1')
  })
})
