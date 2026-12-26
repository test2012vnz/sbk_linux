import { computed, reactive } from 'vue'
import { api, ApiError } from '../api/client'
import type { Alarm, VpnStatus } from '../api/types'

/** Dữ liệu dùng chung cho vỏ ứng dụng (chuông, huy hiệu, popover Kết nối) và Dashboard. Không có số liệu giả. */
export const shell = reactive<{ alarms: Alarm[] | null; vpn: VpnStatus | null; alarmsError: ApiError | null; vpnError: ApiError | null; loaded: boolean }>({
  alarms: null, vpn: null, alarmsError: null, vpnError: null, loaded: false
})
export const activeAlarms = computed(() => (shell.alarms ?? []).filter((a) => !a.acknowledged))
const asError = (e: unknown) => (e instanceof ApiError ? e : new ApiError('network', 0, e instanceof Error ? e.message : 'error'))

export function resetShell(): void {
  shell.alarms = null; shell.vpn = null; shell.alarmsError = null; shell.vpnError = null; shell.loaded = false
}
export async function refreshShell(): Promise<void> {
  await Promise.all([
    api.getAlarms().then((a) => { shell.alarms = a; shell.alarmsError = null }, (e) => { shell.alarms = null; shell.alarmsError = asError(e) }),
    api.getVpnStatus().then((v) => { shell.vpn = v; shell.vpnError = null }, (e) => { shell.vpn = null; shell.vpnError = asError(e) })
  ])
  shell.loaded = true
}
