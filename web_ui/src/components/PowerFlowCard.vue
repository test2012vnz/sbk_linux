<script setup lang="ts">
import { computed, ref } from 'vue'
import type { TelemetryPoint } from '../api/types'
import { formatPoint } from '../format'
import { sceneSvg, cardSpecs } from '../scene/isoScene'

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

// Hình học 3D là hằng số (không chứa dữ liệu API) nên chèn bằng v-html an toàn.
const scene = sceneSvg()
const cards = cardSpecs()
const mode = ref<'3d' | '2d'>('3d')
const full = ref(false)
const num = (key: string): number | null => {
  const p = byGroup.value.get(key)
  return p?.quality === 'GOOD' && p.value !== null && Number.isFinite(p.value) ? p.value : null
}
const socPoint = computed(() => props.points.find((p) => p.id === 'bess.soc'))
const soc = computed(() => (socPoint.value?.quality === 'GOOD' && socPoint.value.value !== null && Number.isFinite(socPoint.value.value) ? Math.max(0, Math.min(100, socPoint.value.value)) : null))
// Quy ước dấu (theo mẫu): pcc > 0 = mua lưới, bess > 0 = xả. Chỉ điểm GOOD mới chạy animation.
const EPS = 0.05
const flowAttr = computed(() => {
  const out: string[] = []
  const pv = num('pv'), load = num('load'), grid = num('pcc'), bat = num('bess')
  if (pv !== null && pv > EPS) out.push('pv:rev')
  if (load !== null && load > EPS) out.push('load:fwd')
  if (grid !== null && Math.abs(grid) > EPS) { const d = grid > 0 ? 'fwd' : 'rev'; out.push(`grid:${d}`, `b1:${d}`, `b2:${d}`) }
  if (bat !== null && Math.abs(bat) > EPS) out.push(bat < 0 ? 'bess:fwd' : 'bess:rev')
  return out.join(' ')
})
const selfPct = computed(() => {
  const pv = num('pv'), load = num('load')
  if (pv === null || load === null || load <= 0) return null
  return Math.round(Math.max(0, Math.min(1, pv / load)) * 100)
})
const cardKind: Record<string, string> = { pv: 'node.pv', pcc: 'node.grid', load: 'node.load', bess: 'node.bat' }
const balance = [['pv', 'node.pv'], ['pcc', 'node.grid'], ['load', 'node.load'], ['bess', 'node.bat']] as const
</script>
<template>
  <div class="card dia-wrap" :class="{ full }" :data-hg-view="mode" data-testid="power-flow">
    <div class="dia-head">
      <h3>{{ $t('extra.flow') }}</h3>
      <div class="dia-tools">
        <div class="seg" role="group" :aria-label="$t('dia.view')">
          <button type="button" data-testid="view-3d" :aria-pressed="mode === '3d'" @click="mode = '3d'">3D</button>
          <button type="button" data-testid="view-2d" :aria-pressed="mode === '2d'" @click="mode = '2d'">2D</button>
        </div>
        <button type="button" class="btn" data-testid="dia-expand" :aria-expanded="full" @click="full = !full">{{ full ? $t('dia.collapse') : $t('dia.expand') }}</button>
      </div>
    </div>
    <div v-show="mode === '3d'" class="dia-scroll" data-testid="dia-3d" :data-fl="flowAttr">
      <svg class="dia" viewBox="0 20 1300 890" role="img" :aria-label="$t('extra.flow')">
        <g v-html="scene" />
        <g v-for="c in cards" :key="c.key" class="node" :data-testid="`card-${c.key}`" :data-quality="view(c.key).quality">
          <line class="lbl-c" :x1="c.ax" :y1="c.ay" :x2="c.cx" :y2="c.cy" :stroke="c.color" stroke-width="1.2" stroke-dasharray="3 3" />
          <rect :x="c.x" :y="c.y" :width="c.w" :height="c.h" rx="12" fill="var(--surface)" :stroke="c.color" stroke-opacity=".5" filter="url(#cardsh)" />
          <rect :x="c.x" :y="c.y + 12" width="4" :height="c.h - 24" rx="2" :fill="c.color" />
          <text class="lbl-t" :x="c.x + 16" :y="c.y + 22">{{ $t(cardKind[c.key]!) }}</text>
          <text class="lbl-v" :x="c.x + 16" :y="c.y + 46" data-testid="card-value">{{ view(c.key).text }}</text>
          <text class="lbl-k" :x="c.x + 16" :y="c.y + 64">{{ view(c.key).good ? '' : $t(`quality.${view(c.key).quality}`) }}</text>
          <template v-if="c.soc">
            <text class="lbl-k" :x="c.x + 16" :y="c.y + 82" data-testid="card-soc">SOC {{ soc === null ? '—' : `${soc}%` }}</text>
            <rect :x="c.x + 80" :y="c.y + 75" :width="90" height="7" rx="3.5" fill="var(--line)" />
            <rect v-if="soc !== null" :x="c.x + 80" :y="c.y + 75" :width="90 * soc / 100" height="7" rx="3.5" :fill="c.color" />
          </template>
        </g>
      </svg>
    </div>
    <div v-show="mode === '2d'" class="hg-flow" role="group" :aria-label="$t('extra.flow')">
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
    <div class="hg-summary" data-testid="self-suff">
      <span>{{ $t('dia.self') }}</span>
      <div class="hg-scale"><i :style="{ width: (selfPct ?? 0) + '%' }" /></div>
      <b data-testid="self-pct">{{ selfPct === null ? '—' : `${selfPct}%` }}</b>
    </div>
    <details class="hg-bal" data-testid="balance">
      <summary>{{ $t('dia.balance') }}</summary>
      <div v-for="r in balance" :key="r[0]" class="hg-bal-row"><span>{{ $t(r[1]) }}</span><b>{{ view(r[0]).text }}</b></div>
    </details>
  </div>
</template>
