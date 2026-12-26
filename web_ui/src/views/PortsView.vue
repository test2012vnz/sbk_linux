<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api } from '../api/client'
import ErrorBanner from '../components/ErrorBanner.vue'
import { useAsync } from '../composables/useAsync'

const kinds = ['rs485', 'ethernet', 'digital_inputs', 'digital_outputs', 'analog_inputs', 'can_buses'] as const
type Kind = (typeof kinds)[number]
const caps = useAsync(() => api.getCapabilities())
const tab = ref<Kind>('rs485')
onMounted(() => { void caps.run() })
</script>
<template>
  <section>
    <h2>{{ $t('ports.title') }}</h2>
    <ErrorBanner :error="caps.error.value" />
    <div v-if="caps.loading.value" class="muted">{{ $t('common.loading') }}</div>
    <template v-if="caps.data.value">
      <p v-if="caps.data.value.profile_id" class="muted">{{ $t('ports.profile') }}: {{ caps.data.value.profile_id }}</p>
      <div class="tabs">
        <button v-for="k in kinds" :key="k" type="button" :class="{ active: tab === k }" :data-testid="`tab-${k}`" @click="tab = k">
          {{ $t(`ports.${k}`) }} ({{ caps.data.value[k].length }})
        </button>
      </div>
      <p v-if="caps.data.value[tab].length === 0" class="muted" data-testid="empty">{{ $t('ports.empty') }}</p>
      <div class="grid">
        <div v-for="port in caps.data.value[tab]" :key="port.id" class="card" data-testid="port-card" :data-port-id="port.id">
          <h3>{{ port.id }}</h3>
          <span class="badge" :class="port.status_usable ? 'q-good' : 'q-stale'" data-testid="port-usable">{{ port.status_usable ? $t('ports.usable') : $t('ports.unusable') }}</span>
          <div v-if="port.carrier" class="muted">{{ $t('ports.carrier') }}: {{ port.carrier }}</div>
          <div v-if="port.status_reason" class="muted">{{ port.status_reason }}</div>
        </div>
      </div>
    </template>
  </section>
</template>
