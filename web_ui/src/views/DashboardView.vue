<script setup lang="ts">
import { computed, onMounted } from 'vue'
import { api } from '../api/client'
import type { TelemetryPoint } from '../api/types'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import PowerFlowCard from '../components/PowerFlowCard.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { useAsync } from '../composables/useAsync'
import { formatPoint } from '../format'
import { useLabels } from '../i18n/labels'

const { pointLabel, state } = useLabels()
const telemetry = useAsync(() => api.getTelemetry())
const alarms = useAsync(() => api.getAlarms())
const vpn = useAsync(() => api.getVpnStatus())
const groups = ['pv', 'pcc', 'load', 'bess'] as const
const byGroup = computed(() => {
  const map: Record<string, TelemetryPoint[]> = {}
  for (const g of groups) map[g] = []
  for (const p of telemetry.data.value?.points ?? []) map[p.group]?.push(p)
  return map
})
const firstError = computed(() => telemetry.error.value ?? alarms.error.value ?? vpn.error.value)
const active = computed(() => (alarms.data.value ?? []).filter((a) => !a.acked).length)
const loading = computed(() => telemetry.loading.value || alarms.loading.value || vpn.loading.value)
function refresh() { void telemetry.run(); void alarms.run(); void vpn.run() }
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader :title="$t('dash.title')" :desc="$t('pageDesc.dashboard')" :loading="loading" @refresh="refresh" />
    <ErrorBanner :error="firstError" />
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
    <div class="grid-2">
      <PowerFlowCard :points="telemetry.data.value?.points ?? []" />
      <div class="card" data-testid="summary">
        <div class="stat-block">
          <div class="kpi-label">{{ $t('dash.alarms') }}</div>
          <div class="row"><strong class="kpi-value">{{ alarms.data.value ? active : '—' }}</strong>
            <RouterLink class="linkbtn" to="/alarms">{{ $t('extra.openAlarms') }}</RouterLink></div>
        </div>
        <hr />
        <div class="kpi-label">{{ $t('dash.vpn') }} &amp; {{ $t('dash.uplink') }}</div>
        <dl v-if="vpn.data.value" class="kv-grid">
          <div><dt>{{ $t('extra.status') }}</dt><dd :data-state="vpn.data.value.ipsec.state">{{ state('vpnState', vpn.data.value.ipsec.state) }}</dd></div>
          <div><dt>{{ $t('net.sas') }}</dt><dd>{{ vpn.data.value.ipsec.child_sas }}</dd></div>
          <div><dt>{{ $t('net.active') }}</dt><dd>{{ vpn.data.value.uplink.active ?? '—' }}</dd></div>
          <div><dt>{{ $t('extra.failoverState') }}</dt><dd>{{ state('failoverState', vpn.data.value.uplink.failover_state) }}</dd></div>
        </dl>
        <span v-else class="muted">—</span>
        <RouterLink class="linkbtn" to="/network">{{ $t('extra.openNetwork') }}</RouterLink>
      </div>
    </div>
  </section>
</template>
