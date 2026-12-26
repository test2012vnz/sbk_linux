<script setup lang="ts">
import { ref } from 'vue'
import SystemView from './SystemView.vue'
import NetworkVpnView from './NetworkVpnView.vue'

const tab = ref<'system' | 'network'>('system')
const tabs = ['system', 'network'] as const
</script>
<template>
  <section>
    <div class="subtabs" role="tablist" :aria-label="$t('tabs.label')">
      <button v-for="t in tabs" :key="t" type="button" role="tab" :data-testid="`tab-${t}`" :aria-selected="tab === t" @click="tab = t">{{ $t(`tabs.${t}`) }}</button>
    </div>
    <SystemView v-if="tab === 'system'" embedded />
    <NetworkVpnView v-else-if="tab === 'network'" embedded />
  </section>
</template>
