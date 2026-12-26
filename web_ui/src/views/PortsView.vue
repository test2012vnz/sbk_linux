<script setup lang="ts">
defineProps<{ embedded?: boolean }>()
import { onMounted, ref } from 'vue'
import { api } from '../api/client'
import EmptyState from '../components/EmptyState.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { useLabels } from '../i18n/labels'

const { state } = useLabels()
const kinds = ['rs485', 'ethernet', 'digital_inputs', 'digital_outputs', 'analog_inputs', 'can_buses'] as const
type Kind = (typeof kinds)[number]
const caps = useAsync(() => api.getCapabilities())
const tab = ref<Kind>('rs485')
const refresh = () => caps.run()
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('ports.title')" :desc="$t('pageDesc.ports')" :loading="caps.loading.value" @refresh="refresh" />
    <ErrorBanner :error="caps.error.value" />
    <div v-if="caps.loading.value" class="muted">{{ $t('common.loading') }}</div>
    <template v-if="caps.data.value">
      <div class="stat-strip" data-testid="ports-summary">
        <span v-if="caps.data.value.profile_id"><b>{{ $t('ports.profile') }}</b> {{ caps.data.value.profile_id }}</span>
        <span v-for="k in kinds" :key="k"><b>{{ $t(`ports.${k}`) }}</b> {{ caps.data.value[k].length }}</span>
      </div>
      <div class="tabs">
        <button v-for="k in kinds" :key="k" type="button" :class="{ active: tab === k }" :data-testid="`tab-${k}`" @click="tab = k">
          {{ $t(`ports.${k}`) }} ({{ caps.data.value[k].length }})
        </button>
      </div>
      <EmptyState v-if="caps.data.value[tab].length === 0" data-testid="empty">{{ $t('ports.empty') }}</EmptyState>
      <div class="grid grid-3">
        <div v-for="port in caps.data.value[tab]" :key="port.id" class="card port" data-testid="port-card" :data-port-id="port.id">
          <div class="row between"><h3>{{ port.id }}</h3>
            <span class="badge" :class="port.status_usable ? 'q-good' : 'q-stale'" data-testid="port-usable">{{ port.status_usable ? $t('ports.usable') : $t('ports.unusable') }}</span></div>
          <dl class="kv-grid">
            <div><dt>{{ $t('ports.availability') }}</dt><dd>{{ state('avail', port.availability) }}</dd></div>
            <div v-if="port.carrier"><dt>{{ $t('ports.carrier') }}</dt>
              <dd><span class="dot" :class="`dot-${port.carrier}`" />{{ state('link', port.carrier) }}</dd></div>
          </dl>
          <div v-if="port.status_reason" class="muted">{{ port.status_reason }}</div>
        </div>
      </div>
    </template>
  </section>
</template>
