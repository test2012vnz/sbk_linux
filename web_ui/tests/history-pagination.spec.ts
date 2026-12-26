import { describe, expect, it } from 'vitest'
import { mountAt, settle } from './helpers'
import { api } from '../src/api/client'

const row = (n: number) => ({ utc_ms: 1_700_000_000_000 + n * 1000, value: n, quality: 'GOOD' })
const pages: Record<string, { rows: object[]; next_cursor: string | null }> = {
  '': { rows: [row(1), row(2)], next_cursor: 'c2' },
  c2: { rows: [row(3)], next_cursor: null }
}
const routes = { 'GET /api/v1/history': (url: string) => ({ body: pages[new URL(url, 'http://x').searchParams.get('cursor') ?? ''] }) }

describe('history pagination', () => {
  it('uses a capped limit, forwards the cursor and replaces rows per page', async () => {
    const { wrapper, calls: all } = await mountAt('/history', { routes })
    // The app shell also polls alarms/VPN, so only look at history requests.
    const calls = { get: () => all.filter((c) => c.url.startsWith('/api/v1/history')) }
    await wrapper.get('[data-testid=history-load]').trigger('click')
    await wrapper.get('form').trigger('submit')
    await settle()
    const first = new URL(calls.get()[0]!.url, 'http://x').searchParams
    expect(Number(first.get('limit'))).toBeLessThanOrEqual(100)
    expect(first.has('cursor')).toBe(false)
    expect(wrapper.findAll('[data-testid=history-row]')).toHaveLength(2)
    await wrapper.get('[data-testid=history-next]').trigger('click')
    await settle()
    expect(new URL(calls.get()[1]!.url, 'http://x').searchParams.get('cursor')).toBe('c2')
    expect(wrapper.findAll('[data-testid=history-row]')).toHaveLength(1) // không cộng dồn
    expect(wrapper.find('[data-testid=history-end]').exists()).toBe(true)
    expect(wrapper.get('[data-testid=history-next]').attributes('disabled')).toBeDefined()
    await wrapper.get('[data-testid=history-prev]').trigger('click')
    await settle()
    expect(wrapper.findAll('[data-testid=history-row]')).toHaveLength(2)
    expect(wrapper.get('[data-testid=history-page]').text()).toContain('1')
  })
  it('clamps an oversized limit in the client', async () => {
    const { calls: all } = await mountAt('/history', { routes })
    const before = all.length
    await api.getHistory({ series: 's', from_utc_ms: 0, to_utc_ms: 1, limit: 5000 })
    expect(new URL(all[before]!.url, 'http://x').searchParams.get('limit')).toBe('100')
  })
})
