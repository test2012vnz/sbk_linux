<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { api, ApiError } from '../api/client'
import type { CommissioningReport } from '../api/types'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'

defineProps<{ embedded?: boolean }>()
const status = useAsync(() => api.getCommissioningStatus())
const report = ref<CommissioningReport | null>(null)
const reportError = ref<ApiError | null>(null)
const notReady = ref(false)
async function loadReport() {
  report.value = null; reportError.value = null; notReady.value = false
  try { report.value = await api.getCommissioningReport() }
  catch (e) {
    if (e instanceof ApiError && e.status === 409 && e.message === 'report_not_ready') notReady.value = true
    else reportError.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error')
  }
}
function download() {
  if (!report.value) return
  const url = URL.createObjectURL(new Blob([JSON.stringify(report.value, null, 2)], { type: 'application/json' }))
  const a = document.createElement('a'); a.href = url; a.download = `${report.value.report_id}.json`; a.click(); URL.revokeObjectURL(url)
}
const refresh = () => { void status.run() }
const short = (s: string) => (s.length > 16 ? `${s.slice(0, 8)}…${s.slice(-8)}` : s)
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('rv.commissioning')" :desc="$t('rv.commDesc')" :loading="status.loading.value" @refresh="refresh" />
    <ErrorBanner :error="status.error.value ?? reportError" />
    <template v-if="status.data.value">
      <div class="grid-3">
        <div class="card" data-testid="gate-inventory"><h3>Inventory</h3><b>{{ status.data.value.inventory_gate }}</b></div>
        <div class="card" data-testid="gate-preflight"><h3>Preflight</h3><b>{{ status.data.value.preflight_gate }}</b></div>
        <div class="card" data-testid="gate-shadow"><h3>Shadow</h3><b>{{ status.data.value.shadow_gate }}</b>
          <span class="muted num" data-testid="gate-cycles"> {{ status.data.value.consecutive_good_cycles }} / {{ status.data.value.required_good_cycles }}</span></div>
      </div>
      <div class="card">
        <span class="badge" :class="status.data.value.control_enable_eligible ? 'sev-info' : 'sev-warning'" data-testid="eligible">{{ status.data.value.control_enable_eligible ? $t('rv.eligible') : $t('rv.notEligible') }}</span>
        <p>binding_digest: <code :title="status.data.value.binding_digest" data-testid="binding-digest">{{ short(status.data.value.binding_digest) }}</code> · hardware_profile_hash: <code>{{ short(status.data.value.hardware_profile_hash) }}</code> · {{ status.data.value.binding_count }}</p>
        <p v-if="status.data.value.invalidation_reason" class="banner banner-danger" data-testid="invalidation">{{ $t('rv.invalidated') }}: {{ status.data.value.invalidation_reason }}</p>
      </div>
      <div class="card"><h3>{{ $t('rv.boundDevices') }}</h3>
        <table class="tbl" v-if="status.data.value.devices.length"><thead><tr><th>device_id</th><th>preflight</th><th>RTT ms</th><th>{{ $t('rv.reason') }}</th></tr></thead>
          <tbody><tr v-for="d in status.data.value.devices" :key="d.device_id" data-testid="comm-device"><td>{{ d.device_id }}</td><td>{{ d.preflight_passed ? $t('common.yes') : $t('common.no') }}</td><td class="num">{{ d.preflight_rtt_ms }}</td><td>{{ d.preflight_reason }}</td></tr></tbody></table>
        <p v-else class="muted">{{ $t('common.none') }}</p></div>
    </template>
    <div class="card"><h3>{{ $t('rv.report') }}</h3>
      <button type="button" data-testid="report-load" @click="loadReport">{{ $t('rv.viewReport') }}</button>
      <p v-if="notReady" class="banner banner-warning" data-testid="report-not-ready">{{ $t('rv.reportNotReady') }}</p>
      <div v-if="report" data-testid="report-box">
        <p>report_id: {{ report.report_id }} · site: {{ report.site_id }} · {{ report.generated_at_utc }}</p>
        <p>report_sha256: <code data-testid="report-sha">{{ report.report_sha256 }}</code></p>
        <table class="tbl"><thead><tr><th>device_id</th><th>role</th><th>profile_id</th><th>transport</th><th>bus / host:port</th><th>unit_id</th><th>rated_kw</th></tr></thead>
          <tbody><tr v-for="d in report.devices" :key="d.device_id" data-testid="report-device"><td>{{ d.device_id }}</td><td>{{ d.role }}</td><td>{{ d.profile_id }}</td><td>{{ d.transport }}</td>
            <td>{{ d.transport === 'rs485' ? d.bus_id : `${d.host}:${d.port}` }}</td><td class="num">{{ d.unit_id }}</td><td class="num">{{ d.rated_kw }}</td></tr></tbody></table>
        <button type="button" data-testid="report-download" @click="download">{{ $t('rv.download') }}</button>
      </div></div>
  </section>
</template>
