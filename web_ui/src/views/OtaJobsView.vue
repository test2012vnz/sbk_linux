<script setup lang="ts">
import { computed, onMounted, reactive, ref } from 'vue'
import { api, ApiError } from '../api/client'
import { OTA_CANCELABLE, OTA_MAINTENANCE, type OtaJobRequest, type OtaWriteResult } from '../api/types'
import ConfirmDialog from '../components/ConfirmDialog.vue'
import ErrorBanner from '../components/ErrorBanner.vue'
import PageHeader from '../components/PageHeader.vue'
import { useAsync } from '../composables/useAsync'
import { canAdmin } from '../stores/session'

defineProps<{ embedded?: boolean }>()
const jobs = useAsync(() => api.getOtaJobs())
const error = ref<ApiError | null>(null)
const result = ref<OtaWriteResult | null>(null)
const action = ref<'maintenance' | 'cancel' | null>(null)
const job = computed(() => jobs.data.value?.current_job ?? null)
const canMaintenance = computed(() => canAdmin.value && job.value !== null && OTA_MAINTENANCE.includes(job.value.stage))
const cancelable = computed(() => job.value !== null && OTA_CANCELABLE.includes(job.value.stage))
const canCancel = computed(() => canAdmin.value && cancelable.value)
const form = reactive({ job_id: '', idempotency_key: '', release_id: '', target_version: '', artifact_sha256: '', artifact_bytes: 0 })
const formValid = computed(() => form.job_id && form.idempotency_key && form.release_id && form.target_version && /^[0-9a-f]{64}$/.test(form.artifact_sha256) && form.artifact_bytes > 0)
async function guard(fn: () => Promise<void>) {
  error.value = null
  try { await fn() } catch (e) { error.value = e instanceof ApiError ? e : new ApiError('network', 0, 'error') }
}
const submit = () => guard(async () => {
  result.value = await api.submitOtaJob({ ...form } as OtaJobRequest)
  await jobs.run()
})
async function runAction() {
  const kind = action.value; action.value = null
  const j = job.value
  if (!kind || !j) return
  await guard(async () => {
    result.value = kind === 'maintenance' ? await api.triggerOtaMaintenance(j.job_id) : await api.cancelOtaJob(j.job_id)
    await jobs.run()
  })
}
const refresh = () => { void jobs.run() }
onMounted(refresh)
</script>
<template>
  <section>
    <PageHeader v-if="!embedded" :title="$t('rv.ota')" :desc="$t('rv.otaDesc')" :loading="jobs.loading.value" @refresh="refresh" />
    <ErrorBanner :error="error ?? jobs.error.value" />
    <p v-if="result" class="banner" :class="result.accepted === false ? 'banner-warning' : 'banner-info'" data-testid="ota-result">{{ result.stage }}<span v-if="result.reason"> — {{ result.reason }}</span></p>
    <template v-if="jobs.data.value">
      <div class="card" data-testid="ota-slots"><h3>{{ $t('rv.slots') }}</h3>
        <dl class="kv-grid"><div><dt>active_slot</dt><dd>{{ jobs.data.value.active_slot }}</dd></div><div><dt>inactive_slot</dt><dd>{{ jobs.data.value.inactive_slot }}</dd></div><div><dt>last_good_slot</dt><dd>{{ jobs.data.value.last_good_slot }}</dd></div>
          <div><dt>current_version</dt><dd data-testid="ota-current">{{ jobs.data.value.current_version }}</dd></div><div><dt>last_good_version</dt><dd>{{ jobs.data.value.last_good_version }}</dd></div><div><dt>candidate_version</dt><dd>{{ jobs.data.value.candidate_version || '—' }}</dd></div></dl></div>
      <div class="card" data-testid="ota-job"><h3>{{ $t('rv.currentJob') }}</h3>
        <template v-if="job">
          <p><b data-testid="ota-stage">{{ job.stage }}</b> · {{ job.job_id }} · {{ job.progress_percent }}% · boot {{ job.boot_attempts_used }}/{{ job.max_boot_attempts }}</p>
          <p v-if="job.error_code" class="banner banner-danger">{{ job.error_code }} {{ job.error_detail }}</p>
          <div class="row">
            <button type="button" :disabled="!canMaintenance" data-testid="ota-maintenance" @click="action = 'maintenance'">{{ $t('rv.maintenance') }}</button>
            <button type="button" :disabled="!canCancel" data-testid="ota-cancel" @click="action = 'cancel'">{{ $t('rv.cancelJob') }}</button></div>
          <p v-if="!cancelable" class="muted" data-testid="ota-cancel-note">{{ $t('rv.cancelLocked') }}</p>
        </template>
        <p v-else class="muted">{{ $t('common.none') }}</p></div>
    </template>
    <form v-if="canAdmin" class="card" data-testid="ota-form" @submit.prevent="submit"><h3>{{ $t('rv.newJob') }}</h3>
      <label>job_id<input v-model="form.job_id" data-testid="ota-job-id" /></label>
      <label>idempotency_key<input v-model="form.idempotency_key" data-testid="ota-idem" /></label>
      <label>release_id<input v-model="form.release_id" data-testid="ota-release" /></label>
      <label>target_version<input v-model="form.target_version" data-testid="ota-version" /></label>
      <label>artifact_sha256<input v-model="form.artifact_sha256" data-testid="ota-sha" /></label>
      <label>artifact_bytes<input v-model.number="form.artifact_bytes" type="number" min="1" data-testid="ota-bytes" /></label>
      <button class="primary" type="submit" :disabled="!formValid" data-testid="ota-submit">{{ $t('rv.create') }}</button></form>
    <div class="card"><h3>{{ $t('rv.recent') }}</h3>
      <table class="tbl" v-if="(jobs.data.value?.recent_jobs ?? []).length"><thead><tr><th>job_id</th><th>stage</th><th>target_version</th><th>error</th></tr></thead>
        <tbody><tr v-for="j in jobs.data.value?.recent_jobs" :key="j.job_id" data-testid="ota-recent"><td>{{ j.job_id }}</td><td>{{ j.stage }}</td><td>{{ j.target_version }}</td><td>{{ j.error_code }}</td></tr></tbody></table>
      <p v-else class="muted">{{ $t('common.none') }}</p></div>
    <ConfirmDialog :open="action !== null" :title="action === 'cancel' ? $t('rv.cancelJob') : $t('rv.maintenance')" :body="job?.job_id ?? ''" @confirm="runAction" @cancel="action = null" />
  </section>
</template>
