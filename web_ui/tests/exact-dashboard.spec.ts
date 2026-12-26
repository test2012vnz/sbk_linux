import { describe, expect, it } from 'vitest'
import { mount, RouterLinkStub } from '@vue/test-utils'
import { alarmBody, EPOCH, mountAt, settle } from './helpers'
import PowerFlowCard from '../src/components/PowerFlowCard.vue'
import { createAppI18n } from '../src/i18n'
import type { TelemetryPoint } from '../src/api/types'

const good = (over: Partial<Record<string, Partial<TelemetryPoint>>> = {}): TelemetryPoint[] => [
  { id: 'pv.power', group: 'pv', unit: 'kW', value: 40, quality: 'GOOD', age_ms: 100, ...over.pv },
  { id: 'pcc.power', group: 'pcc', unit: 'kW', value: 10, quality: 'GOOD', age_ms: 100, ...over.pcc },
  { id: 'load.power', group: 'load', unit: 'kW', value: 50, quality: 'GOOD', age_ms: 100, ...over.load },
  { id: 'bess.power', group: 'bess', unit: 'kW', value: 0, quality: 'GOOD', age_ms: 100, ...over.bess },
  { id: 'bess.soc', group: 'bess', unit: '%', value: 66, quality: 'GOOD', age_ms: 100 }
]
const card = (points: TelemetryPoint[]) => mount(PowerFlowCard, { props: { points }, global: { plugins: [createAppI18n('en')], stubs: { RouterLink: RouterLinkStub } } })
const vpn = { ipsec: { state: 'established', child_sas: 2 }, cert_not_after_utc_ms: null, uplink: { active: 'eth-1', failover_state: 'primary' } }
const alarm = { rule_id: 7, rule_revision: '3', occurrence_id: '42', acknowledged: false }
const routes = (alarms: unknown[], history: unknown = { rows: [], next_cursor: null }) => ({
  'GET /api/v1/telemetry/snapshot': { body: { sampled_utc_ms: 1, points: good() } },
  'GET /api/v1/capabilities': { body: { rs485: [], ethernet: [] } },
  'GET /api/v1/alarms/current': { body: alarmBody(alarms[0] as Parameters<typeof alarmBody>[0] ?? null) },
  'GET /api/v1/vpn/status': { body: vpn },
  'GET /api/v1/history': { body: history },
  'POST /api/v1/alarms/ack': { status: 204 }
})

describe('power flow 3D | 2D', () => {
  it('defaults to 3D, switches to 2D and expands', async () => {
    const w = card(good())
    expect(w.get('[data-testid=power-flow]').attributes('data-hg-view')).toBe('3d')
    expect(w.get('[data-testid=view-3d]').attributes('aria-pressed')).toBe('true')
    expect(w.get('[data-testid=dia-3d]').attributes('style') ?? '').not.toContain('display: none')
    expect(w.find('svg.dia').exists()).toBe(true)
    await w.get('[data-testid=view-2d]').trigger('click')
    expect(w.get('[data-testid=power-flow]').attributes('data-hg-view')).toBe('2d')
    expect(w.get('[data-testid=dia-3d]').attributes('style')).toContain('display: none')
    const ex = w.get('[data-testid=dia-expand]')
    expect(ex.attributes('aria-expanded')).toBe('false')
    await ex.trigger('click')
    expect(ex.attributes('aria-expanded')).toBe('true')
    expect(w.get('[data-testid=power-flow]').classes()).toContain('full')
  })
  it('shows real values in the callouts and animates only GOOD flows', () => {
    const w = card(good())
    expect(w.get('[data-testid=card-pv] [data-testid=card-value]').text()).toBe('40 kW')
    expect(w.get('[data-testid=dia-3d]').attributes('data-fl')).toContain('pv:rev')
    expect(w.get('[data-testid=self-pct]').text()).toBe('80%')
  })
  it('shows a dash, no animation and no self-sufficiency for non-GOOD data', () => {
    const w = card(good({ pv: { quality: 'STALE' }, pcc: { quality: 'BAD' }, load: { quality: 'UNAVAILABLE', value: null }, bess: { quality: 'BAD' } }))
    expect(w.get('[data-testid=card-pv] [data-testid=card-value]').text()).toBe('—')
    expect(w.get('[data-testid=card-pcc] [data-testid=card-value]').text()).toBe('—')
    expect(w.get('[data-testid=dia-3d]').attributes('data-fl')).not.toContain('pv:')
    expect(w.get('[data-testid=dia-3d]').attributes('data-fl')).not.toContain('grid:')
    expect(w.get('[data-testid=self-pct]').text()).toBe('—')
    expect(w.get('[data-testid=power-flow]').text()).not.toContain('0 kW')
  })
  it('lists the power balance in an accordion', () => {
    const w = card(good())
    expect(w.findAll('[data-testid=balance] .hg-bal-row').length).toBe(4)
  })
})

