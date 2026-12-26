# Web UI

Frontend Vue 3, TypeScript, Vite, Vue Router và vue-i18n, kế thừa phần phù hợp của Aster ESP32. Node phục vụ build/test; artifact Web do Manager phục vụ. Hiển thị capability/port inventory từ API, không hard-code số tab RS485/Ethernet.

Ứng dụng Vue 3 (`<script setup lang="ts">`, TypeScript `strict`) + Vite + Vue Router + `vue-i18n` (vi/en) nằm trong `src/`; kiểm thử bằng Vitest và `@vue/test-utils`. Hai mockup HTML cũ vẫn được giữ để tham chiếu thiết kế. Chặng 3A (26/12/2026): đã dựng ứng dụng và bộ test trên host; Chặng 3C-UI (26/12/2026): đã nối 14 route `WebApiRouter` v1 (OP04, MX10, OP06/MX01, RL07) vào `SettingsView` (5 sub-tab) và các route trực tiếp `/support`, `/commissioning`, `/ota`; chưa kiểm E2E trên Horus LAN.

## Cài đặt và lệnh

```sh
cd web_ui
npm install            # khóa phiên bản bằng package-lock.json
npm run dev            # dev server, proxy /api sang https://127.0.0.1:8443
npm run typecheck      # vue-tsc --noEmit
npm run test           # vitest run
npm run build          # vite build -> dist/
```

Dữ liệu mock chỉ bật khi đặt biến `VITE_USE_MOCK=true` (ví dụ `VITE_USE_MOCK=true npm run dev`). Mặc định, kể cả bản build production, mọi lỗi API hiện thông báo lỗi và không bao giờ chuyển sang dữ liệu mock; bản build production không chứa mã mock. `node_modules/` và `dist/` bị `.gitignore` bỏ qua.

## Cấu trúc

- `src/api/` — `types.ts` (contract), `client.ts` (fetch cùng origin, `credentials: 'include'`, timeout, xử lý 401/403/409/429), `mockAdapter.ts` (chỉ khi bật tường minh).
- `src/stores/session.ts` — role trong bộ nhớ; không dùng `localStorage`/`sessionStorage` cho secret (phiên là cookie `HttpOnly`).
- `src/components/` — `AppShell`, `QualityBadge`, `ApplyStateBadge`, `ConfirmDialog`, `ErrorBanner`.
- `src/views/` — Login, Dashboard, Ports, Devices, Control, History, NetworkVpn, Alarms, System.
- `src/i18n/` — `vi.ts`, `en.ts`. `tests/` — 6 bộ spec (PL10 cổng động, role guard, chất lượng dữ liệu và 4 trạng thái lệnh, mạng/VPN, phân trang lịch sử, không fallback mock ngầm).

Quy tắc: UI không hard-code số cổng RS485/Ethernet/DI/DO/AI/CAN (đọc từ capabilities); chỉ điểm `GOOD` hiện số, `STALE`/`BAD`/`UNAVAILABLE` hiện `—` kèm nhãn và tuổi dữ liệu; lệnh điều khiển hiện riêng `accepted`/`dispatched`/`readback_verified`/`effect_observed`; cấu hình hiện `saved`/`applied`/`pending`/`failed`; thao tác mạng và điều khiển luôn qua hộp xác nhận.

## Đối chiếu endpoint

