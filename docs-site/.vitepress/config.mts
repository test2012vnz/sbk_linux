import { defineConfig } from 'vitepress'
import { withMermaid } from 'vitepress-plugin-mermaid'

const sections = [
  {
    text: 'Tổng quan',
    items: [
      { text: 'Giới thiệu dự án', link: '/overview/intro' },
      { text: 'Toàn cảnh hệ thống', link: '/overview/system-landscape' },
      { text: 'Từ điển thuật ngữ', link: '/overview/glossary' },
    ],
  },
  {
    text: 'Kiến trúc',
    items: [
      { text: 'Quyền sở hữu', link: '/architecture/ownership' },
      { text: 'Cấu hình đa board', link: '/architecture/hardware-profile' },
      { text: 'Mạng, quyền và lưu trữ', link: '/architecture/security-storage' },
    ],
  },
  {
    text: 'Bản đồ Code',
    items: [
      { text: 'Cây thư mục', link: '/code-map/repo-layout' },
      { text: 'Các tiến trình', link: '/code-map/apps' },
      { text: 'Thư viện và platform', link: '/code-map/libs-platform' },
      { text: 'Giao diện Web', link: '/code-map/web-ui' },
    ],
  },
  {
    text: 'Luồng chi tiết',
    items: [
      { text: 'Telemetry, điều khiển và history', link: '/flows/telemetry-control-history' },
      { text: 'HTTPS, phiên và Web API', link: '/flows/web-auth-api' },
      { text: 'Dò tìm thiết bị', link: '/flows/commissioning-scan' },
      { text: 'Vòng đời OTA', link: '/flows/ota-lifecycle' },
    ],
  },
  {
    text: 'Thực hành & Tra cứu',
    items: [
      { text: 'Bắt đầu build và test', link: '/guides/getting-started' },
      { text: 'Quy trình đóng góp', link: '/guides/contributing' },
      { text: 'Danh mục tài liệu gốc', link: '/guides/docs-catalog' },
    ],
  },
]

export default withMermaid(defineConfig({
  srcDir: './src',
  lang: 'vi-VN',
  title: 'SBK Edge Linux Docs',
  description: 'Tài liệu kiến trúc và mã nguồn sbk-edge-linux từ tổng quát đến chi tiết',
  vite: {
    optimizeDeps: {
      include: ['mermaid', 'fastdom'],
    },
  },
  themeConfig: {
    nav: [
      { text: 'Trang chủ', link: '/' },
      ...sections.map(({ text, items }) => ({ text, link: items[0].link })),
    ],
    sidebar: sections.map(section => ({ ...section, collapsed: false })),
    sidebarMenuLabel: 'Mục lục',
    returnToTopLabel: 'Về đầu trang',
    outline: { label: 'Trong trang này', level: [2, 3] },
    darkModeSwitchLabel: 'Giao diện',
    docFooter: { prev: 'Trước', next: 'Tiếp theo' },
    search: {
      provider: 'local',
      options: {
        locales: {
          root: {
            translations: {
              button: {
                buttonText: 'Tìm kiếm tài liệu...',
                buttonAriaLabel: 'Tìm kiếm tài liệu',
              },
              modal: {
                displayDetails: 'Hiện chi tiết',
                resetButtonTitle: 'Xóa tìm kiếm',
                backButtonTitle: 'Đóng tìm kiếm',
                noResultsText: 'Không tìm thấy kết quả',
                footer: {
                  selectText: 'Chọn',
                  navigateText: 'Di chuyển',
                  closeText: 'Đóng',
                },
              },
            },
          },
        },
      },
    },
  },
}))
