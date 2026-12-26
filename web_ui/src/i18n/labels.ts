import { useI18n } from 'vue-i18n'

/** Dịch ID điểm đo sang nhãn thân thiện; ID chưa có trong từ điển giữ nguyên ID thô. */
export function useLabels() {
  const { t, te } = useI18n()
  const pointLabel = (id: string) => { const k = `pointLabel.${id.replace(/\./g, '_')}`; return te(k) ? t(k) : id }
  /** Dịch giá trị trạng thái kỹ thuật theo nhóm; giá trị lạ hiện nguyên văn thay vì đoán. */
  const state = (group: string, value: string | null | undefined) => {
    if (value == null) return '—'
    const k = `${group}.${value}`
    return te(k) ? t(k) : value
  }
  return { pointLabel, state }
}
