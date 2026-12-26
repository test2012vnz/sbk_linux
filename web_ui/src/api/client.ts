import {
  HISTORY_MAX_LIMIT,
  type AccountStatePatch, type AccountsView, type Alarm, type AlarmSnapshot, type BackupPreview, type Capabilities, type CommissioningBindingsRequest,
  type CommissioningBindingsResult, type CommissioningReport, type CommissioningStatus, type ControlIntent, type ControlIntentRequest,
  type CreateSupportSessionRequest, type CreatedSupportSession, type DeviceRow, type EthernetConfig, type HistoryPage, type HistoryQuery,
  type NetworkApplyResult, type NetworkConfig, type OtaJobRequest, type OtaJobsStatus, type OtaWriteResult, type PortStatus,
  type SessionInfo, type SupportSessionsView, type TelemetrySnapshot, type TlsValidationReport, type VpnStatus
} from './types'

export type ApiErrorKind = 'unauthorized' | 'forbidden' | 'rate_limited' | 'conflict' | 'http' | 'network' | 'timeout'
export class ApiError extends Error {
  constructor(readonly kind: ApiErrorKind, readonly status: number, message: string, readonly body?: unknown) {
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
    if (!response.ok) {
      const { text, body: errBody } = await readError(response)
      const kind: ApiErrorKind = response.status === 403 ? 'forbidden' : response.status === 429 ? 'rate_limited' : response.status === 409 ? 'conflict' : 'http'
      throw new ApiError(kind, response.status, text, errBody)
    }
    if (response.status === 204) return undefined as T
    try {
      return (await response.json()) as T
    } catch {
      throw new ApiError('http', response.status, 'invalid_json')
    }
  }

  /** Fail-closed: thiếu/sai `username` hoặc `role` => ném ApiError, không bao giờ trả user.role undefined. */
  async getSession(): Promise<SessionInfo> { return parseSession(await this.request<unknown>('GET', '/api/v1/auth/session')) }
  async login(username: string, password: string): Promise<SessionInfo> {
    return parseSession(await this.request<unknown>('POST', '/api/v1/auth/session', { username, password }))
  }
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

  async getAlarmSnapshot(): Promise<AlarmSnapshot> { return parseAlarmSnapshot(await this.request<unknown>('GET', '/api/v1/alarms/current')) }
  /** `active === null` => danh sách rỗng. */
  async getAlarms(): Promise<Alarm[]> {
    const snap = await this.getAlarmSnapshot()
    return snap.active ? [{ ...snap.active, manager_epoch: snap.manager_epoch }] : []
  }
  /** Backend yêu cầu đúng 3 trường: manager_epoch, rule_id, occurrence_id. */
  ackAlarm(alarm: Pick<Alarm, 'manager_epoch' | 'rule_id' | 'occurrence_id'>) {
    return this.request<{ result: string }>('POST', '/api/v1/alarms/ack', { manager_epoch: alarm.manager_epoch, rule_id: alarm.rule_id, occurrence_id: alarm.occurrence_id })
  }

  previewBackup() { return this.request<BackupPreview>('POST', '/api/v1/config-backup/preview', {}) }
  changePassword(current_password: string, new_password: string) {
    return this.request<{ status: string }>('POST', '/api/v1/auth/password', { current_password, new_password })
  }

  // OP04
  getAccounts() { return this.request<AccountsView>('GET', '/api/v1/auth/accounts') }
  adminResetPassword(username: string, new_password: string) {
    return this.request<unknown>('POST', '/api/v1/auth/accounts/reset-password', { username, new_password })
  }
  adminUpdateAccountState(username: string, patch: AccountStatePatch) {
    return this.request<unknown>('POST', '/api/v1/auth/accounts/state', { username, ...patch })
  }
  /** Backend trả 400 kèm report khi cặp PEM không hợp lệ; vẫn trả report để UI hiện `reason`. */
  async validateTlsKeypair(cert_pem: string, key_pem: string): Promise<TlsValidationReport> {
    try { return await this.request<TlsValidationReport>('POST', '/api/v1/tls/validate', { cert_pem, key_pem }) }
    catch (e) {
      if (e instanceof ApiError && e.status === 400 && isRecord(e.body) && typeof e.body.valid === 'boolean') return e.body as unknown as TlsValidationReport
      throw e
    }
  }

