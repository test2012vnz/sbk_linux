<script setup lang="ts">
import { ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { ControlIntent } from '../api/types'
import ConfirmDialog from '../components/ConfirmDialog.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { canControl } from '../stores/session'

const target = ref('')
const setpoint = ref<number | null>(null)
const confirming = ref(false)
const intent = ref<ControlIntent | null>(null)
const error = ref<ApiError | null>(null)
const stages = ['accepted', 'dispatched', 'readback_verified', 'effect_observed'] as const

const valid = () => target.value.trim() !== '' && setpoint.value !== null && Number.isFinite(setpoint.value)
async function guard(fn: () => Promise<void>) {
  error.value = null
  try { await fn() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
async function send() {
  confirming.value = false
  await guard(async () => { intent.value = await api.sendControl({ target: target.value.trim(), setpoint_kw: setpoint.value as number }) })
}
async function refresh() {
  const current = intent.value
  if (current) await guard(async () => { intent.value = await api.getControlIntent(current.id) })
}
</script>
<template>
  <section>
    <PageHeader :title="$t('control.title')" :desc="$t('pageDesc.control')" :loading="false" @refresh="refresh" />
    <ErrorBanner :error="error" />
    <div class="grid-2">
    <form class="card" @submit.prevent="confirming = true">
      <label>{{ $t('control.target') }}<input v-model="target" :disabled="!canControl" data-testid="target" /></label>
      <p class="muted">{{ $t('extra.unit') }}</p>
      <label>{{ $t('control.setpoint') }}<input v-model.number="setpoint" type="number" step="0.1" :disabled="!canControl" data-testid="setpoint" /></label>
      <button class="primary" type="submit" :disabled="!canControl || !valid()" data-testid="control-send">{{ $t('control.send') }}</button>
      <span v-if="!canControl" class="muted">{{ $t('common.noPermission') }}</span>
    </form>
    <div class="card" data-testid="stages">
      <h3>{{ $t('control.stages') }}<template v-if="intent"> · {{ intent.id }}</template></h3>
      <p v-if="!intent" class="muted">{{ $t('extra.empty') }}</p>
      <ol v-else class="timeline">
        <li v-for="s in stages" :key="s" :class="`t-${intent.stages[s]}`" :data-testid="`stage-${s}`" :data-state="intent.stages[s]">
          <span class="tl-dot" /><span class="tl-name">{{ $t(`stage.${s}`) }}</span> <span class="badge" :class="`s-${intent.stages[s]}`">{{ $t(`stage.${intent.stages[s]}`) }}</span>
        </li>
      </ol>
      <button v-if="intent" type="button" data-testid="stage-refresh" @click="refresh">{{ $t('control.refresh') }}</button>
    </div>
    </div>
    <ConfirmDialog :open="confirming" :title="$t('control.confirmTitle')" :body="$t('control.confirmBody')" @confirm="send" @cancel="confirming = false" />
  </section>
</template>
