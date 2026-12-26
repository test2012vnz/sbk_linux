<script setup lang="ts">
import type { ApplyState } from '../api/types'
defineProps<{ state: ApplyState }>()
</script>
<template>
  <span class="badge" :class="`a-${state}`" data-testid="apply-state" :data-state="state">{{ $t(`apply.${state}`) }}</span>
</template>
