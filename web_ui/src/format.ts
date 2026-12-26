import type { TelemetryPoint } from './api/types'

/** Chỉ điểm GOOD có số hữu hạn mới hiện giá trị; STALE/BAD/UNAVAILABLE luôn là "—", không bao giờ thành 0. */
export function formatPoint(p: Pick<TelemetryPoint, 'value' | 'quality' | 'unit'>): string {
  if (p.quality !== 'GOOD' || p.value === null || !Number.isFinite(p.value)) return '—'
  return `${p.value} ${p.unit}`
}
export function formatUtc(ms: number): string { return new Date(ms).toISOString().replace('T', ' ').slice(0, 19) }
