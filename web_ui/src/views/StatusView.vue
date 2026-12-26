<script setup lang="ts">
import { ref } from 'vue'
import PortsView from './PortsView.vue'
import NetworkVpnView from './NetworkVpnView.vue'

const tab = ref<'ports' | 'network'>('ports')
const tabs = ['ports', 'network'] as const
</script>
<template>
  <section>
    <div class="subtabs" role="tablist" :aria-label="$t('tabs.label')">
      <button v-for="t in tabs" :key="t" type="button" role="tab" :data-testid="`tab-${t}`" :aria-selected="tab === t" @click="tab = t">{{ $t(`tabs.${t}`) }}</button>
    </div>
    <PortsView v-if="tab === 'ports'" embedded />
    <NetworkVpnView v-else-if="tab === 'network'" embedded />
  </section>
</template>
