import { ref, type Ref } from 'vue'
import { ApiError } from '../api/client'

export function useAsync<T>(fn: () => Promise<T>): { data: Ref<T | null>; error: Ref<ApiError | null>; loading: Ref<boolean>; run: () => Promise<void> } {
  const data = ref(null) as Ref<T | null>
  const error = ref<ApiError | null>(null)
  const loading = ref(false)
  async function run(): Promise<void> {
    loading.value = true
    error.value = null
    try { data.value = await fn() }
    catch (e) {
      data.value = null
      error.value = e instanceof ApiError ? e : new ApiError('network', 0, e instanceof Error ? e.message : 'error')
    } finally { loading.value = false }
  }
  return { data, error, loading, run }
}
