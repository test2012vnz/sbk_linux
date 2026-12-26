<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useI18n } from 'vue-i18n'
import { useRoute, useRouter } from 'vue-router'
import { useLabels } from '../i18n/labels'
import { logout, session } from '../stores/session'
import { activeAlarms, refreshShell, shell } from '../stores/shell'
import NavIcon from './NavIcon.vue'

const { locale } = useI18n()
const { state } = useLabels()
const router = useRouter()
const route = useRoute()
const groups = [['dashboard', 'status', 'devices', 'alarms', 'reports'], ['control', 'settings']] as const
const path: Record<string, string> = { dashboard: '/', status: '/status', devices: '/devices', alarms: '/alarms', reports: '/reports', control: '/control', settings: '/settings', ports: '/ports', history: '/history', network: '/network', system: '/system', support: '/support', commissioning: '/commissioning', ota: '/ota' }
const pageKey = computed(() => (typeof route.name === 'string' && route.name in path ? route.name : 'dashboard'))

const rail = ref(false) // chỉ giữ trong bộ nhớ, không dùng localStorage
const bellOpen = ref(false)
const theme = ref<'light' | 'dark' | null>(null)
function effectiveTheme(): 'light' | 'dark' {
  if (theme.value) return theme.value
  return typeof window.matchMedia === 'function' && window.matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light'
}
function toggleTheme() {
  theme.value = effectiveTheme() === 'dark' ? 'light' : 'dark'
  document.documentElement.dataset.theme = theme.value
}
const now = ref(new Date())
let timer: ReturnType<typeof setInterval> | undefined
onMounted(() => { void refreshShell(); timer = setInterval(() => { now.value = new Date() }, 1000) })
onBeforeUnmount(() => { if (timer) clearInterval(timer) })
const pad = (n: number) => String(n).padStart(2, '0')
const clock = computed(() => `${pad(now.value.getHours())}:${pad(now.value.getMinutes())}`)
const dateText = computed(() => `${pad(now.value.getDate())}/${pad(now.value.getMonth() + 1)}/${now.value.getFullYear()}`)

