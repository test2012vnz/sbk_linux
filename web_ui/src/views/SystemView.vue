<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { BackupPreview } from '../api/types'
import ErrorBanner from '../components/ErrorBanner.vue'
import { useAsync } from '../composables/useAsync'
import { formatUtc } from '../format'
import { canAdmin } from '../stores/session'

const ota = useAsync(() => api.getOta())
const support = useAsync(() => api.getSupportSessions())
const preview = ref<BackupPreview | null>(null)
const current = ref('')
const next = ref('')
const done = ref(false)
const error = ref<ApiError | null>(null)
async function guard(fn: () => Promise<void>) {
  error.value = null
  try { await fn() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
const doPreview = () => guard(async () => { preview.value = await api.previewBackup() })
const doChange = () => guard(async () => {
  await api.changePassword(current.value, next.value)
  current.value = ''; next.value = ''; done.value = true
})
onMounted(() => { void ota.run(); void support.run() })
</script>
<template>
  <section>
    <h2>{{ $t('system.title') }}</h2>
    <ErrorBanner :error="error ?? ota.error.value ?? support.error.value" />
    <div class="card"><h3>{{ $t('system.ota') }}</h3>
      <span v-if="ota.data.value">{{ ota.data.value.state }} · {{ ota.data.value.version ?? '—' }}</span></div>
    <div class="card"><h3>{{ $t('system.backup') }}</h3>
      <button type="button" :disabled="!canAdmin" data-testid="backup-preview" @click="doPreview">{{ $t('system.preview') }}</button>
      <span v-if="preview"> {{ preview.entries }} / {{ preview.bytes }} B</span></div>
    <form class="card" @submit.prevent="doChange"><h3>{{ $t('system.password') }}</h3>
      <label>{{ $t('system.current') }}<input v-model="current" type="password" autocomplete="current-password" /></label>
      <label>{{ $t('system.next') }}<input v-model="next" type="password" autocomplete="new-password" /></label>
      <button class="primary" type="submit" :disabled="!current || !next">{{ $t('system.change') }}</button>
      <span v-if="done" class="muted">{{ $t('system.done') }}</span></form>
    <div class="card"><h3>{{ $t('system.support') }}</h3>
      <div v-for="s in support.data.value ?? []" :key="s.id">{{ s.id }} · {{ s.state }} · {{ formatUtc(s.expires_utc_ms) }}</div></div>
  </section>
</template>