| Endpoint | Trạng thái hôm nay |
| --- | --- |
| `GET/POST/DELETE /api/v1/auth/session` | Có trong `apps/manager/web/https_main.cpp` |
| `GET /api/v1/hardware/capabilities` | Có. Manager trả `snapshot.ports[{kind,id,...}]` chỉ gồm rs485/ethernet; client tách theo `kind`. Các mảng DI/DO/AI/CAN chờ backend |
| `GET /api/v1/network`, `GET /api/v2/network` | Có (UI dùng v2) |
| `PUT /api/v1/network` | Chờ nối route (Chặng 3B); hình dạng body `{revision, ethernet[]}` là contract FE |
| `GET /api/v1/alarms/current`, `POST /api/v1/alarms/ack` | Có |
| `GET /api/v1/vpn/status`, `PUT /api/v1/vpn/config` | Chờ nối route Drogon (3B) |
| `GET /api/v1/telemetry/snapshot`, `GET /api/v1/devices` | Chờ nối route (3B) |
| `POST /api/v1/control/intents`, `GET /api/v1/control/intents/{id}` | Chờ nối route (3B) |
| `GET /api/v1/history` | Chờ nối route (3B) |
| `GET /api/v1/ota/status`, `POST /api/v1/config-backup/preview` | Chờ nối route (3B) |
| `POST /api/v1/auth/password`, `GET /api/v1/auth/accounts`, `POST /api/v1/auth/accounts/reset-password`, `POST /api/v1/auth/accounts/state`, `POST /api/v1/tls/validate` (OP04) | Có trong `WebApiRouter` và đã nối vào `https_main.cpp` (adapter chưa chạy với Drogon thật) |
| `GET/POST /api/v1/support/sessions`, `DELETE /api/v1/support/sessions/{id}` (MX10) | Có trong `WebApiRouter` + `https_main.cpp`; phiên support trên VPN cần listener VPN riêng |
| `GET /api/v1/commissioning/status`, `POST /api/v1/commissioning/bindings`, `GET /api/v1/commissioning/report` (OP06/MX01) | Có trong `WebApiRouter`; `503` cho tới khi Manager web sở hữu `CommissioningEngine` |
| `GET/POST /api/v1/ota/jobs`, `GET /api/v1/ota/jobs/{id}`, `POST .../maintenance`, `POST .../cancel` (RL07) | Có trong `WebApiRouter`; `503` cho tới khi Manager web sở hữu `OtaJobService`. Xem [web-api-router-v1.md](../docs/development/web-api-router-v1.md) |

"Có" nghĩa là route tồn tại trong `https_main.cpp` nhưng hình dạng JSON chưa được kiểm E2E với UI này; các route khác là contract phía frontend. Màn hình hiện lỗi rõ ràng (404/lỗi mạng) cho tới khi backend nối.

## Mockup thiết kế (hiện có)

- [`web.html`](web.html) — bản demo HTML/CSS/JS, mở trực tiếp trong trình duyệt để xem bố cục và luồng tương tác.
- [Thiết kế giao diện gateway](gateway-design/README.md) — tài liệu và hình tham chiếu.

## Xem cổng từ Runtime lab (PL10 đợt đầu)

Sau khi build target `sbk-edge-runtime` trên Linux, lưu stdout của một lần chạy lab thành JSONL:

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime --run-lab \
  --hardware-config configs/lab/lab-2rs485-2eth.hardware.json \
  --duration-ms 200 > /tmp/pl10-ports.jsonl
```

Mở `web.html#gw-ports-snapshot` trong trình duyệt và chọn tệp JSONL. Màn hình đọc event `started` của một lần chạy, giới hạn tệp 256 KiB, rồi hiển thị tab và trạng thái RS485/Ethernet theo ID trong snapshot. Tệp được đọc trong bộ nhớ trình duyệt. Tệp không hợp lệ sẽ xóa danh sách đã nạp và hiển thị lỗi. Xóa tệp JSONL khi xem xong.

Có thể đổi `--hardware-config` sang `configs/lab/lab-1rs485-1eth.hardware.json` hoặc `configs/lab/lab-3rs485-4eth.hardware.json` với cùng executable. Mục **Sơ đồ mẫu** và các màn hình demo khác tiếp tục dùng dữ liệu mẫu. Bản chụp phục vụ kiểm thử native với dữ liệu mô phỏng tại thời điểm khởi động; Web API đã có ở mục dưới, xác minh cổng trên phần cứng còn thuộc gate target. Xem [contract JSONL](../docs/development/runtime-lab-cli.md).

## Nguồn trực tuyến qua API lab PL10

Mục **Runtime trực tuyến** đọc `GET /api/v1/hardware/capabilities` cùng origin khi demo được phục vụ bởi harness PL10 có phiên lab được cấp quyền. Danh sách và chi tiết lấy từ Runtime IPC qua adapter Manager C++. UI hiển thị chưa có dữ liệu khi chưa đăng nhập, thiếu quyền, mất IPC hoặc snapshot hết hạn. Trạng thái resource hết tuổi hiển thị dữ liệu cũ.

