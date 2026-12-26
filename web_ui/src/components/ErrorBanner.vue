<script setup lang="ts">
import type { ApiError } from '../api/client'
defineProps<{ error: ApiError | null }>()
</script>
<template>
  <div v-if="error" class="banner banner-danger" role="alert" data-testid="error-banner">
    {{ $t(`err.${error.kind}`) }}<span v-if="error.status"> ({{ error.status }})</span>
    <span v-if="error.kind === 'http' || error.kind === 'forbidden'" class="muted"> — {{ error.message }}</span>
  </div>
</template>
