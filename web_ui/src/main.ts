import { createApp } from 'vue'
import { createWebHistory } from 'vue-router'
import App from './App.vue'
import { api } from './api/client'
import { createAppI18n } from './i18n'
import { createAppRouter } from './router'
import { installSessionHandlers } from './stores/session'
import './styles/fonts.css'
import './styles/main.css'

async function bootstrap() {
  // Mock chỉ bật tường minh bằng VITE_USE_MOCK=true; mặc định luôn gọi backend thật.
  if (import.meta.env.VITE_USE_MOCK === 'true') {
    const { mockFetch } = await import('./api/mockAdapter')
    api.configure({ fetch: mockFetch })
  }
  const router = createAppRouter(createWebHistory())
  installSessionHandlers(router)
  createApp(App).use(router).use(createAppI18n('vi')).mount('#app')
}
void bootstrap()
