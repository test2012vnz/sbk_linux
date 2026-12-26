import { describe, expect, it } from 'vitest'
import { mountAt, settle } from './helpers'
import { normalizeCapabilities } from '../src/api/client'

const port = (id: string, usable = true) => ({ id, availability: usable ? 'available' : 'unavailable', status_usable: usable })
const profile = (rs: number, eth: number, extra = 0) => ({
  rs485: Array.from({ length: rs }, (_, i) => port(`rs485-${i + 1}`)),
  ethernet: Array.from({ length: eth }, (_, i) => port(`eth-${i + 1}`)),
  digital_inputs: Array.from({ length: extra }, (_, i) => port(`di-${i + 1}`)),
  digital_outputs: Array.from({ length: extra }, (_, i) => port(`do-${i + 1}`)),
  analog_inputs: Array.from({ length: extra }, (_, i) => port(`ai-${i + 1}`)),
  can_buses: Array.from({ length: extra ? 1 : 0 }, (_, i) => port(`can-${i + 1}`))
})

describe('PL10 ports from capabilities', () => {
  it.each([
    ['1 RS485 + 1 Eth', 1, 1, 0],
    ['2 RS485 + 2 Eth', 2, 2, 0],
    ['3 RS485 + 4 Eth + DI/DO/AI/CAN', 3, 4, 2]
  ])('renders profile %s without hard-coded counts', async (_name, rs, eth, extra) => {
    const { wrapper } = await mountAt('/ports', { routes: { 'GET /api/v1/hardware/capabilities': { body: profile(rs, eth, extra) } } })
    expect(wrapper.get('[data-testid=tab-rs485]').text()).toContain(`(${rs})`)
    expect(wrapper.get('[data-testid=tab-ethernet]').text()).toContain(`(${eth})`)
    expect(wrapper.findAll('[data-testid=port-card]')).toHaveLength(rs)
    await wrapper.get('[data-testid=tab-ethernet]').trigger('click')
    const ids = wrapper.findAll('[data-testid=port-card]').map((c) => c.attributes('data-port-id'))
    expect(ids).toEqual(Array.from({ length: eth }, (_, i) => `eth-${i + 1}`))
    if (extra) {
      await wrapper.get('[data-testid=tab-digital_inputs]').trigger('click')
      expect(wrapper.findAll('[data-testid=port-card]')).toHaveLength(extra)
      await wrapper.get('[data-testid=tab-can_buses]').trigger('click')
      expect(wrapper.findAll('[data-testid=port-card]')).toHaveLength(1)
    } else {
      await wrapper.get('[data-testid=tab-can_buses]').trigger('click')
      expect(wrapper.find('[data-testid=empty]').exists()).toBe(true)
    }
  })

  it('shows unavailable or stale ports as not usable', async () => {
    const body = { ...profile(2, 1), rs485: [port('rs485-1'), port('rs485-2', false)] }
    const { wrapper } = await mountAt('/ports', { routes: { 'GET /api/v1/hardware/capabilities': { body } } })
    await settle()
    const flags = wrapper.findAll('[data-testid=port-usable]').map((b) => b.classes().includes('q-good'))
    expect(flags).toEqual([true, false])
  })

  it('adapts the Manager snapshot.ports shape by kind', () => {
    const caps = normalizeCapabilities({ state: 'snapshot', snapshot: { profile: { id: 'p3' }, ports: [
      { kind: 'rs485', id: 'a', availability: 'available', status_usable: true },
      { kind: 'ethernet', id: 'b', availability: 'unavailable', status_usable: false, carrier: 'down' }] } })
    expect(caps.rs485.map((p) => p.id)).toEqual(['a'])
    expect(caps.ethernet[0]?.status_usable).toBe(false)
    expect(caps.profile_id).toBe('p3')
  })
})
