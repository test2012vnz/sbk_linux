<script setup lang="ts">
import type { ApiError } from '../api/client'
defineProps<{ error: ApiError | null }>()
</script>
<template>
  <div v-if="error" class="banner banner-danger" role="alert" data-testid="error-banner">
    {{ $t(`err.${error.kind}`) }}<span v-if="error.status"> ({{ error.status }})</span>
    <span v-if="error.kind === 'http' || error.kind === 'forbidden' || error.kind === 'conflict'" class="muted" data-testid="error-code"> — {{ $te(`rv.code.${error.message}`) ? $t(`rv.code.${error.message}`) : error.message }}</span>
  </div>
</template>
