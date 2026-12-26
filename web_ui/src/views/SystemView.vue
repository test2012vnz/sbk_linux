<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { AccountsView, BackupPreview, Role, TlsValidationReport } from '../api/types'
import ConfirmDialog from '../components/ConfirmDialog.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { formatUtc } from '../format'
import { canAdmin } from '../stores/session'

defineProps<{ embedded?: boolean }>()

const accounts = useAsync<AccountsView | null>(async () => (canAdmin.value ? await api.getAccounts() : null))
const preview = ref<BackupPreview | null>(null)
const current = ref('')
const next = ref('')
const done = ref(false)
const error = ref<ApiError | null>(null)
async function guard(fn: () => Promise<void>) {
  error.value = null
  try { await fn() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
const doPreview = () => guard(async () => { preview.value = await api.previewBackup() })
const doChange = () => guard(async () => {
  try { await api.changePassword(current.value, next.value); done.value = true }
  finally { current.value = ''; next.value = '' } // không giữ mật khẩu trong bộ nhớ reactive
})

// OP04: quản trị tài khoản (mọi thao tác ghi qua ConfirmDialog)
type Pending = { kind: 'toggle'; user: string; disabled: boolean } | { kind: 'role'; user: string; role: Role } | { kind: 'reset'; user: string }
const pending = ref<Pending | null>(null)
const resetPw = ref('')
const ROLES: Role[] = ['viewer', 'operator', 'admin']
const confirmBody = () => {
  const p = pending.value
  return p ? `${p.user}: ${p.kind === 'toggle' ? (p.disabled ? 'disable' : 'enable') : p.kind === 'role' ? `role → ${p.role}` : 'reset password'}` : ''
}
async function runPending() {
  const p = pending.value; pending.value = null
  if (!p) return
  await guard(async () => {
    try {
      if (p.kind === 'toggle') await api.adminUpdateAccountState(p.user, { disabled: p.disabled })
      else if (p.kind === 'role') await api.adminUpdateAccountState(p.user, { role: p.role })
      else await api.adminResetPassword(p.user, resetPw.value)
    } finally { if (p.kind === 'reset') resetPw.value = '' }
    await accounts.run()
  })
}

// OP04: kiểm tra cặp TLS (key_pem bị xóa ngay sau khi gửi)
const cert = ref('')
const key = ref('')
const tls = ref<TlsValidationReport | null>(null)
const checkTls = () => guard(async () => {
  tls.value = null
  const c = cert.value, k = key.value
  key.value = ''
  tls.value = await api.validateTlsKeypair(c, k)
})
const refresh = () => { void accounts.run() }
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('system.title')" :desc="$t('pageDesc.system')" :loading="accounts.loading.value" @refresh="refresh" />
    <ErrorBanner :error="error ?? accounts.error.value" />
    <div class="grid-2">
      <div class="card"><h3>{{ $t('system.backup') }}</h3>
        <button type="button" :disabled="!canAdmin" data-testid="backup-preview" @click="doPreview">{{ $t('system.preview') }}</button>
        <span v-if="preview"> {{ preview.entries }} / {{ preview.bytes }} B</span></div>
      <form class="card" data-testid="pw-form" @submit.prevent="doChange"><h3>{{ $t('system.password') }}</h3>
        <label>{{ $t('system.current') }}<input v-model="current" type="password" autocomplete="current-password" data-testid="pw-current" /></label>
        <label>{{ $t('system.next') }}<input v-model="next" type="password" autocomplete="new-password" data-testid="pw-next" /></label>
        <button class="primary" type="submit" :disabled="!current || !next" data-testid="pw-submit">{{ $t('system.change') }}</button>
        <span v-if="done" class="muted" data-testid="pw-done">{{ $t('system.done') }}</span></form>
    </div>
    <p v-if="!canAdmin" class="muted" data-testid="admin-locked">{{ $t('rv.adminOnly') }}</p>
    <div v-else class="grid-2">
      <div class="card" data-testid="accounts-card"><h3>{{ $t('rv.accounts') }}</h3>
        <label>{{ $t('rv.resetPw') }}<input v-model="resetPw" type="password" autocomplete="new-password" data-testid="acct-newpw" /></label>
        <table class="tbl"><thead><tr><th>ID</th><th>{{ $t('rv.role') }}</th><th>{{ $t('rv.disabled') }}</th><th>{{ $t('rv.session') }}</th><th /></tr></thead>
          <tbody><tr v-for="a in accounts.data.value?.accounts ?? []" :key="a.id" :data-testid="`acct-row-${a.id}`">
            <td>{{ a.id }}</td>
            <td><select :value="a.role" :data-testid="`acct-role-${a.id}`" @change="pending = { kind: 'role', user: a.id, role: ($event.target as HTMLSelectElement).value as Role }"><option v-for="r in ROLES" :key="r" :value="r">{{ r }}</option></select></td>
            <td>{{ a.disabled ? $t('common.yes') : $t('common.no') }}</td>
            <td>{{ a.has_active_session ? $t('common.yes') : $t('common.no') }}</td>
            <td class="row">
              <button type="button" :data-testid="`acct-toggle-${a.id}`" @click="pending = { kind: 'toggle', user: a.id, disabled: !a.disabled }">{{ a.disabled ? $t('rv.enable') : $t('rv.disable') }}</button>
              <button type="button" :disabled="!resetPw" :data-testid="`acct-reset-${a.id}`" @click="pending = { kind: 'reset', user: a.id }">{{ $t('rv.reset') }}</button></td>
          </tr></tbody></table>
        <p v-if="(accounts.data.value?.audit ?? []).length" class="muted">{{ $t('rv.audit') }}: {{ accounts.data.value?.audit.length }}</p>
      </div>
      <form class="card" data-testid="tls-card" @submit.prevent="checkTls"><h3>{{ $t('rv.tls') }}</h3>
        <label>cert_pem<textarea v-model="cert" rows="4" data-testid="tls-cert" /></label>
        <label>key_pem<textarea v-model="key" rows="4" autocomplete="off" data-testid="tls-key" /></label>
        <button class="primary" type="submit" :disabled="!cert || !key" data-testid="tls-validate">{{ $t('rv.tlsCheck') }}</button>
        <div v-if="tls" data-testid="tls-result">
          <p><b :class="tls.valid ? 'ok' : 'bad'" data-testid="tls-valid">{{ tls.valid ? $t('rv.valid') : $t('rv.invalid') }}</b> · <span data-testid="tls-reason">{{ tls.reason }}</span></p>
          <dl v-if="tls.valid" class="kv-grid"><div><dt>Subject</dt><dd>{{ tls.subject }}</dd></div><div><dt>SHA-256</dt><dd class="num">{{ tls.sha256_fingerprint_hex }}</dd></div>
            <div><dt>Key</dt><dd>{{ tls.key_bits }} bit</dd></div><div><dt>Not before</dt><dd>{{ formatUtc(tls.not_before_epoch * 1000) }}</dd></div><div><dt>Not after</dt><dd>{{ formatUtc(tls.not_after_epoch * 1000) }}</dd></div></dl>
        </div>
      </form>
    </div>
    <ConfirmDialog :open="pending !== null" :title="$t('rv.confirmAdmin')" :body="confirmBody()" @confirm="runPending" @cancel="pending = null" />
  </section>
</template>
