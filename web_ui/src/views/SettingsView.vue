<script setup lang="ts">
import { ref } from 'vue'
import SystemView from './SystemView.vue'
import NetworkVpnView from './NetworkVpnView.vue'
import SupportSessionsView from './SupportSessionsView.vue'
import CommissioningView from './CommissioningView.vue'
import OtaJobsView from './OtaJobsView.vue'

const tabs = ['system', 'network', 'support', 'commissioning', 'ota'] as const
const tab = ref<(typeof tabs)[number]>('system')
</script>
<template>
  <section>
    <div class="subtabs" role="tablist" :aria-label="$t('tabs.label')">
      <button v-for="t in tabs" :key="t" type="button" role="tab" :data-testid="`tab-${t}`" :aria-selected="tab === t" @click="tab = t">{{ $t(`tabs.${t}`) }}</button>
    </div>
    <SystemView v-if="tab === 'system'" embedded />
    <NetworkVpnView v-else-if="tab === 'network'" embedded />
    <SupportSessionsView v-else-if="tab === 'support'" embedded />
    <CommissioningView v-else-if="tab === 'commissioning'" embedded />
    <OtaJobsView v-else-if="tab === 'ota'" embedded />
  </section>
</template>
