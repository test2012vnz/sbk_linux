<script setup lang="ts">
import { computed, onMounted, ref, watch } from 'vue'
import { api } from '../api/client'
import type { HistoryRow } from '../api/types'

// Biểu đồ SVG offline (không Chart.js). Dữ liệu duy nhất là api.getHistory; không có mẫu thì chỉ vẽ trục + thông báo.
const SERIES = [
  { key: 'pv', id: 'pv.power', color: 'var(--pv)' },
  { key: 'pcc', id: 'pcc.power', color: 'var(--grid)' },
  { key: 'load', id: 'load.power', color: 'var(--load)' }
] as const
const MAX_PAGES = 3
const day = ref<'today' | 'yesterday'>('today')
const on = ref<Record<string, boolean>>({ pv: true, pcc: true, load: true })
const rows = ref<Record<string, HistoryRow[]>>({ pv: [], pcc: [], load: [] })
const failed = ref(false)
const loading = ref(false)

const W = 720, H = 220, L = 40, R = 30, T = 10, B = 24
function range() {
  const d = new Date(); d.setHours(0, 0, 0, 0)
  const start = d.getTime() - (day.value === 'yesterday' ? 86400000 : 0)
  return { from: start, to: start + 86400000 }
}
async function load() {
  loading.value = true; failed.value = false
  const { from, to } = range()
  try {
    const next: Record<string, HistoryRow[]> = {}
    await Promise.all(SERIES.map(async (s) => {
      const acc: HistoryRow[] = []
      let cursor: string | undefined
      for (let i = 0; i < MAX_PAGES; i++) {
        const page = await api.getHistory({ series: s.id, from_utc_ms: from, to_utc_ms: to, limit: 100, cursor })
        acc.push(...page.rows)
        if (!page.next_cursor) break
        cursor = page.next_cursor
      }
      next[s.key] = acc
    }))
    rows.value = next
  } catch {
    failed.value = true; rows.value = { pv: [], pcc: [], load: [] }
  } finally { loading.value = false }
}
onMounted(load)
watch(day, load)
defineExpose({ reload: load })

// Chỉ mẫu GOOD có số hữu hạn mới được vẽ; mẫu xấu tạo khoảng hở, không bao giờ thành 0.
const good = (r: HistoryRow) => r.quality === 'GOOD' && r.value !== null && Number.isFinite(r.value)
const hasData = computed(() => SERIES.some((s) => (rows.value[s.key] ?? []).some(good)))
const yRange = computed(() => {
  let lo = 0, hi = 1
  for (const s of SERIES) for (const r of rows.value[s.key] ?? []) if (good(r)) { lo = Math.min(lo, r.value!); hi = Math.max(hi, r.value!) }
  return { lo, hi }
})
const sx = (ms: number) => L + ((ms - range().from) / 86400000) * (W - L - R)
const sy = (v: number) => T + ((yRange.value.hi - v) / (yRange.value.hi - yRange.value.lo)) * (H - T - B)
const paths = computed(() => SERIES.map((s) => {
  let d = '', pen = false
  for (const r of [...(rows.value[s.key] ?? [])].sort((a, b) => a.utc_ms - b.utc_ms)) {
    if (!good(r)) { pen = false; continue }
    d += `${pen ? 'L' : 'M'}${sx(r.utc_ms).toFixed(1)} ${sy(r.value!).toFixed(1)} `; pen = true
  }
  return { ...s, d }
}))
// Dải giờ tham chiếu (cao điểm/thấp điểm) là hằng số hiển thị, không đến từ gateway.
const bands = [
  { from: 0, to: 4, cls: 'off' }, { from: 4, to: 9.5, cls: 'off' }, { from: 9.5, to: 11.5, cls: 'peak' }, { from: 11.5, to: 17, cls: 'off' }, { from: 17, to: 20, cls: 'peak' }, { from: 20, to: 24, cls: 'off' }
]
const bx = (h: number) => L + (h / 24) * (W - L - R)
const ticks = computed(() => { const n = 4; return Array.from({ length: n + 1 }, (_, i) => yRange.value.lo + ((yRange.value.hi - yRange.value.lo) * i) / n) })
</script>
<template>
  <div class="card" data-testid="daily-chart">
    <div class="pc-bar">
      <h3 style="margin:0">{{ $t('chart.title') }}</h3>
      <div class="seg" role="group">
        <button type="button" data-testid="pc-today" :aria-pressed="day === 'today'" @click="day = 'today'">{{ $t('chart.today') }}</button>
        <button type="button" data-testid="pc-yesterday" :aria-pressed="day === 'yesterday'" @click="day = 'yesterday'">{{ $t('chart.yesterday') }}</button>
      </div>
    </div>
    <div class="pc-bar">
      <label v-for="s in SERIES" :key="s.key" class="pc-chip"><input v-model="on[s.key]" type="checkbox" :data-testid="`pc-chip-${s.key}`" /><i :style="{ background: s.color }" />{{ $t(`chart.${s.key}`) }}</label>
      <span class="muted" style="font-size:12px">{{ $t('chart.note') }}</span>
    </div>
    <svg class="pc-chart" :viewBox="`0 0 ${W} ${H}`" role="img" :aria-label="$t('chart.title')">
      <rect v-for="(b, i) in bands" :key="i" :x="bx(b.from)" :y="T" :width="bx(b.to) - bx(b.from)" :height="H - T - B" :fill="b.cls === 'peak' ? 'rgba(207,103,99,.07)' : 'rgba(69,169,124,.06)'" :data-band="b.cls" />
      <g v-for="t in ticks" :key="t">
        <line :x1="L" :x2="W - R" :y1="sy(t)" :y2="sy(t)" stroke="var(--line)" stroke-width="1" />
        <text :x="L - 6" :y="sy(t) + 4" text-anchor="end" font-size="10" fill="var(--muted)">{{ Math.round(t) }}</text>
      </g>
      <line :x1="L" :x2="W - R" :y1="sy(0)" :y2="sy(0)" stroke="var(--muted)" stroke-width="1.2" data-testid="pc-zero" />
      <text v-for="h in [0, 6, 12, 18, 24]" :key="h" :x="bx(h)" :y="H - 6" text-anchor="middle" font-size="10" fill="var(--muted)">{{ String(h).padStart(2, '0') }}:00</text>
      <path v-for="p in paths" v-show="on[p.key]" :key="p.key" :d="p.d" fill="none" :stroke="p.color" stroke-width="2" stroke-linejoin="round" :data-testid="`pc-line-${p.key}`" />
      <text v-if="!hasData && !loading" :x="W / 2" :y="H / 2" text-anchor="middle" font-size="13" fill="var(--muted)" data-testid="pc-empty">{{ failed ? $t('chart.failed') : $t('chart.empty') }}</text>
    </svg>
    <div class="muted" style="font-size:12px"><span style="color:rgb(69,169,124)">■</span> {{ $t('chart.offpeak') }} <span style="color:rgb(207,103,99)">■</span> {{ $t('chart.peak') }}</div>
  </div>
</template>
