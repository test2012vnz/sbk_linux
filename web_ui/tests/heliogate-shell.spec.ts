import { readFileSync } from 'node:fs'
import { afterEach, describe, expect, it } from 'vitest'
import { mountAt, settle } from './helpers'

const alarms = [
  { id: 'a1', severity: 'critical', text: 'Grid lost', raised_utc_ms: 0, acked: false },
  { id: 'a2', severity: 'warning', text: 'Fan slow', raised_utc_ms: 0, acked: false },
  { id: 'a3', severity: 'info', text: 'Old note', raised_utc_ms: 0, acked: true }
]
const vpn = { ipsec: { state: 'established', child_sas: 1 }, cert_not_after_utc_ms: null, uplink: { active: 'eth-2', failover_state: 'failover' } }
const routes = {
  'GET /api/v1/alarms/current': { body: { alarms } },
  'GET /api/v1/vpn/status': { body: vpn },
  'GET /api/v1/telemetry/snapshot': { body: { sampled_utc_ms: Date.UTC(2026, 11, 26, 1, 2, 3), points: [
    { id: 'pv.power', group: 'pv', unit: 'kW', value: 0, quality: 'STALE', age_ms: 30000 },
    { id: 'pcc.power', group: 'pcc', unit: 'kW', value: 5, quality: 'GOOD', age_ms: 100 }] } },
  'GET /api/v1/hardware/capabilities': { body: { rs485: [{ id: 'r1', availability: 'available', status_usable: true }], ethernet: [{ id: 'e1', availability: 'unavailable', status_usable: false }] } }
}
afterEach(() => { delete document.documentElement.dataset.theme })

function storageKeys() { return [...Object.keys(localStorage), ...Object.keys(sessionStorage).filter((k) => k !== 'vue-router:scroll')] }

describe('HelioGate shell', () => {
  it('theme button flips data-theme between dark and light without storage', async () => {
    const { wrapper } = await mountAt('/', { routes })
    await wrapper.get('[data-testid=theme]').trigger('click')
    expect(document.documentElement.dataset.theme).toBe('dark')
    await wrapper.get('[data-testid=theme]').trigger('click')
    expect(document.documentElement.dataset.theme).toBe('light')
    expect(storageKeys()).toEqual([])
  })

  it('collapses and expands the sidebar with aria-expanded', async () => {
    const { wrapper } = await mountAt('/', { routes })
    const btn = wrapper.get('[data-testid=collapse]')
    expect(btn.attributes('aria-expanded')).toBe('true')
    expect(wrapper.get('.app').classes()).not.toContain('rail')
    await btn.trigger('click')
    expect(btn.attributes('aria-expanded')).toBe('false')
    expect(wrapper.get('.app').classes()).toContain('rail')
    await btn.trigger('click')
    expect(btn.attributes('aria-expanded')).toBe('true')
    expect(storageKeys()).toEqual([])
  })

  it('shows real alarm count on badges, bell list and the connections popover', async () => {
    const { wrapper } = await mountAt('/', { routes })
    expect(wrapper.get('[data-testid=nav-alarm-badge]').text()).toBe('2')
    expect(wrapper.get('[data-testid=bell-badge]').text()).toBe('2')
    expect(wrapper.find('[data-testid=notif-panel]').exists()).toBe(false)
    await wrapper.get('[data-testid=bell]').trigger('click')
    expect(wrapper.get('[data-testid=bell]').attributes('aria-expanded')).toBe('true')
    expect(wrapper.findAll('[data-testid=notif-item]').map((n) => n.text())).toEqual(expect.arrayContaining([expect.stringContaining('Grid lost'), expect.stringContaining('Fan slow')]))
    expect(wrapper.findAll('[data-testid=notif-item]')).toHaveLength(2)
    expect(wrapper.get('[data-testid=notif-all]').attributes('to')).toBeUndefined()
    expect(wrapper.get('[data-testid=link-gateway]').text()).toBe('Connected')
    expect(wrapper.get('[data-testid=link-vpn]').text()).toContain('Established')
    expect(wrapper.get('[data-testid=link-vpn]').text()).toContain('eth-2')
    expect(wrapper.get('[data-testid=link-alarms]').text()).toBe('2')
  })

  it('reports a lost connection instead of inventing status when the API fails', async () => {
    const { wrapper } = await mountAt('/ports', { routes: { 'GET /api/v1/alarms/current': { status: 503 }, 'GET /api/v1/vpn/status': { fail: new TypeError('Failed to fetch') } } })
    expect(wrapper.find('[data-testid=bell-badge]').exists()).toBe(false)
    expect(wrapper.get('[data-testid=link-gateway]').text()).toBe('No connection')
    expect(wrapper.get('[data-testid=link-vpn]').text()).toBe('—')
    expect(wrapper.get('[data-testid=link-alarms]').text()).toBe('—')
  })

  it('shows avatar initials by role and a live clock', async () => {
    const { wrapper } = await mountAt('/', { role: 'operator', routes })
    expect(wrapper.get('[data-testid=avatar]').text()).toBe('OP')
    expect(wrapper.get('[data-testid=clock]').text()).toMatch(/^\d{2}:\d{2}:\d{2}$/)
  })
})

describe('HelioGate dashboard', () => {
  it('status strip, quick nav and flow diagram keep — for stale data and show no demo controls', async () => {
    const { wrapper } = await mountAt('/', { routes })
    expect(wrapper.find('[data-testid=quick-nav]').exists()).toBe(true)
    expect(wrapper.get('[data-testid=quick-ports]').text()).toContain('1/2')
    expect(wrapper.get('[data-testid=status-strip]').text()).toContain('Fault') // critical alarm is active
    expect(wrapper.get('[data-testid=fresh]').text()).toContain('2026-12-26 01:02:03')
    expect(wrapper.get('[data-testid=flow-pv]').attributes('data-dir')).toBe('off')
    expect(wrapper.get('[data-testid=flow-pcc]').attributes('data-dir')).toBe('on')
    expect(wrapper.get('[data-testid=flow-pv] [data-testid=flow-value]').text()).toBe('—')
    expect(wrapper.text()).not.toContain('0 kW')
    for (const demo of ['DEMO', 'Mất điện lưới', 'Trời nhiều mây', 'Grid outage', 'Cloudy', 'mô hình thử nghiệm']) expect(wrapper.text()).not.toContain(demo)
    await wrapper.get('[data-testid=lang]').setValue('vi')
    await settle()
    for (const demo of ['DEMO', 'Mất điện lưới', 'Trời nhiều mây', 'mô hình thử nghiệm']) expect(wrapper.text()).not.toContain(demo)
  })
})

describe('offline design assets', () => {
  const css = readFileSync('src/styles/main.css', 'utf8') + readFileSync('src/styles/fonts.css', 'utf8')
  it('uses local Be Vietnam Pro files and no external URLs', () => {
    expect(css).toContain("font-family:'Be Vietnam Pro'")
    expect(css).toContain('../assets/fonts/')
    expect(css).not.toMatch(/https?:\/\//)
  })
  it('collapses the two-column layouts at 960px', () => {
    expect(css).toContain('@media (max-width:960px)')
  })
})
