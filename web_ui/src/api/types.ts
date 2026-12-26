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

export interface Alarm { id: string; severity: 'info' | 'warning' | 'critical'; text: string; raised_utc_ms: number; acked: boolean }
export interface OtaStatus { state: string; version: string | null; staged: boolean }
export interface BackupPreview { entries: number; bytes: number }
export interface SupportSession { id: string; state: string; expires_utc_ms: number }
