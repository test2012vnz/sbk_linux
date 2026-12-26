<script setup lang="ts">
defineProps<{ embedded?: boolean }>()
import { computed, onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { ApplyState, EthernetConfig } from '../api/types'
import ApplyStateBadge from '../components/ApplyStateBadge.vue'
import ConfirmDialog from '../components/ConfirmDialog.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { formatUtc } from '../format'
import { useLabels } from '../i18n/labels'
import { validateNetwork } from '../networkValidation'
import { canNetwork } from '../stores/session'

const { state: tr } = useLabels()
const net = useAsync(() => api.getNetwork())
const vpn = useAsync(() => api.getVpnStatus())
const form = ref<EthernetConfig[]>([])
const revision = ref(0)
const state = ref<ApplyState | null>(null)
const applyError = ref<string | null>(null)
const conflict = ref(false)
const actionError = ref<ApiError | null>(null)
const confirming = ref(false)

const issues = computed(() => validateNetwork(form.value))
const issueFor = (port: string, field: string) => issues.value.find((i) => i.port === port && i.field === field)

async function load() {
  await net.run()
  await vpn.run()
  const cfg = net.data.value
  if (cfg) {
    form.value = cfg.ethernet.map((p) => ({ ...p }))
    revision.value = cfg.revision
    state.value = cfg.apply_state
    applyError.value = cfg.error ?? null
    conflict.value = false
  }
}
async function apply() {
  confirming.value = false
  actionError.value = null
  conflict.value = false
  try {
    const result = await api.applyNetwork(revision.value, form.value)
    revision.value = result.revision
    state.value = result.state
    applyError.value = result.error ?? null
  } catch (e) {
    if (e instanceof ApiError && e.kind === 'conflict') conflict.value = true
    else actionError.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error')
  }
}
onMounted(() => { void load() })
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('net.title')" :desc="$t('pageDesc.network')" :loading="net.loading.value" @refresh="load" />
    <ErrorBanner :error="net.error.value ?? vpn.error.value ?? actionError" />
    <div v-if="conflict" class="banner banner-danger" role="alert" data-testid="conflict">
      {{ $t('net.conflictMsg') }} <button type="button" data-testid="reload" @click="load">{{ $t('common.refresh') }}</button>
    </div>
    <div v-if="net.data.value" class="card">
      <div class="grid-2">
      <fieldset v-for="p in form" :key="p.id" :disabled="!canNetwork" :data-testid="`net-${p.id}`" class="port-set">
        <legend>{{ p.id }} <span class="badge" :class="`role-${p.role}`">{{ $t(`net.${p.role}`) }}</span></legend>
        <label>{{ $t('net.role') }}
          <select v-model="p.role"><option value="wan">{{ $t('net.wan') }}</option><option value="lan">{{ $t('net.lan') }}</option><option value="unused">{{ $t('net.unused') }}</option></select>
        </label>
        <label>{{ $t('net.mode') }}
          <select v-model="p.mode"><option value="dhcp">DHCP</option><option value="static">Static</option></select>
        </label>
        <label>{{ $t('net.address') }}<input v-model="p.address" :disabled="p.mode === 'dhcp'" data-testid="address" /></label>
        <span v-if="issueFor(p.id, 'address')" class="err" data-testid="issue">{{ $t(`net.${issueFor(p.id, 'address')!.key}`) }}</span>
        <label>{{ $t('net.prefix') }}<input v-model.number="p.prefix" type="number" :disabled="p.mode === 'dhcp'" data-testid="prefix" /></label>
        <span v-if="issueFor(p.id, 'prefix')" class="err" data-testid="issue">{{ $t(`net.${issueFor(p.id, 'prefix')!.key}`) }}</span>
        <label>{{ $t('net.gateway') }}<input v-model="p.gateway" :disabled="p.mode === 'dhcp'" data-testid="gateway" /></label>
        <span v-if="issueFor(p.id, 'gateway')" class="err" data-testid="issue">{{ $t(`net.${issueFor(p.id, 'gateway')!.key}`) }}</span>
        <span v-if="issueFor(p.id, 'role')" class="err" data-testid="issue">{{ $t(`net.${issueFor(p.id, 'role')!.key}`) }}</span>
      </fieldset>
      </div>
      <div class="footer-bar">
        <span class="num">{{ $t('net.revision') }} {{ revision }}</span>
        <ApplyStateBadge v-if="state" :state="state" />
        <span v-if="state === 'failed' && applyError" class="err" data-testid="apply-error">{{ applyError }}</span>
        <span v-if="!canNetwork" class="muted">{{ $t('common.noPermission') }}</span>
        <span class="spacer" />
        <button type="button" data-testid="net-reload" @click="load">{{ $t('extra.reload') }}</button>
        <button class="primary" type="button" :disabled="!canNetwork || issues.length > 0" data-testid="net-apply" @click="confirming = true">{{ $t('net.apply') }}</button>
      </div>
    </div>
    <div v-if="vpn.data.value" class="card" data-testid="vpn">
      <h3>{{ $t('net.ipsec') }}</h3>
      <dl class="kv-grid kv-4">
        <div><dt>{{ $t('extra.status') }}</dt><dd><strong data-testid="ipsec-state" :data-state="vpn.data.value.ipsec.state">{{ tr('vpnState', vpn.data.value.ipsec.state) }}</strong></dd></div>
        <div><dt>{{ $t('net.sas') }}</dt><dd class="num">{{ vpn.data.value.ipsec.child_sas }}</dd></div>
        <div><dt>{{ $t('net.cert') }}</dt><dd class="num" data-testid="cert">{{ vpn.data.value.cert_not_after_utc_ms ? formatUtc(vpn.data.value.cert_not_after_utc_ms) : '—' }}</dd></div>
        <div><dt>{{ $t('net.active') }}</dt><dd data-testid="uplink" :data-state="vpn.data.value.uplink.failover_state">{{ vpn.data.value.uplink.active ?? '—' }} <span class="badge">{{ tr('failoverState', vpn.data.value.uplink.failover_state) }}</span></dd></div>
      </dl>
    </div>
    <ConfirmDialog :open="confirming" :title="$t('net.confirmTitle')" :body="$t('net.confirmBody')" @confirm="apply" @cancel="confirming = false" />
  </section>
</template>
