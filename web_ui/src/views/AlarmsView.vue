<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import EmptyState from '../components/EmptyState.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { formatUtc } from '../format'
import { useLabels } from '../i18n/labels'
import { canAck } from '../stores/session'

const { state } = useLabels()
const alarms = useAsync(() => api.getAlarms())
const error = ref<ApiError | null>(null)
async function ack(id: string) {
  error.value = null
  try { await api.ackAlarm(id); await alarms.run() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
const refresh = () => alarms.run()
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader :title="$t('alarms.title')" :desc="$t('pageDesc.alarms')" :loading="alarms.loading.value" @refresh="refresh" />
    <ErrorBanner :error="alarms.error.value ?? error" />
    <table v-if="alarms.data.value">
      <tbody>
        <tr v-for="a in alarms.data.value" :key="a.id" data-testid="alarm-row">
          <td>{{ formatUtc(a.raised_utc_ms) }}</td><td><span class="badge" :class="`sev-${a.severity}`">{{ state('severity', a.severity) }}</span></td><td>{{ a.text }}</td>
          <td>
            <span v-if="a.acked" class="muted">{{ $t('alarms.acked') }}</span>
            <button v-else type="button" :disabled="!canAck" data-testid="alarm-ack" @click="ack(a.id)">{{ $t('alarms.ack') }}</button>
          </td>
        </tr>
      </tbody>
    </table>
    <EmptyState v-if="alarms.data.value && alarms.data.value.length === 0">{{ $t('alarms.empty') }}</EmptyState>
  </section>
</template>