describe('dashboard alarm card', () => {
  it('lists unacked alarms and acks directly for operators', async () => {
    const { wrapper, calls } = await mountAt('/', { role: 'operator', routes: routes([alarm]) })
    expect(wrapper.get('[data-testid=summary]').text()).toContain('Rule 7 (rev 3) - occurrence 42')
    const btn = wrapper.get('[data-testid=dash-ack]')
    expect(btn.attributes('disabled')).toBeUndefined()
    await btn.trigger('click'); await settle()
    const ackCall = calls.find((c) => c.method === 'POST' && c.url.endsWith('/alarms/ack'))
    expect(ackCall?.body).toEqual({ manager_epoch: EPOCH, rule_id: 7, occurrence_id: '42' })
  })
  it('locks ACK for viewers and shows the empty state when nothing is active', async () => {
    const v = await mountAt('/', { role: 'viewer', routes: routes([alarm]) })
    expect(v.wrapper.get('[data-testid=dash-ack]').attributes('disabled')).toBeDefined()
    const e = await mountAt('/', { routes: routes([]) })
    expect(e.wrapper.get('[data-testid=dash-no-alarm]').text()).toBe('No active alarms')
  })
})

describe('flat KPI cards', () => {
  it('shows a badge only for non-GOOD points', async () => {
    const { wrapper } = await mountAt('/', { routes: routes([]) })
    expect(wrapper.findAll('[data-testid=group-pv] [data-testid=quality]').length).toBe(0)
  })
})

describe('daily power chart', () => {
  it('draws axes and an empty note when there are no samples', async () => {
    const { wrapper } = await mountAt('/', { routes: routes([]) })
    expect(wrapper.find('[data-testid=daily-chart]').exists()).toBe(true)
    expect(wrapper.find('[data-testid=pc-zero]').exists()).toBe(true)
    expect(wrapper.get('[data-testid=pc-empty]').text()).toBe('No history data for the day yet')
  })
  it('plots only GOOD samples from the history API', async () => {
    const t = new Date(); t.setHours(0, 0, 0, 0)
    const rows = [{ utc_ms: t.getTime() + 3600000, value: 5, quality: 'GOOD' }, { utc_ms: t.getTime() + 7200000, value: 0, quality: 'BAD' }, { utc_ms: t.getTime() + 10800000, value: 8, quality: 'GOOD' }]
    const { wrapper } = await mountAt('/', { routes: routes([], { rows, next_cursor: null }) })
    expect(wrapper.find('[data-testid=pc-empty]').exists()).toBe(false)
    const d = wrapper.get('[data-testid=pc-line-pv]').attributes('d')!
    expect((d.match(/M/g) ?? []).length).toBe(2) // mẫu BAD tạo khoảng hở, không thành 0
    await wrapper.get('[data-testid=pc-chip-pv]').setValue(false)
    expect(wrapper.get('[data-testid=pc-line-pv]').attributes('style')).toContain('display: none')
  })
})

describe('grouped sidebar', () => {
  it('has 7 items in 2 groups with a separator and keeps old routes', async () => {
    const { wrapper } = await mountAt('/', { routes: routes([]) })
    const links = wrapper.findAll('.nav a')
    expect(links.map((l) => l.attributes('href'))).toEqual(['/', '/status', '/devices', '/alarms', '/reports', '/control', '/settings'])
    expect(wrapper.findAll('.nav hr.nav-sep').length).toBe(1)
    const s = await mountAt('/status', { routes: { ...routes([]), 'GET /api/v1/ports': { body: {} } } })
    await settle()
    expect(s.wrapper.find('[data-testid=tab-network]').exists()).toBe(true)
    const old = await mountAt('/network', { routes: routes([]) })
    expect(old.router.currentRoute.value.path).toBe('/network')
  })
})

describe('3D scene geometry', () => {
  it('is well-formed (no NaN/undefined) and contains every cable route', async () => {
    const { sceneSvg, cardSpecs, FLOW_IDS } = await import('../src/scene/isoScene')
    const svg = sceneSvg()
    expect(svg).not.toMatch(/NaN|undefined|Infinity/)
    for (const id of FLOW_IDS) { expect(svg).toContain(`id="f-${id}"`); expect(svg).toContain(`id="d-${id}"`) }
    for (const c of cardSpecs()) expect([c.ax, c.ay, c.cx, c.cy].every(Number.isFinite)).toBe(true)
    expect(svg).not.toMatch(/<script|on\w+=/i)
  })
})

describe('fit 1280x800', () => {
  it('3D SVG has a valid viewBox', () => {
    const vb = card(good()).get('[data-testid=dia-3d] svg.dia').attributes('viewBox')!.split(' ').map(Number)
    expect(vb).toHaveLength(4)
    expect(vb[2]).toBeGreaterThan(0); expect(vb[3]).toBeGreaterThan(0)
  })
  it('embedded sub-tab views hide the duplicate PageHeader, direct routes keep it', async () => {
    const embedded = await mountAt('/settings', { routes: routes([]) }); await settle()
    expect(embedded.wrapper.find('.page-header').exists()).toBe(false)
    const direct = await mountAt('/ports', { routes: routes([]) }); await settle()
    expect(direct.wrapper.find('.page-header').exists()).toBe(true)
  })
})
