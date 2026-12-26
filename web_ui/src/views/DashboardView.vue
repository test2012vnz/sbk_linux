<script setup lang="ts">
import { computed, onMounted } from 'vue'
import { api } from '../api/client'
import type { TelemetryPoint } from '../api/types'
import ErrorBanner from '../components/ErrorBanner.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { useAsync } from '../composables/useAsync'
import { formatPoint } from '../format'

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
onMounted(() => { void telemetry.run(); void alarms.run(); void vpn.run() })
</script>
<template>
  <section>
    <h2>{{ $t('dash.title') }}</h2>
    <ErrorBanner :error="firstError" />
    <div v-if="telemetry.loading.value" class="muted">{{ $t('common.loading') }}</div>
    <div class="grid">
      <div v-for="g in groups" :key="g" class="card" :data-testid="`group-${g}`">
        <h3>{{ $t(`dash.${g}`) }}</h3>
        <div v-for="p in byGroup[g]" :key="p.id" class="kv">
          <span>{{ p.id }}</span>
          <strong data-testid="point-value">{{ formatPoint(p) }}</strong>
          <QualityBadge :quality="p.quality" :age-ms="p.age_ms" />
        </div>
      </div>
      <div class="card" data-testid="summary">
        <h3>{{ $t('dash.alarms') }}</h3>
        <strong v-if="alarms.data.value">{{ active }}</strong><span v-else>—</span>
        <h3>{{ $t('dash.vpn') }}</h3>
        <span v-if="vpn.data.value">{{ vpn.data.value.ipsec.state }} · {{ $t('dash.uplink') }}: {{ vpn.data.value.uplink.active ?? '—' }}</span><span v-else>—</span>
      </div>
    </div>
  </section>
</template>
