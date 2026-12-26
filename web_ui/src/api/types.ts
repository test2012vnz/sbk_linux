export type Role = 'viewer' | 'operator' | 'admin'
export type Quality = 'GOOD' | 'STALE' | 'BAD' | 'UNAVAILABLE'
export type ApplyState = 'saved' | 'applied' | 'pending' | 'failed'
export type StageState = 'pending' | 'done' | 'failed' | 'unknown'

export interface SessionInfo { username: string; role: Role }

/** Một cổng vật lý/logic; ID do backend cấp, UI không giả định số lượng. */
export interface PortStatus {
  id: string
  required?: boolean
  availability: 'available' | 'unavailable' | 'unknown'
  status_usable: boolean
  observation_age_ns?: string | null
  carrier?: 'up' | 'down' | 'unknown'
  status_reason?: string | null
}
export interface Capabilities {
  rs485: PortStatus[]
  ethernet: PortStatus[]
  digital_inputs: PortStatus[]
  digital_outputs: PortStatus[]
  analog_inputs: PortStatus[]
  can_buses: PortStatus[]
  profile_id?: string
}

export interface TelemetryPoint {
  id: string
  group: 'pv' | 'pcc' | 'load' | 'bess'
  unit: string
  value: number | null
  quality: Quality
  age_ms: number | null
}
export interface TelemetrySnapshot { sampled_utc_ms: number; points: TelemetryPoint[] }

export interface DeviceRow {
  id: string
  bus_id: string
  profile: string
  poll_state: 'polling' | 'idle' | 'error'
  quality: Quality
  age_ms: number | null
}

export interface ControlIntentRequest { target: string; setpoint_kw: number }
export interface ControlIntent {
  id: string
  stages: { accepted: StageState; dispatched: StageState; readback_verified: StageState; effect_observed: StageState }
}

export interface HistoryRow { utc_ms: number; value: number | null; quality: Quality }
export interface HistoryPage { rows: HistoryRow[]; next_cursor: string | null }
export interface HistoryQuery { series: string; from_utc_ms: number; to_utc_ms: number; limit: number; cursor?: string }
export const HISTORY_MAX_LIMIT = 100

export interface EthernetConfig {
  id: string
  role: 'wan' | 'lan' | 'unused'
  mode: 'dhcp' | 'static'
  address: string
  prefix: number
  gateway: string
}
export interface NetworkConfig { revision: number; ethernet: EthernetConfig[]; apply_state: ApplyState; error?: string | null }
export interface NetworkApplyResult { revision: number; state: ApplyState; error?: string | null }
export interface VpnStatus {
  ipsec: { state: 'established' | 'connecting' | 'down'; child_sas: number }
  cert_not_after_utc_ms: number | null
  uplink: { active: string | null; failover_state: 'primary' | 'failover' | 'none' }
}

/** Hợp đồng thật của GET /api/v1/alarms/current (apps/manager/web/mx05_alarms.cpp). */
export interface AlarmActive { rule_id: number; rule_revision: string; occurrence_id: string; acknowledged: boolean }
export interface AlarmSnapshot {
  manager_epoch: string
  active: AlarmActive | null
  can_ack: boolean
  source_state: string
  production_kw: number | null
  sample_age_ms: number | null
  sample_max_age_ms: number | null
}
/** Một cảnh báo đang hoạt động kèm manager_epoch để ACK đúng 3 trường (không có `id`/severity/text từ backend). */
export interface Alarm extends AlarmActive { manager_epoch: string }
export interface BackupPreview { entries: number; bytes: number }

/** OP04 */
export interface AccountSummary { id: string; role: Role; disabled: boolean; has_active_session: boolean }
export interface AccountAuditEntry { sequence: number; kind: string; actor: string; target_user: string; zone: string; detail: string }
export interface AccountsView { accounts: AccountSummary[]; audit: AccountAuditEntry[] }
export interface AccountStatePatch { disabled?: boolean; role?: Role }
export interface TlsValidationReport {
  valid: boolean; reason: string; subject: string; sha256_fingerprint_hex: string
  not_before_epoch: number; not_after_epoch: number; key_bits: number
}

