import {
  HISTORY_MAX_LIMIT,
  type Alarm, type BackupPreview, type Capabilities, type ControlIntent, type ControlIntentRequest, type DeviceRow,
  type EthernetConfig, type HistoryPage, type HistoryQuery, type NetworkApplyResult, type NetworkConfig, type OtaStatus,
  type PortStatus, type SessionInfo, type SupportSession, type TelemetrySnapshot, type VpnStatus
} from './types'

export type ApiErrorKind = 'unauthorized' | 'forbidden' | 'rate_limited' | 'conflict' | 'http' | 'network' | 'timeout'
export class ApiError extends Error {
  constructor(readonly kind: ApiErrorKind, readonly status: number, message: string) {
    super(message)
    this.name = 'ApiError'
  }
}

type FetchFn = (input: string, init?: RequestInit) => Promise<Response>

export class ApiClient {
  private fetchImpl: FetchFn
  private timeoutMs = 10000
  onUnauthorized: () => void = () => {}

  constructor(fetchImpl?: FetchFn) {
    this.fetchImpl = fetchImpl ?? ((input, init) => fetch(input, init))
  }

  /** Thay transport (mock tường minh hoặc test). Production không bao giờ gọi hàm này ngầm. */
  configure(options: { fetch?: FetchFn; timeoutMs?: number }): void {
    if (options.fetch) this.fetchImpl = options.fetch
    if (options.timeoutMs) this.timeoutMs = options.timeoutMs
  }

  async request<T>(method: string, path: string, body?: unknown): Promise<T> {
    const controller = new AbortController()
    const timer = setTimeout(() => controller.abort(), this.timeoutMs)
    let response: Response
    try {
      response = await this.fetchImpl(path, {
        method,
        credentials: 'include',
        headers: body === undefined ? { Accept: 'application/json' } : { Accept: 'application/json', 'Content-Type': 'application/json' },
        body: body === undefined ? undefined : JSON.stringify(body),
        signal: controller.signal
      })
    } catch (error) {
      if (controller.signal.aborted) throw new ApiError('timeout', 0, 'timeout')
      throw new ApiError('network', 0, error instanceof Error ? error.message : 'network')
    } finally {
      clearTimeout(timer)
    }
    if (response.status === 401) {
      this.onUnauthorized()
      throw new ApiError('unauthorized', 401, 'unauthorized')
    }
    if (response.status === 403) throw new ApiError('forbidden', 403, await errorText(response))
    if (response.status === 429) throw new ApiError('rate_limited', 429, await errorText(response))
    if (response.status === 409) throw new ApiError('conflict', 409, await errorText(response))
    if (!response.ok) throw new ApiError('http', response.status, await errorText(response))
    if (response.status === 204) return undefined as T
    try {
      return (await response.json()) as T
    } catch {
      throw new ApiError('http', response.status, 'invalid_json')
    }
  }

  getSession() { return this.request<SessionInfo>('GET', '/api/v1/auth/session') }
  login(username: string, password: string) { return this.request<SessionInfo>('POST', '/api/v1/auth/session', { username, password }) }
  logout() { return this.request<void>('DELETE', '/api/v1/auth/session') }

  async getCapabilities(): Promise<Capabilities> {
    return normalizeCapabilities(await this.request<unknown>('GET', '/api/v1/hardware/capabilities'))
  }
  getTelemetry() { return this.request<TelemetrySnapshot>('GET', '/api/v1/telemetry/snapshot') }
  async getDevices(): Promise<DeviceRow[]> { return (await this.request<{ devices: DeviceRow[] }>('GET', '/api/v1/devices')).devices }
  sendControl(intent: ControlIntentRequest) { return this.request<ControlIntent>('POST', '/api/v1/control/intents', intent) }
  getControlIntent(id: string) { return this.request<ControlIntent>('GET', `/api/v1/control/intents/${encodeURIComponent(id)}`) }

