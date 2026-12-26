<script setup lang="ts">
import { computed, onMounted } from 'vue'
import { ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { TelemetryPoint } from '../api/types'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import DailyPowerChart from '../components/DailyPowerChart.vue'
import PowerFlowCard from '../components/PowerFlowCard.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { canAck } from '../stores/session'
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
  return p ? (p.quality === 'GOOD' ? formatPoint(p) : `— · ${state('quality', p.quality)}`) : '—'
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
const icons: Record<string, string> = {
  pv: 'M4 12h16l2 9H2l2-9Zm5 0-1 9m7-9 1 9M4 16.5h16M8.5 8a3.5 3.5 0 0 1 7 0M12 1v1',
  pcc: 'M12 2 6 22M12 2l6 20M3 7h18M2 12h20M8 12l9 8M16 12l-9 8',
  load: 'M3 20V4h4l.7 8 6.3-4v4l7-4v12H3Z',
  bess: 'M22 10v4M6 10v4m4-4v4m4-4v4M4 6h14a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2z'
}
const split = (p: TelemetryPoint) => (p.quality === 'GOOD' && p.value !== null && Number.isFinite(p.value) ? { n: String(p.value), u: p.unit } : { n: '—', u: '' })
const unacked = computed(() => activeAlarms.value.filter((a) => !a.acked))
const ackError = ref<ApiError | null>(null)
async function ack(id: string) {
  ackError.value = null
  try { await api.ackAlarm(id); await refreshShell() } catch (e) { ackError.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
function refresh() { void telemetry.run(); void caps.run(); void refreshShell(); chart.value?.reload() }
const chart = ref<{ reload: () => void } | null>(null)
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
        <div class="lab"><span class="ic" aria-hidden="true"><svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"><path :d="icons[g]" /></svg></span>{{ $t(`dash.${g}`) }}</div>
        <div v-for="p in byGroup[g]" :key="p.id" class="kpi-point">
          <div class="kpi-name" :title="p.id">{{ pointLabel(p.id) }}</div>
          <strong class="val" data-testid="point-value">{{ split(p).n }} <small>{{ split(p).u }}</small></strong>
          <QualityBadge v-if="p.quality !== 'GOOD'" :quality="p.quality" :age-ms="p.age_ms" />
        </div>
        <div class="sub">{{ $t(`dx.sub.${g}`) }}</div>
      </div>
    </div>
    <div class="hg-ov-grid">
      <PowerFlowCard :points="telemetry.data.value?.points ?? []" />
      <div class="card" data-testid="summary">
        <div class="row" style="justify-content:space-between"><h3 style="margin:0">{{ $t('dx.activeAlarms') }}</h3><RouterLink class="linkbtn" to="/alarms">{{ $t('dx.viewAll') }} ›</RouterLink></div>
        <ErrorBanner :error="ackError" />
        <div v-for="a in unacked" :key="a.id" class="dash-alarm" data-testid="dash-alarm">
          <div class="row"><span class="badge" :class="`sev-${a.severity}`">{{ state('severity', a.severity) }}</span><span>{{ formatUtc(a.raised_utc_ms) }}</span>
            <span class="sp" /><button type="button" :disabled="!canAck" data-testid="dash-ack" @click="ack(a.id)">{{ $t('dx.ack') }}</button></div>
          <div>{{ a.text }}</div>
        </div>
        <p v-if="shell.alarms && unacked.length === 0" class="muted" data-testid="dash-no-alarm">{{ $t('dx.noActive') }}</p>
        <span v-else-if="!shell.alarms" class="muted">—</span>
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
    <DailyPowerChart ref="chart" />
  </section>
</template>
