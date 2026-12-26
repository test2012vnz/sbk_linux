<script setup lang="ts">
import { computed } from 'vue'
import type { TelemetryPoint } from '../api/types'
import { formatPoint } from '../format'
import { useLabels } from '../i18n/labels'

const props = defineProps<{ points: TelemetryPoint[] }>()
const { pointLabel } = useLabels()
// Nodes đặt quanh Gateway; không có số lượng cổng/thiết bị nào được suy ra từ đây.
const nodes = [
  { key: 'pv', x: 40, y: 20, labelKey: 'dash.pv' },
  { key: 'pcc', x: 40, y: 150, labelKey: 'dash.pcc' },
  { key: 'load', x: 380, y: 20, labelKey: 'dash.load' },
  { key: 'bess', x: 380, y: 150, labelKey: 'dash.bess' }
] as const
const byGroup = computed(() => {
  const map = new Map<string, TelemetryPoint>()
  for (const p of props.points) if (!map.has(p.group)) map.set(p.group, p)
  return map
})
const view = (key: string) => {
  const p = byGroup.value.get(key)
  return { text: p ? formatPoint(p) : '—', good: p?.quality === 'GOOD', quality: p?.quality ?? 'UNAVAILABLE', id: p ? pointLabel(p.id) : '' }
}
</script>
<template>
  <div class="card flow" data-testid="power-flow">
    <h3>{{ $t('extra.flow') }}</h3>
    <svg viewBox="0 0 500 220" role="img" :aria-label="$t('extra.flow')">
      <defs>
        <marker id="arr" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="6" markerHeight="6" orient="auto-start-reverse"><path d="M0 0L10 5L0 10z" fill="currentColor" /></marker>
      </defs>
      <g class="wire" stroke="currentColor" stroke-width="2" fill="none" marker-end="url(#arr)">
        <path d="M130 55 L215 100" :class="{ dim: !view('pv').good }" />
        <path d="M215 130 L130 175" marker-start="url(#arr)" :class="{ dim: !view('pcc').good }" />
        <path d="M285 100 L370 55" :class="{ dim: !view('load').good }" />
        <path d="M285 130 L370 175" marker-start="url(#arr)" :class="{ dim: !view('bess').good }" />
      </g>
      <g class="flow-hub"><rect x="215" y="85" width="70" height="60" rx="10" /><text x="250" y="120" text-anchor="middle">{{ $t('extra.gateway') }}</text></g>
      <g v-for="n in nodes" :key="n.key" class="flow-node" :class="[`n-${n.key}`, { 'is-bad': !view(n.key).good }]" :data-testid="`flow-${n.key}`" :data-quality="view(n.key).quality">
        <rect :x="n.x" :y="n.y" width="90" height="70" rx="10" />
        <text :x="n.x + 45" :y="n.y + 22" text-anchor="middle" class="flow-label">{{ $t(n.labelKey) }}</text>
        <text :x="n.x + 45" :y="n.y + 48" text-anchor="middle" class="flow-value" data-testid="flow-value">{{ view(n.key).text }}</text>
      </g>
    </svg>
  </div>
</template>
