import { beforeEach, describe, expect, it } from 'vitest'
import { api, ApiError } from '../src/api/client'
import { canAdmin, clearSession, login, refreshSession, session } from '../src/stores/session'
import { alarmBody, EPOCH, makeFetch, type Handler } from './helpers'

function use(routes: Record<string, Handler>) {
  const f = makeFetch(routes)
  api.configure({ fetch: f.fn, timeoutMs: 2000 })
  clearSession()
  session.loaded = false
  return f
}
const S = 'GET /api/v1/auth/session'
const L = 'POST /api/v1/auth/session'
const full = { authenticated: true, username: 'admin', role: 'admin' }

describe('B3 session fail-closed', () => {
  beforeEach(() => clearSession())

  it('refreshSession() with full payload opens canAdmin', async () => {
    use({ [S]: { body: full } })
    await refreshSession()
    expect(session.user).toEqual({ username: 'admin', role: 'admin' })
    expect(canAdmin.value).toBe(true)
  })
  it('login() with full payload opens canAdmin', async () => {
    use({ [L]: { body: full } })
    await login('admin', 'pw')
    expect(session.user).toEqual({ username: 'admin', role: 'admin' })
    expect(canAdmin.value).toBe(true)
  })
  it.each([
    ['missing role', { authenticated: true, username: 'admin' }],
    ['missing username', { authenticated: true, role: 'admin' }],
    ['empty username', { authenticated: true, username: '', role: 'admin' }],
    ['unknown role', { authenticated: true, username: 'a', role: 'root' }],
    ['non-object', 'ok']
  ])('refreshSession() %s => user null', async (_n, body) => {
    use({ [S]: { body } })
    await refreshSession()
    expect(session.user).toBeNull()
    expect(session.loaded).toBe(true)
    expect(canAdmin.value).toBe(false)
  })
  it('login() with payload missing role rejects and leaves user null', async () => {
    use({ [L]: { body: { authenticated: true } } })
    await expect(login('admin', 'pw')).rejects.toBeInstanceOf(ApiError)
    expect(session.user).toBeNull()
  })
  it('401 on reload => user null, no crash', async () => {
    use({ [S]: { status: 401, body: { error: 'unauthenticated' } } })
    await expect(refreshSession()).resolves.toBeUndefined()
    expect(session.user).toBeNull()
    expect(session.loaded).toBe(true)
  })
})

describe('B4 MX05 alarms contract', () => {
  const A = 'GET /api/v1/alarms/current'
  it('getAlarms() with active present', async () => {
    use({ [A]: { body: alarmBody({ rule_id: 1, rule_revision: '1', occurrence_id: '42' }) } })
    expect(await api.getAlarms()).toEqual([{ manager_epoch: EPOCH, rule_id: 1, rule_revision: '1', occurrence_id: '42', acknowledged: false }])
    const snap = await api.getAlarmSnapshot()
    expect(snap).toMatchObject({ can_ack: true, source_state: 'good', production_kw: 123.4, sample_age_ms: 100, sample_max_age_ms: 5000 })
  })
  it('getAlarms() with active:null is empty, snapshot keeps source_state', async () => {
    use({ [A]: { body: { ...alarmBody(null), source_state: 'unavailable', production_kw: null, sample_age_ms: null, sample_max_age_ms: null } } })
    expect(await api.getAlarms()).toEqual([])
    expect(await api.getAlarmSnapshot()).toMatchObject({ active: null, source_state: 'unavailable', production_kw: null })
  })
  it('malformed active is rejected', async () => {
    use({ [A]: { body: { ...alarmBody(null), active: { rule_id: 0, rule_revision: '1', occurrence_id: '42', acknowledged: false } } } })
    await expect(api.getAlarms()).rejects.toBeInstanceOf(ApiError)
  })
  it('ackAlarm() POSTs exactly manager_epoch, rule_id, occurrence_id and no id', async () => {
    const f = use({ 'POST /api/v1/alarms/ack': { body: { result: 'acknowledged' } } })
    await api.ackAlarm({ manager_epoch: EPOCH, rule_id: 1, occurrence_id: '42', ...{ id: 'x', acknowledged: false } } as never)
    const call = f.calls.find((c) => c.method === 'POST')!
    expect(call.url).toBe('/api/v1/alarms/ack')
    expect(call.body).toEqual({ manager_epoch: EPOCH, rule_id: 1, occurrence_id: '42' })
    expect(Object.keys(call.body as object).sort()).toEqual(['manager_epoch', 'occurrence_id', 'rule_id'])
  })
})