/** MX10 */
export type SupportScope = 'read' | 'alarm_read'
export interface SupportSessionInfo {
  session_id: string; issued_by: string; support_actor: string; ticket_id: string
  scopes: string[]; remaining_ttl_s: number; request_count: number
}
export interface SupportAuditEntry { sequence: number; kind: string; session_id: string; actor: string; ticket_id: string; zone: string; access: string; detail: string }
export interface SupportSessionsView { active_support_sessions: SupportSessionInfo[]; audit: SupportAuditEntry[] }
export interface CreateSupportSessionRequest { support_actor: string; ticket_id: string; scopes: SupportScope[]; ttl_seconds?: number }
export interface CreatedSupportSession { session_id: string; token: string; ttl_seconds: number }

/** OP06 / MX01 */
export type GateStatus = 'pending' | 'passed' | 'failed' | 'invalidated' | string
export interface CommissioningDevice { device_id: string; preflight_passed: boolean; preflight_rtt_ms: number; preflight_reason: string }
export interface CommissioningStatus {
  hardware_profile_hash: string; binding_digest: string
  inventory_gate: GateStatus; preflight_gate: GateStatus; shadow_gate: GateStatus
  invalidation_reason: string; consecutive_good_cycles: number; required_good_cycles: number
  control_enable_eligible: boolean; binding_count: number; devices: CommissioningDevice[]
}
export interface DeviceBindingRequest {
  device_id: string; role: string; profile_id: string; profile_version: string; transport: 'rs485' | 'modbus_tcp'
  unit_id: number; rated_kw: number; bus_id?: string; host?: string; port?: number
}
export interface CommissioningBindingsRequest { hardware_profile_hash: string; bindings: DeviceBindingRequest[] }
export interface CommissioningBindingsResult { binding_digest: string; digest_changed: boolean; binding_count: number }
export interface CommissioningReportDevice extends Partial<DeviceBindingRequest> { device_id: string; preflight?: { passed: boolean; rtt_ms: number; reason: string } }
export interface CommissioningReport {
  schema_version: number; report_id: string; site_id: string; generated_at_utc: string
  hardware_profile_hash: string; binding_digest: string; control_enable_eligible: boolean
  gates: Record<string, { status: string; reason?: string; consecutive_good_cycles?: number; required_good_cycles?: number }>
  devices: CommissioningReportDevice[]; report_sha256: string
}

/** RL07 */
export type OtaStage = 'idle' | 'offered' | 'downloading' | 'verified' | 'preflight_passed' | 'waiting_maintenance' | 'deferred' | 'installing'
  | 'pending_reboot' | 'boot_trial' | 'confirmed' | 'rollback' | 'reported' | 'cancelled' | 'failed'
export const OTA_CANCELABLE: readonly string[] = ['offered', 'downloading', 'verified', 'preflight_passed', 'waiting_maintenance', 'deferred']
export const OTA_MAINTENANCE: readonly string[] = ['preflight_passed', 'deferred']
export interface OtaJobSnapshot {
  stage: OtaStage | string; job_id: string; source?: string; release_id: string; target_version: string
  artifact_sha256: string; artifact_bytes: number; target_slot: string; active_slot: string; last_good_slot: string
  progress_percent: number; boot_attempts_used: number; max_boot_attempts: number
  error_code: string; error_detail: string; revision: number; stage_entered_at_ms: number
}
export interface OtaJobsStatus {
  current_version: string; last_good_version: string; active_slot: string; inactive_slot: string; last_good_slot: string
  candidate_version: string; current_job: OtaJobSnapshot | null; recent_jobs: OtaJobSnapshot[]
}
export interface OtaJobRequest {
  job_id: string; idempotency_key: string; release_id: string; target_version: string
  artifact_sha256: string; artifact_bytes: number; max_boot_attempts?: number
}
export interface OtaWriteResult { status?: string; accepted?: boolean; idempotent_replay?: boolean; reason?: string; stage?: string; job_id?: string; revision?: number }
