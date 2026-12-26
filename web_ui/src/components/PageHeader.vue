<script setup lang="ts">
defineProps<{ title: string; desc?: string; loading?: boolean }>()
const emit = defineEmits<{ refresh: [] }>()
</script>
<template>
  <div class="page-header">
    <div>
      <h2>{{ title }}</h2>
      <p v-if="desc" class="muted">{{ desc }}</p>
    </div>
    <div class="row"><slot />
      <button type="button" class="ghost" :disabled="loading" data-testid="refresh" @click="emit('refresh')">
        <svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M21 12a9 9 0 1 1-3-6.7"/><path d="M21 3v6h-6"/></svg>
        {{ $t('common.refresh') }}
      </button>
    </div>
  </div>
</template>
