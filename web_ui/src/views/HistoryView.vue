<script setup lang="ts">
defineProps<{ embedded?: boolean }>()
import { ref } from 'vue'
import { api, ApiError } from '../api/client'
import { HISTORY_MAX_LIMIT, type HistoryPage } from '../api/types'
import EmptyState from '../components/EmptyState.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { formatUtc } from '../format'

const PAGE_LIMIT = 50
const series = ref('pv.power')
const from = ref(new Date(Date.now() - 86400000).toISOString().slice(0, 16))
const to = ref(new Date().toISOString().slice(0, 16))
const page = ref<HistoryPage | null>(null)
const cursors = ref<(string | undefined)[]>([undefined]) // cursor của từng trang đã duyệt, không giữ dữ liệu cũ
const index = ref(0)
const error = ref<ApiError | null>(null)
const loading = ref(false)

async function fetchAt(i: number) {
  loading.value = true
  error.value = null
  try {
    const result = await api.getHistory({
      series: series.value, from_utc_ms: Date.parse(from.value + 'Z'), to_utc_ms: Date.parse(to.value + 'Z'),
      limit: Math.min(PAGE_LIMIT, HISTORY_MAX_LIMIT), cursor: cursors.value[i]
    })
    page.value = result // thay thế, không cộng dồn
    index.value = i
    cursors.value[i + 1] = result.next_cursor ?? undefined
  } catch (e) { page.value = null; error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
  finally { loading.value = false }
}
function load() { cursors.value = [undefined]; return fetchAt(0) }
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('history.title')" :desc="$t('pageDesc.history')" :loading="loading" @refresh="load" />
    <form class="card row" @submit.prevent="load">
      <label>{{ $t('history.series') }}<input v-model="series" data-testid="series" /></label>
      <label>{{ $t('history.from') }}<input v-model="from" type="datetime-local" /></label>
      <label>{{ $t('history.to') }}<input v-model="to" type="datetime-local" /></label>
      <button class="primary" type="submit" data-testid="history-load">{{ $t('history.load') }}</button>
    </form>
    <ErrorBanner :error="error" />
    <div v-if="loading" class="muted">{{ $t('common.loading') }}</div>
    <template v-if="page">
      <table>
        <thead><tr><th>{{ $t('history.time') }}</th><th>{{ $t('history.value') }}</th><th /></tr></thead>
        <tbody>
          <tr v-for="r in page.rows" :key="r.utc_ms" data-testid="history-row">
            <td>{{ formatUtc(r.utc_ms) }}</td>
            <td>{{ r.quality === 'GOOD' && r.value !== null ? r.value : '—' }}</td>
            <td><QualityBadge :quality="r.quality" /></td>
          </tr>
        </tbody>
      </table>
      <EmptyState v-if="page.rows.length === 0">{{ $t('history.empty') }}</EmptyState>
      <div class="row pager">
        <button type="button" :disabled="index === 0" data-testid="history-prev" @click="fetchAt(index - 1)">{{ $t('history.prev') }}</button>
        <span data-testid="history-page">{{ $t('history.page') }} {{ index + 1 }}</span>
        <button type="button" :disabled="!page.next_cursor" data-testid="history-next" @click="fetchAt(index + 1)">{{ $t('history.next') }}</button>
        <span v-if="!page.next_cursor" class="muted" data-testid="history-end">{{ $t('history.end') }}</span>
      </div>
    </template>
  </section>
</template>
