<script setup lang="ts">
import { computed, onMounted } from 'vue'
import { api } from '../api/client'
import type { TelemetryPoint } from '../api/types'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import PowerFlowCard from '../components/PowerFlowCard.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { useAsync } from '../composables/useAsync'
import { formatPoint, formatUtc } from '../format'
import { useLabels } from '../i18n/labels'
import { activeAlarms, refreshShell, shell } from '../stores/shell'

const { pointLabel, state } = useLabels()
const telemetry = useAsync(() => api.getTelemetry())
const caps = useAsync(() => api.getCapabilities()) // chỉ phục vụ ô "Kết nối thiết bị"; lỗi hiện là —
const groups = ['pv', 'pcc', 'load', 'bess'] as const
const byGroup = computed(() => {
  const map: Record<string, TelemetryPoint[]> = {}
  for (const g of groups) map[g] = []
  for (const p of telemetry.data.value?.points ?? []) map[p.group]?.push(p)
  return map
})
const firstError = computed(() => telemetry.error.value ?? shell.alarmsError ?? shell.vpnError)
const loading = computed(() => telemetry.loading.value)
const groupSummary = (g: 'pv' | 'pcc') => {
  const p = byGroup.value[g]?.[0]
  return p ? (p.quality === 'GOOD' ? formatPoint(p) : `— · ${p.quality}`) : '—'
}
const portsSummary = computed(() => {
  const c = caps.data.value
  if (!c) return '—'
  const all = [...c.rs485, ...c.ethernet]
  return `${all.filter((p) => p.status_usable).length}/${all.length}`
})
const level = computed<'ok' | 'warn' | 'err'>(() => {
  if (firstError.value || activeAlarms.value.some((a) => a.severity === 'critical')) return 'err'
  if (activeAlarms.value.length > 0 || (shell.vpn && shell.vpn.ipsec.state !== 'established')) return 'warn'
  return 'ok'
})
function refresh() { void telemetry.run(); void caps.run(); void refreshShell() }
onMounted(() => { void telemetry.run(); void caps.run() }) // shell tự nạp alarms/vpn khi mount
</script>
<template>
  <section>
    <PageHeader :title="$t('shell.siteSolar')" :desc="$t('pageDesc.dashboard')" :loading="loading" @refresh="refresh" />
    <ErrorBanner :error="firstError" />
    <div class="hg-logger-quick" data-testid="quick-nav">
      <RouterLink to="/devices"><b>{{ $t('quick.pv') }}</b><span>{{ groupSummary('pv') }}</span></RouterLink>
      <RouterLink to="/control"><b>{{ $t('quick.pcc') }}</b><span>{{ groupSummary('pcc') }}</span></RouterLink>
      <RouterLink to="/ports"><b>{{ $t('quick.devices') }}</b><span data-testid="quick-ports">{{ portsSummary }} {{ $t('quick.portsOk') }}</span></RouterLink>
    </div>
    <div class="status-strip" data-testid="status-strip">
      <span class="st"><span class="dot" :class="level === 'ok' ? '' : level" />{{ $t(level === 'ok' ? 'strip.ok' : level === 'warn' ? 'strip.attention' : 'strip.fault') }}</span>
      <span class="sep" />
      <span class="meta">{{ $t('dash.vpn') }}: {{ shell.vpn ? `${state('vpnState', shell.vpn.ipsec.state)} · ${shell.vpn.uplink.active ?? '—'}` : '—' }}</span>
      <span class="sep" />
      <RouterLink class="meta" to="/alarms">{{ $t('dash.alarms') }}: {{ shell.alarms ? activeAlarms.length : '—' }}</RouterLink>
      <span class="sp" />
      <span class="fresh" data-testid="fresh">{{ $t('strip.updated') }}: {{ telemetry.data.value ? formatUtc(telemetry.data.value.sampled_utc_ms) : '—' }}</span>
    </div>
    <div v-if="telemetry.loading.value" class="muted">{{ $t('common.loading') }}</div>
    <div class="grid kpis">
      <div v-for="g in groups" :key="g" class="card kpi" :class="`kpi-${g}`" :data-testid="`group-${g}`">
        <div class="kpi-label">{{ $t(`dash.${g}`) }}</div>
        <div v-for="p in byGroup[g]" :key="p.id" class="kpi-point">
          <div class="kpi-name" :title="p.id">{{ pointLabel(p.id) }}</div>
          <strong class="kpi-value" data-testid="point-value">{{ formatPoint(p) }}</strong>
          <QualityBadge :quality="p.quality" :age-ms="p.age_ms" />
        </div>
      </div>
    </div>
    <div class="hg-ov-grid">
      <PowerFlowCard :points="telemetry.data.value?.points ?? []" />
      <div class="card" data-testid="summary">
        <div class="kpi-label">{{ $t('dash.alarms') }}</div>
        <div class="row"><strong class="kpi-value">{{ shell.alarms ? activeAlarms.length : '—' }}</strong>
          <RouterLink class="linkbtn" to="/alarms">{{ $t('extra.openAlarms') }}</RouterLink></div>
        <hr />
        <div class="kpi-label">{{ $t('dash.vpn') }} &amp; {{ $t('dash.uplink') }}</div>
        <dl v-if="shell.vpn" class="kv-grid">
          <div><dt>{{ $t('extra.status') }}</dt><dd :data-state="shell.vpn.ipsec.state">{{ state('vpnState', shell.vpn.ipsec.state) }}</dd></div>
          <div><dt>{{ $t('net.sas') }}</dt><dd>{{ shell.vpn.ipsec.child_sas }}</dd></div>
          <div><dt>{{ $t('net.active') }}</dt><dd>{{ shell.vpn.uplink.active ?? '—' }}</dd></div>
          <div><dt>{{ $t('extra.failoverState') }}</dt><dd>{{ state('failoverState', shell.vpn.uplink.failover_state) }}</dd></div>
        </dl>
        <span v-else class="muted">—</span>
        <RouterLink class="linkbtn" to="/network">{{ $t('extra.openNetwork') }}</RouterLink>
      </div>
    </div>
  </section>
</template>
