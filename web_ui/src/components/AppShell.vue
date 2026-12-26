<script setup lang="ts">
import { useI18n } from 'vue-i18n'
import { useRouter } from 'vue-router'
import { logout, session } from '../stores/session'

const { locale } = useI18n()
const router = useRouter()
const links = ['dashboard', 'ports', 'devices', 'control', 'history', 'network', 'alarms', 'system'] as const
const path: Record<(typeof links)[number], string> = { dashboard: '/', ports: '/ports', devices: '/devices', control: '/control', history: '/history', network: '/network', alarms: '/alarms', system: '/system' }
async function doLogout() { await logout(); await router.push({ name: 'login' }) }
</script>
<template>
  <div class="shell">
    <aside class="side">
      <div class="brand">{{ $t('app.name') }}</div>
      <nav>
        <RouterLink v-for="l in links" :key="l" :to="path[l]" class="navlink">{{ $t(`nav.${l}`) }}</RouterLink>
      </nav>
    </aside>
    <div class="main">
      <header class="top">
        <select v-model="locale" :aria-label="$t('app.language')" data-testid="lang">
          <option value="vi">Tiếng Việt</option>
          <option value="en">English</option>
        </select>
        <template v-if="session.user">
          <span class="badge" data-testid="role-badge">{{ session.user.username }} · {{ session.user.role }}</span>
          <button type="button" data-testid="logout" @click="doLogout">{{ $t('app.logout') }}</button>
        </template>
      </header>
      <main class="content"><slot /></main>
    </div>
  </div>
</template>
