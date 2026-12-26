import { computed, reactive } from 'vue'
import type { Router } from 'vue-router'
import { api, ApiError } from '../api/client'
import type { Role, SessionInfo } from '../api/types'
import { resetShell } from './shell'

/** Chỉ giữ tên và role trong bộ nhớ; phiên thật nằm ở cookie HttpOnly. Không dùng localStorage/sessionStorage. */
export const session = reactive<{ user: SessionInfo | null; loaded: boolean }>({ user: null, loaded: false })

const RANK: Record<Role, number> = { viewer: 0, operator: 1, admin: 2 }
const atLeast = (role: Role) => session.user !== null && RANK[session.user.role] >= RANK[role]
export const canAck = computed(() => atLeast('operator'))
export const canControl = computed(() => atLeast('operator'))
export const canNetwork = computed(() => atLeast('admin'))
export const canAdmin = computed(() => atLeast('admin'))

export function clearSession(): void { session.user = null; session.loaded = true; resetShell() }

export async function refreshSession(): Promise<void> {
  try { session.user = await api.getSession() }
  catch (error) {
    if (!(error instanceof ApiError)) throw error
    session.user = null // 401 hoặc payload thiếu username/role: fail-closed
  }
  session.loaded = true
}
export async function login(username: string, password: string): Promise<void> {
  session.user = null
  try { session.user = await api.login(username, password) }
  finally { session.loaded = true }
}
export async function logout(): Promise<void> {
  try { await api.logout() } finally { clearSession() }
}
export function installSessionHandlers(router: Router): void {
  api.onUnauthorized = () => {
    clearSession()
    if (router.currentRoute.value.name !== 'login') void router.push({ name: 'login' })
  }
}
