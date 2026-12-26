import type { EthernetConfig } from './api/types'

export function isIPv4(value: string): boolean {
  const parts = value.split('.')
  return parts.length === 4 && parts.every((p) => /^(0|[1-9]\d{0,2})$/.test(p) && Number(p) <= 255)
}

export type NetIssue = { port: string; field: 'address' | 'prefix' | 'gateway' | 'role'; key: 'invalidAddress' | 'invalidPrefix' | 'invalidGateway' | 'duplicateRole' }

/** Kiểm cục bộ trước khi gửi; backend vẫn là nơi quyết định cuối cùng. Port ID là chuỗi do backend cấp. */
export function validateNetwork(ports: EthernetConfig[]): NetIssue[] {
  const issues: NetIssue[] = []
  const wan = ports.filter((p) => p.role === 'wan')
  if (wan.length > 1) for (const p of wan) issues.push({ port: p.id, field: 'role', key: 'duplicateRole' })
  const seen = new Set<string>()
  for (const p of ports) {
    if (seen.has(p.id)) issues.push({ port: p.id, field: 'role', key: 'duplicateRole' })
    seen.add(p.id)
    if (p.role === 'unused' || p.mode === 'dhcp') continue
    if (!isIPv4(p.address)) issues.push({ port: p.id, field: 'address', key: 'invalidAddress' })
    if (!Number.isInteger(p.prefix) || p.prefix < 1 || p.prefix > 32) issues.push({ port: p.id, field: 'prefix', key: 'invalidPrefix' })
    if (p.gateway !== '' && !isIPv4(p.gateway)) issues.push({ port: p.id, field: 'gateway', key: 'invalidGateway' })
  }
  return issues
}
