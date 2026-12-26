import { flushPromises, mount } from '@vue/test-utils'
import { createMemoryHistory } from 'vue-router'
import App from '../src/App.vue'
import { api } from '../src/api/client'
import type { Role } from '../src/api/types'
import { createAppI18n } from '../src/i18n'
import { createAppRouter } from '../src/router'
import { clearSession, installSessionHandlers, session } from '../src/stores/session'

export type Reply = { status?: number; body?: unknown; fail?: Error }
export type Handler = Reply | ((url: string, init?: RequestInit) => Reply)
export interface Call { method: string; url: string; body: unknown }

/** fetch giả theo khóa "METHOD /path" (bỏ query). Route không khai báo trả 404 để lỗi lộ rõ. */
export function makeFetch(routes: Record<string, Handler>) {
  const calls: Call[] = []
  const fn = async (input: string, init?: RequestInit): Promise<Response> => {
    const method = init?.method ?? 'GET'
    calls.push({ method, url: input, body: init?.body ? JSON.parse(String(init.body)) : undefined })
    const handler = routes[`${method} ${input.split('?')[0]}`]
    if (!handler) return new Response(JSON.stringify({ error: 'no_route' }), { status: 404 })
    const reply = typeof handler === 'function' ? handler(input, init) : handler
    if (reply.fail) throw reply.fail
    return new Response(reply.status === 204 ? null : JSON.stringify(reply.body ?? {}), { status: reply.status ?? 200 })
  }
  return { fn, calls }
}

export async function mountAt(path: string, options: { role?: Role | null; routes: Record<string, Handler> }) {
  const fetcher = makeFetch(options.routes)
  api.configure({ fetch: fetcher.fn, timeoutMs: 2000 })
  clearSession()
  const role = options.role === undefined ? 'admin' : options.role
  session.user = role ? { username: 'tester', role } : null
  session.loaded = true
  const router = createAppRouter(createMemoryHistory())
  installSessionHandlers(router)
  await router.push(path)
  await router.isReady()
  const wrapper = mount(App, { global: { plugins: [router, createAppI18n('en')] } })
  await settle()
  return { wrapper, router, calls: fetcher.calls }
}

export async function settle(): Promise<void> {
  for (let i = 0; i < 5; i++) await flushPromises()
}

export const EPOCH = '00112233445566778899aabbccddeeff'
/** Hợp đồng thật của GET /api/v1/alarms/current (mx05_alarms.cpp); `active: null` khi không có cảnh báo. */
export function alarmBody(active: { rule_id?: number; rule_revision?: string; occurrence_id?: string; acknowledged?: boolean } | null = null) {
  return {
    manager_epoch: EPOCH,
    active: active === null ? null : { rule_id: 1, rule_revision: '1', occurrence_id: '42', acknowledged: false, ...active },
    can_ack: true, source_state: 'good', production_kw: 123.4, sample_age_ms: 100, sample_max_age_ms: 5000
  }
}
