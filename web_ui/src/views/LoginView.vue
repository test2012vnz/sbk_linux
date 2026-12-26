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
      <h2>{{ $t('login.title') }}</h2>
      <ErrorBanner :error="error" />
      <label>{{ $t('login.username') }}<input v-model="username" autocomplete="username" required data-testid="username" /></label>
      <label>{{ $t('login.password') }}<input v-model="password" type="password" autocomplete="current-password" required data-testid="password" /></label>
      <button class="primary" type="submit" data-testid="login-submit">{{ $t('login.submit') }}</button>
    </form>
  </div>
</template>
