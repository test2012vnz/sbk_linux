<script setup lang="ts">
import { onMounted, reactive, ref, watch } from 'vue'
import { api, ApiError } from '../api/client'
import type { CommissioningBindingsResult, CommissioningReport, DeviceBindingRequest } from '../api/types'
import ConfirmDialog from '../components/ConfirmDialog.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { canAdmin } from '../stores/session'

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
// Form binding (POST /api/v1/commissioning/bindings). Role/transport khớp DeviceRole và EndpointTransport của CommissioningEngine.
const ROLES = ['pcc_meter', 'pv_inverter', 'bess_pcs', 'weather_sensor'] as const
const TRANSPORTS = ['rs485', 'modbus_tcp'] as const
interface Row { device_id: string; role: string; profile_id: string; profile_version: string; transport: 'rs485' | 'modbus_tcp'; unit_id: number; rated_kw: number; bus_id: string; host: string; port: number }
const newRow = (): Row => ({ device_id: '', role: 'pv_inverter', profile_id: '', profile_version: '', transport: 'rs485', unit_id: 1, rated_kw: 0, bus_id: '', host: '', port: 502 })
const hash = ref('')
const rows = reactive<Row[]>([])
const confirming = ref(false)
const bindResult = ref<CommissioningBindingsResult | null>(null)
const bindError = ref<{ status: number; reason: string; detail: string } | null>(null)
watch(() => status.data.value?.hardware_profile_hash, (h) => { if (h && !hash.value) hash.value = h }, { immediate: true })
const rowValid = (r: Row) => r.device_id && r.profile_id && r.profile_version && Number.isInteger(r.unit_id) && r.unit_id >= 0 && r.unit_id <= 255 && Number.isFinite(r.rated_kw)
  && (r.transport === 'rs485' ? !!r.bus_id : !!r.host && Number.isInteger(r.port) && r.port >= 0 && r.port <= 65535)
const formValid = () => !!hash.value && rows.length > 0 && rows.length <= 256 && rows.every(rowValid)
const toRequest = (r: Row): DeviceBindingRequest => ({
  device_id: r.device_id, role: r.role, profile_id: r.profile_id, profile_version: r.profile_version, transport: r.transport, unit_id: r.unit_id, rated_kw: r.rated_kw,
  ...(r.transport === 'rs485' ? { bus_id: r.bus_id } : { host: r.host, port: r.port })
})
async function saveBindings() {
  confirming.value = false; bindResult.value = null; bindError.value = null
  try {
    bindResult.value = await api.setCommissioningBindings({ hardware_profile_hash: hash.value, bindings: rows.map(toRequest) })
    await status.run() // thấy ngay invalidation_reason/gate mới
  } catch (e) {
    if (e instanceof ApiError && (e.status === 400 || e.status === 409)) {
      const b = (e.body ?? {}) as { reason?: unknown; detail?: unknown }
      bindError.value = { status: e.status, reason: typeof b.reason === 'string' ? b.reason : e.message, detail: typeof b.detail === 'string' ? b.detail : '' }
    } else reportError.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error')
  }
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
    <form v-if="canAdmin" class="card" data-testid="bind-form" @submit.prevent="confirming = true"><h3>{{ $t('rv.bindings') }}</h3>
      <label>hardware_profile_hash<input v-model="hash" data-testid="bind-hash" /></label>
      <div v-for="(r, i) in rows" :key="i" class="row" data-testid="bind-row">
        <input v-model="r.device_id" placeholder="device_id" data-testid="bind-device" />
        <select v-model="r.role" data-testid="bind-role"><option v-for="o in ROLES" :key="o" :value="o">{{ o }}</option></select>
        <input v-model="r.profile_id" placeholder="profile_id" data-testid="bind-profile" />
        <input v-model="r.profile_version" placeholder="profile_version" data-testid="bind-version" />
        <select v-model="r.transport" data-testid="bind-transport"><option v-for="o in TRANSPORTS" :key="o" :value="o">{{ o }}</option></select>
        <input v-if="r.transport === 'rs485'" v-model="r.bus_id" placeholder="bus_id" data-testid="bind-bus" />
        <template v-else><input v-model="r.host" placeholder="host" data-testid="bind-host" /><input v-model.number="r.port" type="number" min="0" max="65535" placeholder="port" data-testid="bind-port" /></template>
        <input v-model.number="r.unit_id" type="number" min="0" max="255" placeholder="unit_id" data-testid="bind-unit" />
        <input v-model.number="r.rated_kw" type="number" step="any" placeholder="rated_kw" data-testid="bind-kw" />
        <button type="button" data-testid="bind-remove" @click="rows.splice(i, 1)">{{ $t('rv.removeRow') }}</button>
      </div>
      <div class="row"><button type="button" data-testid="bind-add" @click="rows.push(newRow())">{{ $t('rv.addRow') }}</button>
        <button class="primary" type="submit" :disabled="!formValid()" data-testid="bind-save">{{ $t('rv.saveBindings') }}</button></div>
      <p v-if="bindResult" class="banner banner-info" data-testid="bind-ok">{{ $t('rv.bindSaved') }} <code data-testid="bind-new-digest">{{ bindResult.binding_digest }}</code> · {{ bindResult.digest_changed ? $t('rv.digestChanged') : $t('rv.digestSame') }} · {{ bindResult.binding_count }}</p>
      <p v-if="bindError" class="banner banner-danger" role="alert" data-testid="bind-error">{{ bindError.status }} · <b data-testid="bind-reason">{{ bindError.reason }}</b><span v-if="bindError.detail"> — {{ bindError.detail }}</span></p>
    </form>
    <p v-else class="muted card" data-testid="admin-locked">{{ $t('rv.adminOnly') }}</p>
    <ConfirmDialog :open="confirming" :title="$t('rv.saveBindings')" :body="$t('rv.bindWarn')" @confirm="saveBindings" @cancel="confirming = false" />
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
