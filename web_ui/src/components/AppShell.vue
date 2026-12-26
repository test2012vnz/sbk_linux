<script setup lang="ts">
import { computed } from 'vue'
import { useI18n } from 'vue-i18n'
import { useRoute, useRouter } from 'vue-router'
import { logout, session } from '../stores/session'
import NavIcon from './NavIcon.vue'

const { locale } = useI18n()
const router = useRouter()
const route = useRoute()
const links = ['dashboard', 'ports', 'devices', 'control', 'history', 'network', 'alarms', 'system'] as const
const path: Record<(typeof links)[number], string> = { dashboard: '/', ports: '/ports', devices: '/devices', control: '/control', history: '/history', network: '/network', alarms: '/alarms', system: '/system' }
const pageKey = computed(() => (typeof route.name === 'string' && route.name in path ? route.name : 'dashboard'))
async function doLogout() { await logout(); await router.push({ name: 'login' }) }
</script>
<template>
  <div class="shell">
    <aside class="side">
      <div class="brand">
        <svg viewBox="0 0 24 24" width="28" height="28" fill="none" stroke="#45A97C" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M13 2L4 14h7l-1 8 9-12h-7z" /></svg>
        <div><strong>{{ $t('app.name') }}</strong><small>{{ $t('extra.subtitle') }}</small></div>
      </div>
      <nav>
        <RouterLink v-for="l in links" :key="l" :to="path[l]" class="navlink"><NavIcon :name="l" />{{ $t(`nav.${l}`) }}</RouterLink>
      </nav>
    </aside>
    <div class="main">
      <header class="top">
        <h1 class="page-title" data-testid="page-title">{{ $t(`nav.${pageKey}`) }}</h1>
        <div class="top-right">
          <select v-model="locale" :aria-label="$t('app.language')" data-testid="lang">
            <option value="vi">Tiếng Việt</option>
            <option value="en">English</option>
          </select>
          <template v-if="session.user">
            <span class="badge role" :class="`role-${session.user.role}`" data-testid="role-badge">{{ session.user.username }} · {{ session.user.role }}</span>
            <button type="button" data-testid="logout" @click="doLogout">{{ $t('app.logout') }}</button>
          </template>
        </div>
      </header>
      <main class="content"><slot /></main>
    </div>
  </div>
</template>
