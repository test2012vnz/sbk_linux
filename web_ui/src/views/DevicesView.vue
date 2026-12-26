<script setup lang="ts">
import { onMounted } from 'vue'
import { api } from '../api/client'
import EmptyState from '../components/EmptyState.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { useAsync } from '../composables/useAsync'
import { useLabels } from '../i18n/labels'

const { state } = useLabels()
const devices = useAsync(() => api.getDevices())
const refresh = () => devices.run()
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader :title="$t('devices.title')" :desc="$t('pageDesc.devices')" :loading="devices.loading.value" @refresh="refresh" />
    <ErrorBanner :error="devices.error.value" />
    <table v-if="devices.data.value">
      <thead><tr><th>ID</th><th>{{ $t('devices.bus') }}</th><th>{{ $t('devices.profile') }}</th><th>{{ $t('devices.poll') }}</th><th /></tr></thead>
      <tbody>
        <tr v-for="d in devices.data.value" :key="d.id" data-testid="device-row">
          <td>{{ d.id }}</td><td>{{ d.bus_id }}</td><td>{{ d.profile }}</td><td>{{ state('pollState', d.poll_state) }}</td>
          <td><QualityBadge :quality="d.quality" :age-ms="d.age_ms" /></td>
        </tr>
      </tbody>
    </table>
    <EmptyState v-if="devices.data.value && devices.data.value.length === 0">{{ $t('devices.empty') }}</EmptyState>
  </section>
</template>