  // MX10: chấp nhận cả dạng cũ {sessions:[...]}.
  async getSupportSessions(): Promise<SupportSessionsView> {
    const raw = await this.request<Record<string, unknown>>('GET', '/api/v1/support/sessions')
    const list = Array.isArray(raw.active_support_sessions) ? raw.active_support_sessions : Array.isArray(raw.sessions) ? raw.sessions : []
    return { active_support_sessions: list as SupportSessionsView['active_support_sessions'], audit: Array.isArray(raw.audit) ? (raw.audit as SupportSessionsView['audit']) : [] }
  }
  createSupportSession(req: CreateSupportSessionRequest) { return this.request<CreatedSupportSession>('POST', '/api/v1/support/sessions', req) }
  revokeSupportSession(session_id: string) { return this.request<{ revoked: number }>('DELETE', `/api/v1/support/sessions/${encodeURIComponent(session_id)}`) }

  // OP06 / MX01
  getCommissioningStatus() { return this.request<CommissioningStatus>('GET', '/api/v1/commissioning/status') }
  setCommissioningBindings(req: CommissioningBindingsRequest) { return this.request<CommissioningBindingsResult>('POST', '/api/v1/commissioning/bindings', req) }
  getCommissioningReport() { return this.request<CommissioningReport>('GET', '/api/v1/commissioning/report') }

  // RL07: không gửi `source` (backend ép web).
  getOtaJobs() { return this.request<OtaJobsStatus>('GET', '/api/v1/ota/jobs') }
  submitOtaJob(req: OtaJobRequest) {
    const { job_id, idempotency_key, release_id, target_version, artifact_sha256, artifact_bytes, max_boot_attempts } = req
    return this.request<OtaWriteResult>('POST', '/api/v1/ota/jobs', { job_id, idempotency_key, release_id, target_version, artifact_sha256, artifact_bytes, ...(max_boot_attempts === undefined ? {} : { max_boot_attempts }) })
  }
  /** 409 kèm `stage` nghĩa là job bị hoãn (deferred): trả kết quả thay vì ném lỗi. */
  async triggerOtaMaintenance(job_id: string, timeout_ms?: number): Promise<OtaWriteResult> {
    return this.otaWrite(`/api/v1/ota/jobs/${encodeURIComponent(job_id)}/maintenance`, timeout_ms === undefined ? {} : { timeout_ms })
  }
  cancelOtaJob(job_id: string, reason?: string): Promise<OtaWriteResult> {
    return this.otaWrite(`/api/v1/ota/jobs/${encodeURIComponent(job_id)}/cancel`, reason === undefined ? {} : { reason })
  }
  private async otaWrite(path: string, body: unknown): Promise<OtaWriteResult> {
    try { return await this.request<OtaWriteResult>('POST', path, body) }
    catch (e) {
      if (e instanceof ApiError && e.status === 409 && isRecord(e.body) && typeof e.body.stage === 'string') return { accepted: false, ...(e.body as OtaWriteResult) }
      throw e
    }
  }
}

const ROLES: readonly string[] = ['viewer', 'operator', 'admin']
export function parseSession(raw: unknown): SessionInfo {
  if (!isRecord(raw) || typeof raw.username !== 'string' || raw.username.length === 0 || typeof raw.role !== 'string' || !ROLES.includes(raw.role)) {
    throw new ApiError('http', 200, 'invalid_session')
  }
  return { username: raw.username, role: raw.role as SessionInfo['role'] }
}

export function parseAlarmSnapshot(raw: unknown): AlarmSnapshot {
  const bad = () => new ApiError('http', 200, 'invalid_alarms')
  if (!isRecord(raw) || typeof raw.manager_epoch !== 'string') throw bad()
  let active: AlarmSnapshot['active'] = null
  if (raw.active !== null && raw.active !== undefined) {
    const a = raw.active
    if (!isRecord(a) || typeof a.rule_id !== 'number' || !Number.isInteger(a.rule_id) || a.rule_id <= 0 || typeof a.rule_revision !== 'string' ||
      typeof a.occurrence_id !== 'string' || a.occurrence_id === '' || typeof a.acknowledged !== 'boolean') throw bad()
    active = { rule_id: a.rule_id, rule_revision: a.rule_revision, occurrence_id: a.occurrence_id, acknowledged: a.acknowledged }
  }
  const num = (v: unknown) => (typeof v === 'number' ? v : null)
  return {
    manager_epoch: raw.manager_epoch, active, can_ack: raw.can_ack === true,
    source_state: typeof raw.source_state === 'string' ? raw.source_state : 'unavailable',
    production_kw: num(raw.production_kw), sample_age_ms: num(raw.sample_age_ms), sample_max_age_ms: num(raw.sample_max_age_ms)
  }
}

function isRecord(v: unknown): v is Record<string, unknown> { return typeof v === 'object' && v !== null }

async function readError(response: Response): Promise<{ text: string; body: unknown }> {
  try {
    const data = (await response.json()) as { error?: unknown }
    return { text: typeof data.error === 'string' ? data.error : `HTTP ${response.status}`, body: data }
  } catch { return { text: `HTTP ${response.status}`, body: undefined } }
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
