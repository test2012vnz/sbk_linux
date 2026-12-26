<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { CreatedSupportSession, SupportScope } from '../api/types'
import ConfirmDialog from '../components/ConfirmDialog.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { canAdmin } from '../stores/session'

defineProps<{ embedded?: boolean }>()
const sessions = useAsync(() => api.getSupportSessions())
const actor = ref('')
const ticket = ref('')
const scopes = ref<SupportScope[]>(['read'])
const ttl = ref(3600)
const error = ref<ApiError | null>(null)
const created = ref<CreatedSupportSession | null>(null) // token chỉ giữ trong bộ nhớ, không vào storage
const revoking = ref<string | null>(null)
const ttlValid = () => Number.isInteger(ttl.value) && ttl.value >= 60 && ttl.value <= 14400
async function guard(fn: () => Promise<void>) {
  error.value = null
  try { await fn() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
const create = () => guard(async () => {
  created.value = await api.createSupportSession({ support_actor: actor.value.trim(), ticket_id: ticket.value.trim(), scopes: [...scopes.value], ttl_seconds: ttl.value })
  actor.value = ''; ticket.value = ''
  await sessions.run()
})
const revoke = () => {
  const id = revoking.value; revoking.value = null
  if (id) void guard(async () => { await api.revokeSupportSession(id); await sessions.run() })
}
const refresh = () => { void sessions.run() }
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('rv.support')" :desc="$t('rv.supportDesc')" :loading="sessions.loading.value" @refresh="refresh" />
    <ErrorBanner :error="error ?? sessions.error.value" />
    <div v-if="created" class="banner banner-warning" role="alert" data-testid="support-token-box">
      <b>{{ $t('rv.tokenOnce') }}</b>
      <div>session_id: <code data-testid="support-session-id">{{ created.session_id }}</code></div>
      <div>token: <code data-testid="support-token">{{ created.token }}</code> · TTL {{ created.ttl_seconds }} s</div>
      <button type="button" data-testid="support-token-hide" @click="created = null">{{ $t('rv.hideToken') }}</button>
    </div>
    <div class="grid-2">
      <form v-if="canAdmin" class="card" data-testid="support-form" @submit.prevent="create"><h3>{{ $t('rv.newSession') }}</h3>
        <label>support_actor<input v-model="actor" data-testid="support-actor" /></label>
        <label>ticket_id<input v-model="ticket" data-testid="support-ticket" /></label>
        <fieldset><legend>scopes <small class="muted">{{ $t('rv.readOnlyNote') }}</small></legend>
          <label><input v-model="scopes" type="checkbox" value="read" data-testid="scope-read" /> read</label>
          <label><input v-model="scopes" type="checkbox" value="alarm_read" data-testid="scope-alarm" /> alarm_read</label></fieldset>
        <label>ttl_seconds (60–14400)<input v-model.number="ttl" type="number" min="60" max="14400" data-testid="support-ttl" /></label>
        <button class="primary" type="submit" data-testid="support-create" :disabled="!actor.trim() || !ticket.trim() || scopes.length === 0 || !ttlValid()">{{ $t('rv.create') }}</button>
      </form>
      <p v-else class="muted card" data-testid="admin-locked">{{ $t('rv.adminOnly') }}</p>
      <div class="card"><h3>{{ $t('rv.activeSessions') }}</h3>
        <table class="tbl" v-if="(sessions.data.value?.active_support_sessions ?? []).length"><thead><tr><th>session_id</th><th>actor</th><th>ticket</th><th>scopes</th><th>TTL s</th><th>req</th><th /></tr></thead>
          <tbody><tr v-for="s in sessions.data.value?.active_support_sessions" :key="s.session_id" data-testid="support-row">
            <td>{{ s.session_id }}</td><td>{{ s.support_actor }}</td><td>{{ s.ticket_id }}</td><td>{{ s.scopes.join(', ') }}</td><td class="num">{{ s.remaining_ttl_s }}</td><td class="num">{{ s.request_count }}</td>
            <td><button v-if="canAdmin" type="button" :data-testid="`support-revoke-${s.session_id}`" @click="revoking = s.session_id">{{ $t('rv.revoke') }}</button></td></tr></tbody></table>
        <p v-else class="muted">{{ $t('common.none') }}</p>
        <button v-if="canAdmin" type="button" :disabled="(sessions.data.value?.active_support_sessions ?? []).length === 0" data-testid="support-revoke-all" @click="revoking = 'all'">{{ $t('rv.revokeAll') }}</button>
      </div>
    </div>
    <div class="card"><h3>{{ $t('rv.audit') }}</h3>
      <div v-for="e in (sessions.data.value?.audit ?? []).slice(-10).reverse()" :key="e.sequence" class="kv" data-testid="support-audit"><span>#{{ e.sequence }} {{ e.kind }}</span><span>{{ e.actor }}</span><span>{{ e.session_id }}</span></div>
      <p v-if="(sessions.data.value?.audit ?? []).length === 0" class="muted">{{ $t('common.none') }}</p></div>
    <ConfirmDialog :open="revoking !== null" :title="$t('rv.revoke')" :body="revoking === 'all' ? $t('rv.revokeAll') : (revoking ?? '')" @confirm="revoke" @cancel="revoking = null" />
  </section>
</template>
