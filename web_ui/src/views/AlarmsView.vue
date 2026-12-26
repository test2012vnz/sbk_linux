<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { Alarm } from '../api/types'
import EmptyState from '../components/EmptyState.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { canAck } from '../stores/session'

const alarms = useAsync(() => api.getAlarms())
const error = ref<ApiError | null>(null)
async function ack(alarm: Alarm) {
  error.value = null
  try { await api.ackAlarm(alarm); await alarms.run() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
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
        <tr v-for="a in alarms.data.value" :key="`${a.rule_id}:${a.occurrence_id}`" data-testid="alarm-row">
          <td>{{ a.rule_id }}</td><td>{{ a.occurrence_id }}</td><td>{{ $t('alarms.rule', { rule: a.rule_id, rev: a.rule_revision, occ: a.occurrence_id }) }}</td>
          <td>
            <span v-if="a.acknowledged" class="muted">{{ $t('alarms.acked') }}</span>
            <button v-else type="button" :disabled="!canAck" data-testid="alarm-ack" @click="ack(a)">{{ $t('alarms.ack') }}</button>
          </td>
        </tr>
      </tbody>
    </table>
    <EmptyState v-if="alarms.data.value && alarms.data.value.length === 0">{{ $t('alarms.empty') }}</EmptyState>
  </section>
</template>
