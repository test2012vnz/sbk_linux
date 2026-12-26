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