  getHistory(query: HistoryQuery): Promise<HistoryPage> {
    const limit = Math.max(1, Math.min(HISTORY_MAX_LIMIT, Math.floor(query.limit)))
    const params = new URLSearchParams({ series: query.series, from_utc_ms: String(query.from_utc_ms), to_utc_ms: String(query.to_utc_ms), limit: String(limit) })
    if (query.cursor) params.set('cursor', query.cursor)
    return this.request<HistoryPage>('GET', `/api/v1/history?${params.toString()}`)
  }

  getNetwork() { return this.request<NetworkConfig>('GET', '/api/v2/network') }
  applyNetwork(revision: number, ethernet: EthernetConfig[]) {
    return this.request<NetworkApplyResult>('PUT', '/api/v1/network', { revision, ethernet })
  }
  getVpnStatus() { return this.request<VpnStatus>('GET', '/api/v1/vpn/status') }

  async getAlarms(): Promise<Alarm[]> { return (await this.request<{ alarms: Alarm[] }>('GET', '/api/v1/alarms/current')).alarms }
  ackAlarm(id: string) { return this.request<void>('POST', '/api/v1/alarms/ack', { id }) }

  getOta() { return this.request<OtaStatus>('GET', '/api/v1/ota/status') }
  previewBackup() { return this.request<BackupPreview>('POST', '/api/v1/config-backup/preview', {}) }
  changePassword(current: string, next: string) { return this.request<void>('POST', '/api/v1/auth/password', { current, next }) }
  async getSupportSessions(): Promise<SupportSession[]> {
    return (await this.request<{ sessions: SupportSession[] }>('GET', '/api/v1/support/sessions')).sessions
  }
}

async function errorText(response: Response): Promise<string> {
  try {
    const data = (await response.json()) as { error?: unknown }
    if (typeof data.error === 'string') return data.error
  } catch { /* body không phải JSON */ }
  return `HTTP ${response.status}`
}

const KINDS = ['rs485', 'ethernet', 'digital_inputs', 'digital_outputs', 'analog_inputs', 'can_buses'] as const
const KIND_ALIAS: Record<string, (typeof KINDS)[number]> = { di: 'digital_inputs', do: 'digital_outputs', ai: 'analog_inputs', can: 'can_buses' }

/** Chấp nhận cả dạng mảng theo loại lẫn dạng `snapshot.ports[{kind,...}]` mà Manager hiện trả. */
export function normalizeCapabilities(raw: unknown): Capabilities {
  const out: Capabilities = { rs485: [], ethernet: [], digital_inputs: [], digital_outputs: [], analog_inputs: [], can_buses: [] }
  if (typeof raw !== 'object' || raw === null) throw new ApiError('http', 200, 'invalid_capabilities')
  const root = raw as Record<string, unknown>
  const snapshot = (root.snapshot ?? null) as Record<string, unknown> | null
  const source = snapshot ?? root
  for (const kind of KINDS) {
    const list = source[kind]
    if (Array.isArray(list)) out[kind] = list.map(toPort)
  }
  if (Array.isArray(source.ports)) {
    for (const item of source.ports as Record<string, unknown>[]) {
      const key = String(item.kind)
      const kind = (KINDS as readonly string[]).includes(key) ? (key as (typeof KINDS)[number]) : KIND_ALIAS[key]
      if (kind) out[kind].push(toPort(item))
    }
  }
  const profile = source.profile as { id?: unknown } | undefined
  if (profile && typeof profile.id === 'string') out.profile_id = profile.id
  else if (typeof source.profile_id === 'string') out.profile_id = source.profile_id
  return out
}

function toPort(item: unknown): PortStatus {
  const r = item as Record<string, unknown>
  const availability = r.availability === 'available' || r.availability === 'unavailable' ? r.availability : 'unknown'
  return {
    id: String(r.id),
    required: typeof r.required === 'boolean' ? r.required : undefined,
    availability,
    status_usable: r.status_usable === true,
    observation_age_ns: typeof r.observation_age_ns === 'string' ? r.observation_age_ns : null,
    carrier: r.carrier === 'up' || r.carrier === 'down' ? r.carrier : 'unknown',
    status_reason: typeof r.status_reason === 'string' ? r.status_reason : null
  }
}

export const api = new ApiClient()
