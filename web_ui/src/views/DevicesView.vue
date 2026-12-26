<script setup lang="ts">
import { onMounted } from 'vue'
import { api } from '../api/client'
import ErrorBanner from '../components/ErrorBanner.vue'
import QualityBadge from '../components/QualityBadge.vue'
import { useAsync } from '../composables/useAsync'

const devices = useAsync(() => api.getDevices())
onMounted(() => { void devices.run() })
</script>
<template>
  <section>
    <h2>{{ $t('devices.title') }}</h2>
    <ErrorBanner :error="devices.error.value" />
    <table v-if="devices.data.value">
      <thead><tr><th>ID</th><th>{{ $t('devices.bus') }}</th><th>{{ $t('devices.profile') }}</th><th>{{ $t('devices.poll') }}</th><th /></tr></thead>
      <tbody>
        <tr v-for="d in devices.data.value" :key="d.id" data-testid="device-row">
          <td>{{ d.id }}</td><td>{{ d.bus_id }}</td><td>{{ d.profile }}</td><td>{{ d.poll_state }}</td>
          <td><QualityBadge :quality="d.quality" :age-ms="d.age_ms" /></td>
        </tr>
        <tr v-if="devices.data.value.length === 0"><td colspan="5" class="muted">{{ $t('devices.empty') }}</td></tr>
      </tbody>
    </table>
  </section>
</template>
