# Giao diện vận hành Web

::: tip Sau khi đọc
Bạn sẽ tìm được nơi sửa màn hình, state của phiên và hợp đồng API. Bạn cũng sẽ biết file build nào được Manager phục vụ.
:::

| Vùng trong `web_ui/src/` | Cách tìm |
| --- | --- |
| `api/` | `client.ts` thực hiện lời gọi API, `types.ts` mô tả payload. |
| `stores/` | Trạng thái chia sẻ, ví dụ `session.ts` và `shell.ts`. |
| `views/` và `components/` | Màn hình theo route, ví dụ `DashboardView.vue`, và thành phần dùng chung như `AppShell.vue`. |
| `router/` và `i18n/` | Điều hướng/guard phía client và nội dung tiếng Việt/Anh. Backend quyết định quyền thực tế. |

Vue 3, TypeScript và Vite được khai báo trong `web_ui/package.json`. `npm run build` sinh `web_ui/dist`. Manager có thể phục vụ bundle cục bộ qua `SpaAssetServer` khi cấu hình `web_dist_dir`. Pipeline Web UI kiểm tài nguyên local và URL CDN trong output. `/api/*` đi theo API routing và trả lỗi API phù hợp. Các chi tiết build và mock ghi trong `web_ui/README.md`.

Site đang đọc có pipeline Node riêng trong `docs-site/`. Khi phát triển giao diện vận hành, chạy lệnh ở `web_ui/`.

## Đọc tiếp

Theo [luồng telemetry](../flows/telemetry-control-history.md), hoặc xem thẳng [luồng HTTPS và API](../flows/web-auth-api.md).