const reachable = computed(() => shell.loaded && !shell.alarmsError && !shell.vpnError)
const initials = computed(() => ({ admin: 'AD', operator: 'OP', viewer: 'VW' })[session.user?.role ?? 'viewer'])
async function doLogout() { await logout(); await router.push({ name: 'login' }) }
</script>
<template>
  <div class="app" :class="{ rail }">
    <aside class="side">
      <div class="brand">
        <svg width="34" height="34" viewBox="0 0 34 34" aria-hidden="true"><rect width="34" height="34" rx="10" fill="var(--flow)"/><circle cx="17" cy="15" r="6" fill="#fff"/><path d="M6 25h22M10 29h14" stroke="#fff" stroke-width="2.4" stroke-linecap="round"/></svg>
        <div><b>HelioGate</b><small>Smart Datalogger</small></div>
      </div>
      <nav class="nav">
        <template v-for="(g, gi) in groups" :key="gi">
          <hr v-if="gi > 0" class="nav-sep" />
          <RouterLink v-for="l in g" :key="l" :to="path[l]!" :title="$t(`nav.${l}`)">
            <NavIcon :name="l" /><span class="lbl">{{ $t(`nav.${l}`) }}</span>
            <span v-if="l === 'alarms' && activeAlarms.length > 0" class="nav-badge" data-testid="nav-alarm-badge">{{ activeAlarms.length }}</span>
          </RouterLink>
        </template>
      </nav>
      <button type="button" class="collapse-btn" data-testid="collapse" :aria-expanded="!rail" :title="rail ? $t('shell.expand') : $t('shell.collapse')" @click="rail = !rail">
        <svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path :d="rail ? 'M9 6l6 6-6 6' : 'M15 6l-6 6 6 6'" /></svg>
        <span class="lbl">{{ rail ? $t('shell.expand') : $t('shell.collapse') }}</span>
      </button>
      <RouterLink class="side-foot" to="/system" data-testid="side-foot">
        <span class="sf-text"><b><span class="dot" :class="reachable ? '' : 'off'" /> {{ $t('shell.gateway') }}</b><span class="num"><span data-testid="clock">{{ clock }}</span> <span data-testid="date">{{ dateText }}</span></span></span>
      </RouterLink>
    </aside>
    <div class="main">
      <header class="top">
        <div class="site-chip"><b>{{ $t('shell.siteName') }}</b><small data-testid="page-title">{{ $t(`nav.${pageKey}`) }}</small></div>
        <span class="sp" />
        <details class="hg-links" data-testid="links">
          <summary class="pill"><span class="dot" :class="reachable ? '' : 'off'" />{{ $t('shell.links') }}</summary>
          <div class="panel"><dl>
            <div><dt>{{ $t('shell.browserGateway') }}</dt><dd data-testid="link-gateway">{{ reachable ? $t('shell.connected') : $t('shell.unreachable') }}</dd></div>
            <div><dt>{{ $t('shell.vpnUplink') }}</dt><dd data-testid="link-vpn">{{ shell.vpn ? `${state('vpnState', shell.vpn.ipsec.state)} · ${shell.vpn.uplink.active ?? '—'}` : '—' }}</dd></div>
            <div><dt>{{ $t('shell.pendingAlarms') }}</dt><dd data-testid="link-alarms">{{ shell.alarms ? activeAlarms.length : '—' }}</dd></div>
          </dl></div>
        </details>
        <button type="button" class="icon-btn" data-testid="theme" :title="$t('shell.theme')" :aria-label="$t('shell.theme')" @click="toggleTheme">
          <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" aria-hidden="true"><path d="M21 13A9 9 0 1 1 11 3a7 7 0 0 0 10 10z"/></svg>
        </button>
        <div class="notif">
          <button type="button" class="icon-btn" data-testid="bell" :aria-label="$t('shell.bell')" :aria-expanded="bellOpen" @click="bellOpen = !bellOpen">
            <svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M6 16V11a6 6 0 1 1 12 0v5l2 2H4zM10 20a2 2 0 0 0 4 0"/></svg>
            <span v-if="activeAlarms.length > 0" class="bell-badge" data-testid="bell-badge">{{ activeAlarms.length }}</span>
          </button>
          <div v-if="bellOpen" class="panel" data-testid="notif-panel">
            <div class="panel-head"><b>{{ $t('shell.bell') }}</b><span class="sp" />
              <RouterLink class="linkbtn" to="/alarms" data-testid="notif-all" @click="bellOpen = false">{{ $t('shell.viewAll') }}</RouterLink></div>
            <div v-for="a in activeAlarms" :key="`${a.rule_id}:${a.occurrence_id}`" class="notif-item" data-testid="notif-item"><span>{{ $t('alarms.rule', { rule: a.rule_id, rev: a.rule_revision, occ: a.occurrence_id }) }}</span></div>
            <div v-if="activeAlarms.length === 0" class="notif-empty">{{ shell.alarms ? $t('shell.noAlarms') : '—' }}</div>
          </div>
        </div>
        <select v-model="locale" :aria-label="$t('app.language')" data-testid="lang">
          <option value="vi">Tiếng Việt</option>
          <option value="en">English</option>
        </select>
        <template v-if="session.user">
          <span class="pill role" :class="`role-${session.user.role}`" data-testid="role-badge">{{ session.user.username }} · {{ session.user.role }}</span>
          <span class="avatar" data-testid="avatar" aria-hidden="true">{{ initials }}</span>
          <button type="button" data-testid="logout" @click="doLogout">{{ $t('app.logout') }}</button>
        </template>
      </header>
      <main class="content"><slot /></main>
    </div>
  </div>
</template>
