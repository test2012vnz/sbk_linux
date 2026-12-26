import { describe, expect, it } from 'vitest'
import { mount, RouterLinkStub } from '@vue/test-utils'
import { alarmBody, EPOCH, mountAt, settle } from './helpers'
import PowerFlowCard from '../src/components/PowerFlowCard.vue'
import { createAppI18n } from '../src/i18n'
import type { TelemetryPoint } from '../src/api/types'

const pts = (over: Partial<Record<string, Partial<TelemetryPoint>>> = {}): TelemetryPoint[] => [
  { id: 'pv.power', group: 'pv', unit: 'kW', value: 42, quality: 'GOOD', age_ms: 100, ...over.pv },
  { id: 'pcc.power', group: 'pcc', unit: 'kW', value: 0, quality: 'STALE', age_ms: 20000, ...over.pcc },
  { id: 'load.power', group: 'load', unit: 'kW', value: null, quality: 'UNAVAILABLE', age_ms: null, ...over.load },
  { id: 'bess.soc', group: 'bess', unit: '%', value: 66, quality: 'BAD', age_ms: 10, ...over.bess }
]
const vpn = { ipsec: { state: 'established', child_sas: 2 }, cert_not_after_utc_ms: null, uplink: { active: 'eth-1', failover_state: 'primary' } }
const dashRoutes = (snapshot: () => TelemetryPoint[]) => ({
  'GET /api/v1/telemetry/snapshot': () => ({ body: { sampled_utc_ms: 1, points: snapshot() } }),
  'GET /api/v1/alarms/current': { body: alarmBody(null) },
  'GET /api/v1/vpn/status': { body: vpn }
})

describe('PowerFlowCard', () => {
  it('renders four nodes and never draws stale or unavailable data as 0 kW', () => {
    const w = mount(PowerFlowCard, { props: { points: pts() }, global: { plugins: [createAppI18n('en')], stubs: { RouterLink: RouterLinkStub } } })
    for (const k of ['pv', 'pcc', 'load', 'bess']) expect(w.find(`[data-testid=flow-${k}]`).exists()).toBe(true)
    const values = w.findAll('[data-testid=flow-value]').map((n) => n.text())
    expect(values).toEqual(['42 kW', '—', '—', '—'])
    expect(w.get('[data-testid=flow-pcc]').classes()).toContain('is-bad')
    expect(w.get('[data-testid=flow-pv]').classes()).not.toContain('is-bad')
    expect(w.text()).not.toContain('0 kW')
  })
  it('shows a dash for a group with no point at all', () => {
    const w = mount(PowerFlowCard, { props: { points: [] }, global: { plugins: [createAppI18n('en')], stubs: { RouterLink: RouterLinkStub } } })
    expect(w.findAll('[data-testid=flow-value]').map((n) => n.text())).toEqual(['—', '—', '—', '—'])
  })
})

describe('localisation', () => {
  it('translates states and point labels when switching vi <-> en', async () => {
    const { wrapper } = await mountAt('/', { routes: dashRoutes(() => pts()) })
    expect(wrapper.text()).toContain('PV Power')
    expect(wrapper.text()).toContain('Established')
    expect(wrapper.text()).toContain('Primary')
    await wrapper.get('[data-testid=lang]').setValue('vi')
    expect(wrapper.text()).toContain('Công suất PV')
    expect(wrapper.text()).toContain('Đã kết nối')
    expect(wrapper.text()).toContain('Chính')
    expect(wrapper.text()).not.toContain('established')
    expect(wrapper.get('[data-testid=page-title]').text()).toBe('Tổng quan')
  })
  it('translates port link and availability, and falls back to raw IDs for unknown points', async () => {
    const caps = { rs485: [], ethernet: [{ id: 'eth-1', availability: 'available', status_usable: true, carrier: 'up' }, { id: 'eth-2', availability: 'unavailable', status_usable: false, carrier: 'unknown' }] }
    const ports = await mountAt('/ports', { routes: { 'GET /api/v1/hardware/capabilities': { body: caps } } })
    await ports.wrapper.get('[data-testid=tab-ethernet]').trigger('click')
    await ports.wrapper.get('[data-testid=lang]').setValue('vi')
    const text = ports.wrapper.text()
    for (const s of ['Có tín hiệu', 'Chưa rõ', 'Khả dụng', 'Không khả dụng']) expect(text).toContain(s)
    expect(text).not.toMatch(/\bunknown\b/)
    const dash = await mountAt('/', { routes: dashRoutes(() => [{ id: 'grid.freq', group: 'pcc', unit: 'Hz', value: 50, quality: 'GOOD', age_ms: 1 }]) })
    expect(dash.wrapper.text()).toContain('grid.freq')
  })
})

describe('refresh button', () => {
  it('reloads dashboard data and shows the new values', async () => {
    let power = 10
    const { wrapper, calls } = await mountAt('/', { routes: dashRoutes(() => pts({ pv: { value: power } })) })
    expect(wrapper.get('[data-testid=group-pv] [data-testid=point-value]').text()).toBe('10 kW')
    const core = () => calls.filter((c) => !c.url.includes('/api/v1/history')).length
    const before = core()
    power = 77
    await wrapper.get('[data-testid=refresh]').trigger('click')
    await settle()
    expect(core()).toBe(before + 4) // telemetry, capabilities, alarms, VPN
    expect(wrapper.get('[data-testid=group-pv] [data-testid=point-value]').text()).toBe('77 kW')
  })
})
