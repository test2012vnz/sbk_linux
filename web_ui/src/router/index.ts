import { createRouter, type RouterHistory } from 'vue-router'
import { refreshSession, session } from '../stores/session'

export function createAppRouter(history: RouterHistory) {
  const router = createRouter({
    history,
    routes: [
      { path: '/login', name: 'login', component: () => import('../views/LoginView.vue'), meta: { public: true } },
      { path: '/', name: 'dashboard', component: () => import('../views/DashboardView.vue') },
      { path: '/ports', name: 'ports', component: () => import('../views/PortsView.vue') },
      { path: '/devices', name: 'devices', component: () => import('../views/DevicesView.vue') },
      { path: '/control', name: 'control', component: () => import('../views/ControlView.vue') },
      { path: '/history', name: 'history', component: () => import('../views/HistoryView.vue') },
      { path: '/network', name: 'network', component: () => import('../views/NetworkVpnView.vue') },
      { path: '/alarms', name: 'alarms', component: () => import('../views/AlarmsView.vue') },
      { path: '/system', name: 'system', component: () => import('../views/SystemView.vue') },
      { path: '/support', name: 'support', component: () => import('../views/SupportSessionsView.vue') },
      { path: '/commissioning', name: 'commissioning', component: () => import('../views/CommissioningView.vue') },
      { path: '/ota', name: 'ota', component: () => import('../views/OtaJobsView.vue') },
      { path: '/status', name: 'status', component: () => import('../views/StatusView.vue') },
      { path: '/reports', name: 'reports', component: () => import('../views/ReportsView.vue') },
      { path: '/settings', name: 'settings', component: () => import('../views/SettingsView.vue') },
      { path: '/:rest(.*)*', redirect: '/' }
    ]
  })
  router.beforeEach(async (to) => {
    if (!session.loaded) await refreshSession()
    if (!to.meta.public && !session.user) return { name: 'login' }
    if (to.name === 'login' && session.user) return { name: 'dashboard' }
    return true
  })
  return router
}
