<script setup lang="ts">
import type { Quality } from '../api/types'
defineProps<{ quality: Quality; ageMs?: number | null }>()
</script>
<template>
  <span class="badge" :class="`q-${quality.toLowerCase()}`" data-testid="quality">
    {{ $t(`quality.${quality}`) }}<template v-if="ageMs != null && quality !== 'GOOD'"> · {{ $t('quality.age') }} {{ Math.round(ageMs / 1000) }}s</template>
  </span>
</template>
