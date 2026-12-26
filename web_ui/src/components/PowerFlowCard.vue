<script setup lang="ts">
import { computed } from 'vue'
import type { TelemetryPoint } from '../api/types'
import { formatPoint } from '../format'

const props = defineProps<{ points: TelemetryPoint[] }>()
// Icon 26x26 lấy từ HelioGate-Smart-Datalogger-v14.html; chỉ có 4 nhóm điểm đo canonical, không suy ra số thiết bị/cổng.
const units = [
  { key: 'pv', side: 'hg-L', source: 'var(--pv)', to: '/devices', name: 'node.pv', icon: 'M4 12h16l2 9H2l2-9Zm5 0-1 9m7-9 1 9M4 16.5h16M8.5 8a3.5 3.5 0 0 1 7 0M12 1v1M6 3l1 1m11-1-1 1M4 8h1m14 0h1' },
  { key: 'load', side: 'hg-R', source: 'var(--load)', to: '/history', name: 'node.load', icon: 'M3 20V4h4l.7 8 6.3-4v4l7-4v12H3Zm4-4h1m3 0h1m3 0h1' },
  { key: 'pcc', side: 'hg-L', source: 'var(--grid)', to: '/control', name: 'node.grid', icon: 'M12 2 6 22M12 2l6 20M3 7h18M2 12h20M8 12l9 8M16 12l-9 8M4 7v2m16-2v2M3 12v2m18-2v2' },
  { key: 'bess', side: 'hg-R', source: 'var(--bat)', to: '/control', name: 'node.bat', icon: 'M22 10v4M6 10v4m4-4v4m4-4v4M4 6h14a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2z' }
] as const
const byGroup = computed(() => {
  const map = new Map<string, TelemetryPoint>()
  for (const p of props.points) if (!map.has(p.group)) map.set(p.group, p)
  return map
})
const view = (key: string) => {
  const p = byGroup.value.get(key)
  const good = p?.quality === 'GOOD' && p.value !== null && Number.isFinite(p.value)
  return { text: p ? formatPoint(p) : '—', good, quality: p?.quality ?? 'UNAVAILABLE' }
}
</script>
<template>
  <div class="card dia-wrap" data-testid="power-flow">
    <div class="dia-head"><h3>{{ $t('extra.flow') }}</h3></div>
    <div class="hg-flow" role="group" :aria-label="$t('extra.flow')">
      <div class="hg-network">
        <RouterLink v-for="u in units" :key="u.key" :to="u.to" class="hg-unit" :class="[u.side, { 'is-bad': !view(u.key).good }]"
          :style="{ '--source': u.source }" :data-dir="view(u.key).good ? 'on' : 'off'" :data-testid="`flow-${u.key}`" :data-quality="view(u.key).quality">
          <span class="hg-symbol" aria-hidden="true"><svg width="26" height="26" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.55" stroke-linecap="round" stroke-linejoin="round"><path :d="u.icon" /></svg></span>
          <span class="hg-name">{{ $t(u.name) }}</span>
          <span class="hg-number" data-testid="flow-value">{{ view(u.key).text }}</span>
          <span class="hg-action">{{ view(u.key).good ? '' : $t(`quality.${view(u.key).quality}`) }}</span>
          <span class="hg-wire" aria-hidden="true"><i /></span>
        </RouterLink>
        <div class="hg-hub">HelioGate</div>
      </div>
    </div>
  </div>
</template>
