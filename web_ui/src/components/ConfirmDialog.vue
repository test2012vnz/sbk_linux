<script setup lang="ts">
defineProps<{ open: boolean; title: string; body: string }>()
const emit = defineEmits<{ confirm: []; cancel: [] }>()
</script>
<template>
  <div v-if="open" class="overlay" role="dialog" aria-modal="true" data-testid="confirm-dialog">
    <div class="dialog card">
      <h3>{{ title }}</h3>
      <p>{{ body }}</p>
      <div class="row end">
        <button type="button" data-testid="confirm-cancel" @click="emit('cancel')">{{ $t('common.cancel') }}</button>
        <button type="button" class="primary" data-testid="confirm-ok" @click="emit('confirm')">{{ $t('common.confirm') }}</button>
      </div>
    </div>
  </div>
</template>
