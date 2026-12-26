import { createI18n } from 'vue-i18n'
import vi from './vi'
import en from './en'

export function createAppI18n(locale: 'vi' | 'en' = 'vi') {
  return createI18n({ legacy: false, locale, fallbackLocale: 'en', messages: { vi, en } })
}
