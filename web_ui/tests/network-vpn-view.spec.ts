import { describe, expect, it } from 'vitest'
import { mountAt, settle } from './helpers'
import { isIPv4, validateNetwork } from '../src/networkValidation'

const eth = (id: string, role: 'wan' | 'lan' = 'lan', over: object = {}) => ({ id, role, mode: 'static' as const, address: '192.168.1.2', prefix: 24, gateway: '', ...over })
const vpn = { ipsec: { state: 'established', child_sas: 2 }, cert_not_after_utc_ms: Date.UTC(2027, 0, 2), uplink: { active: 'eth-2', failover_state: 'failover' } }
const base = (put: object) => ({
  'GET /api/v2/network': { body: { revision: 7, apply_state: 'applied', ethernet: [eth('eth-1', 'wan'), eth('eth-2')] } },
  'GET /api/v1/vpn/status': { body: vpn },
  'PUT /api/v1/network': put as never
})

describe('network validation', () => {
  it('rejects bad IPv4, prefix, gateway and duplicate WAN', () => {
    expect(isIPv4('10.0.0.256')).toBe(false)
    expect(isIPv4('10.0.0.1')).toBe(true)
    const keys = validateNetwork([eth('a', 'wan', { address: '1.2.3' }), eth('b', 'wan', { prefix: 40, gateway: 'x' })]).map((i) => i.key)
    expect(keys).toEqual(expect.arrayContaining(['duplicateRole', 'invalidAddress', 'invalidPrefix', 'invalidGateway']))
  })
  it('blocks apply in the view while the form is invalid', async () => {
    const { wrapper } = await mountAt('/network', { routes: base({ body: {} }) })
    await wrapper.get('[data-testid=net-eth-2] [data-testid=address]').setValue('300.1.1.1')
    expect(wrapper.find('[data-testid=issue]').exists()).toBe(true)
    expect(wrapper.get('[data-testid=net-apply]').attributes('disabled')).toBeDefined()
  })
})

describe('apply flow', () => {
  it.each(['saved', 'applied', 'pending', 'failed'] as const)('confirms first, then shows %s', async (state) => {
    const { wrapper, calls } = await mountAt('/network', { routes: base({ body: { revision: 8, state, error: state === 'failed' ? 'rollback' : null } }) })
    await wrapper.get('[data-testid=net-apply]').trigger('click')
    expect(calls.filter((c) => c.method === 'PUT')).toHaveLength(0)
    await wrapper.get('[data-testid=confirm-ok]').trigger('click')
    await settle()
    expect((calls.find((c) => c.method === 'PUT')?.body as { revision: number }).revision).toBe(7)
    expect(wrapper.get('[data-testid=apply-state]').attributes('data-state')).toBe(state)
    expect(wrapper.find('[data-testid=apply-error]').exists()).toBe(state === 'failed')
  })
  it('shows a CAS conflict on 409', async () => {
    const { wrapper } = await mountAt('/network', { routes: base({ status: 409, body: { error: 'revision' } }) })
    await wrapper.get('[data-testid=net-apply]').trigger('click')
    await wrapper.get('[data-testid=confirm-ok]').trigger('click')
    await settle()
    expect(wrapper.find('[data-testid=conflict]').exists()).toBe(true)
  })
  it('shows IPsec state, certificate expiry and uplink failover', async () => {
    const { wrapper } = await mountAt('/network', { routes: base({ body: {} }) })
    // Text is now localised ("Established"); the raw backend value moved to data-state.
    expect(wrapper.get('[data-testid=ipsec-state]').attributes('data-state')).toBe('established')
    expect(wrapper.get('[data-testid=ipsec-state]').text()).toBe('Established')
    expect(wrapper.get('[data-testid=cert]').text()).toContain('2027-01-02')
    expect(wrapper.get('[data-testid=uplink]').text()).toContain('eth-2')
    expect(wrapper.get('[data-testid=uplink]').attributes('data-state')).toBe('failover')
    expect(wrapper.get('[data-testid=uplink]').text()).toContain('Failover')
  })
})
