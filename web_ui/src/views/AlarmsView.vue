<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import ErrorBanner from '../components/ErrorBanner.vue'
import { useAsync } from '../composables/useAsync'
import { formatUtc } from '../format'
import { canAck } from '../stores/session'

const alarms = useAsync(() => api.getAlarms())
const error = ref<ApiError | null>(null)
async function ack(id: string) {
  error.value = null
  try { await api.ackAlarm(id); await alarms.run() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
onMounted(() => { void alarms.run() })
</script>
<template>
  <section>
    <h2>{{ $t('alarms.title') }}</h2>
    <ErrorBanner :error="alarms.error.value ?? error" />
    <table v-if="alarms.data.value">
      <tbody>
        <tr v-for="a in alarms.data.value" :key="a.id" data-testid="alarm-row">
          <td>{{ formatUtc(a.raised_utc_ms) }}</td><td>{{ a.severity }}</td><td>{{ a.text }}</td>
          <td>
            <span v-if="a.acked" class="muted">{{ $t('alarms.acked') }}</span>
            <button v-else type="button" :disabled="!canAck" data-testid="alarm-ack" @click="ack(a.id)">{{ $t('alarms.ack') }}</button>
          </td>
        </tr>
        <tr v-if="alarms.data.value.length === 0"><td class="muted">{{ $t('alarms.empty') }}</td></tr>
      </tbody>
    </table>
  </section>
</template>