Harness kiểm thử chỉ bind loopback. Mở file HTML trực tiếp tiếp tục dùng nhập JSONL.
Đã có [Manager Drogon/HTTPS](../docs/development/pl10-manager-https.md) loopback
với form đăng nhập/đăng xuất, cookie HttpOnly và kiểm quyền backend. Khi được
service phục vụ, CSP chặn Chart/font CDN của demo; danh sách/chi tiết cổng và
form hoạt động bằng code tại chỗ. LAN/target và Web sản phẩm chưa nghiệm thu.
Xem [projection API](../docs/development/pl10-capabilities-web-api.md).

## WebApiRouter v1 (Chặng 3C-UI)

Contract theo [docs/development/web-api-router-v1.md](../docs/development/web-api-router-v1.md). Mọi thao tác ghi quản trị khóa theo `canAdmin` và đi qua `ConfirmDialog`; mật khẩu và `key_pem` bị xóa khỏi trạng thái reactive ngay sau khi gửi, token support chỉ hiện một lần và không vào storage.

| Nhóm | Phương thức client | Endpoint | View |
| --- | --- | --- | --- |
| OP04 | `changePassword`, `getAccounts`, `adminResetPassword`, `adminUpdateAccountState`, `validateTlsKeypair` | `/api/v1/auth/password`, `/auth/accounts[/reset-password|/state]`, `/tls/validate` (400 vẫn trả report) | `SystemView` |
| MX10 | `getSupportSessions`, `createSupportSession`, `revokeSupportSession` | `/api/v1/support/sessions[/<id>|all]` | `SupportSessionsView` (`/support`) |
| OP06/MX01 | `getCommissioningStatus`, `setCommissioningBindings`, `getCommissioningReport` | `/api/v1/commissioning/{status,bindings,report}` | `CommissioningView` (`/commissioning`) |
| RL07 | `getOtaJobs`, `submitOtaJob` (không gửi `source`), `triggerOtaMaintenance`, `cancelOtaJob` | `/api/v1/ota/jobs[/<id>/maintenance|/cancel]` | `OtaJobsView` (`/ota`) |

Lưu ý: backend hiện trả `503` cho commissioning/OTA cho tới khi Manager sở hữu engine; UI hiện lỗi rõ ràng, không rơi về mock. `GET /commissioning/status` chỉ trả `device_id` và preflight; đầy đủ role/profile/transport nằm trong báo cáo. Chưa có route `GET /api/v1/ota/jobs/<id>` ở client.

## Chặng 3D: đủ 14/14 route có UI và job CI `web-ui`

- `CommissioningView` có form `POST /api/v1/commissioning/bindings` (chỉ `admin`, qua `ConfirmDialog`; role `pcc_meter|pv_inverter|bess_pcs|weather_sensor`, transport `rs485|modbus_tcp`). Lỗi 400/409 hiện `reason` và `detail`; sau khi lưu, trạng thái gate được đọc lại.
- `.github/workflows/native.yml` có job `web-ui` (Node 22): `npm ci`, typecheck, test, build, rồi kiểm `dist/` < 650 KiB, 0 URL CDN và không có chuỗi mock. Job chưa chạy trên GitHub; mới kiểm cú pháp YAML bằng gói `yaml`.

## Manager phục vụ web_ui/dist (Đường 1 · Mục 1)

Sau `npm.cmd run build`, đặt thêm trường `web_dist_dir` (đường dẫn tuyệt đối tới thư mục `dist/`) vào file cấu hình `sbk-edge-manager-web`. Manager khi đó phục vụ `index.html`, `/assets/*` và các route SPA (`/login`, `/status`, `/ports`, `/devices`, `/control`, `/history`, `/reports`, `/network`, `/alarms`, `/settings`, `/system`, `/support`, `/commissioning`, `/ota`) với CSP nghiêm ngặt (không `unsafe-inline` cho script, không CDN). `/api/*` không bao giờ fallback về `index.html`. Không khai báo `web_dist_dir` thì Manager giữ nguyên trang `web_file` cũ. Khi cài đặt, nếu `web_ui/dist/index.html` đã có lúc configure, CMake cài `dist/` vào `share/sbk-edge/web_ui`. Chi tiết: [web-api-router-v1.md](../docs/development/web-api-router-v1.md).
