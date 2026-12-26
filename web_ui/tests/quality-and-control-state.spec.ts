import { describe, expect, it } from 'vitest'
import { alarmBody, EPOCH, mountAt, settle } from './helpers'
import { formatPoint } from '../src/format'

const points = [
  { id: 'pv.power', group: 'pv', unit: 'kW', value: 42, quality: 'GOOD', age_ms: 500 },
  { id: 'pcc.power', group: 'pcc', unit: 'kW', value: 0, quality: 'STALE', age_ms: 20000 },
  { id: 'load.power', group: 'load', unit: 'kW', value: 7, quality: 'BAD', age_ms: 900 },
  { id: 'bess.soc', group: 'bess', unit: '%', value: null, quality: 'UNAVAILABLE', age_ms: null }
]

describe('quality display', () => {
  it('shows a number only for GOOD points and never turns bad data into 0', async () => {
    const { wrapper } = await mountAt('/', { routes: {
      'GET /api/v1/telemetry/snapshot': { body: { sampled_utc_ms: 1, points } },
      'GET /api/v1/alarms/current': { body: alarmBody(null) },
      'GET /api/v1/vpn/status': { body: { ipsec: { state: 'down', child_sas: 0 }, cert_not_after_utc_ms: null, uplink: { active: null, failover_state: 'none' } } } } })
    expect(wrapper.findAll('[data-testid=point-value]').map((n) => n.text())).toEqual(['42 kW', '—', '—', '—'])
    expect(wrapper.findAll('[data-testid=quality]').map((n) => n.text().split(' ')[0])).toEqual(['STALE', 'BAD', 'UNAVAILABLE']) // GOOD không hiện badge (KPI phẳng)
    expect(wrapper.get('[data-testid=group-pcc]').text()).toContain('age 20s')
    expect(wrapper.get('[data-testid=group-pcc]').text()).not.toContain('0 kW')
  })
  it('formatPoint treats NaN and null as unavailable', () => {
    expect(formatPoint({ value: Number.NaN, quality: 'GOOD', unit: 'kW' })).toBe('—')
    expect(formatPoint({ value: null, quality: 'GOOD', unit: 'kW' })).toBe('—')
  })
})

describe('control command stages', () => {
  const stages = { accepted: 'done', dispatched: 'done', readback_verified: 'pending', effect_observed: 'unknown' }
  it('asks for confirmation first, then shows the four stages separately', async () => {
    const { wrapper, calls } = await mountAt('/control', { role: 'operator', routes: { 'POST /api/v1/control/intents': { body: { id: 'i1', stages } } } })
    await wrapper.get('[data-testid=target]').setValue('inv-1')
    await wrapper.get('[data-testid=setpoint]').setValue('12.5')
    await wrapper.get('form').trigger('submit')
    expect(wrapper.find('[data-testid=confirm-dialog]').exists()).toBe(true)
    expect(calls.filter((c) => c.method === 'POST')).toHaveLength(0)
    await wrapper.get('[data-testid=confirm-ok]').trigger('click')
    await settle()
    expect(calls.find((c) => c.method === 'POST')?.body).toEqual({ target: 'inv-1', setpoint_kw: 12.5 })
    const state = (s: string) => wrapper.get(`[data-testid=stage-${s}]`).attributes('data-state')
    expect([state('accepted'), state('dispatched'), state('readback_verified'), state('effect_observed')]).toEqual(['done', 'done', 'pending', 'unknown'])
  })
  it('cancel in the dialog sends nothing', async () => {
    const { wrapper, calls } = await mountAt('/control', { role: 'admin', routes: {} })
    await wrapper.get('[data-testid=target]').setValue('inv-1')
    await wrapper.get('[data-testid=setpoint]').setValue('1')
    await wrapper.get('form').trigger('submit')
    await wrapper.get('[data-testid=confirm-cancel]').trigger('click')
    expect(calls.filter((c) => c.method !== 'GET')).toHaveLength(0) // shell polling is GET only
  })
})
