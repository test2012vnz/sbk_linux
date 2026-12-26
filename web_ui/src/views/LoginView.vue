<script setup lang="ts">
import { ref } from 'vue'
import { useRouter } from 'vue-router'
import ErrorBanner from '../components/ErrorBanner.vue'
import { ApiError } from '../api/client'
import { login } from '../stores/session'

const router = useRouter()
const username = ref('')
const password = ref('')
const error = ref<ApiError | null>(null)
async function submit() {
  error.value = null
  try { await login(username.value, password.value); password.value = ''; await router.push({ name: 'dashboard' }) }
  catch (e) { password.value = ''; error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
</script>
<template>
  <div class="login">
    <form class="card" @submit.prevent="submit">
      <div class="login-logo"><svg width="34" height="34" viewBox="0 0 34 34" aria-hidden="true"><rect width="34" height="34" rx="10" fill="var(--flow)"/><circle cx="17" cy="15" r="6" fill="#fff"/><path d="M6 25h22M10 29h14" stroke="#fff" stroke-width="2.4" stroke-linecap="round"/></svg><div><b>HelioGate</b><small>Smart Datalogger</small></div></div>
      <h2>{{ $t('login.title') }}</h2>
      <ErrorBanner :error="error" />
      <label>{{ $t('login.username') }}<input v-model="username" autocomplete="username" required data-testid="username" /></label>
      <label>{{ $t('login.password') }}<input v-model="password" type="password" autocomplete="current-password" required data-testid="password" /></label>
      <button class="primary" type="submit" data-testid="login-submit">{{ $t('login.submit') }}</button>
    </form>
  </div>
</template>
