# WebApiRouter v1 (Chặng 3B): HTTP API cho OP04, MX10, OP06/MX01 và RL07

`sbk::edge::web_api_router` (`apps/manager/web/api_router.{hpp,cpp}`) là tầng định tuyến HTTP **độc lập Drogon**. Nó chỉ nhận
`WebHttpRequest` và trả `WebHttpResponse` (kiểu thuần), nên build và chạy unit/ASan/TSan test được trên mọi preset Linux dù VM
offline không có Drogon. Adapter Drogon trong `apps/manager/web/https_main.cpp` chỉ chuyển đổi request/response và cookie.

Public header không lộ `nlohmann_json` hay OpenSSL. Router không giữ trạng thái thay đổi: đồng bộ nằm trong `SessionAuthority`,
`CommissioningEngine` (một mutex nội bộ) và `OtaJobService` (op mutex + view mutex), nên có thể gọi đồng thời từ nhiều luồng.

## Quy tắc chung

- Thứ tự kiểm tra trong `dispatch`: body > 64 KiB (`max_api_body_bytes`) → `413 payload_too_large`; path lạ → `404 not_found`;
  method sai trên path đã biết → `405 method_not_allowed`; xác thực/quyền; service tùy chọn vắng → `503 service_unavailable`;
  parse JSON.
- Quyền luôn kiểm ở backend qua `SessionAuthority::grant_in_zone(token, zone, now, true, access)`:
  `unauthenticated → 401`, `forbidden → 403`, `rate_limited → 429`. Phiên support MX10 chỉ qua được `read`/`alarm_read` trên
  `vpn`; mọi route ghi trả `403`. `wan_public` bị chặn fail-closed.
- JSON request dùng `detail::parse_web_json` (`strict_json.hpp`): khóa trùng, JSON hỏng hoặc lồng quá 16 cấp → `400 invalid_json`;
  khóa lạ, thiếu khóa hoặc sai kiểu → `400 invalid_request`. Lỗi không bao giờ chứa mật khẩu, salt, hash, token hay private key.
- Mật khẩu/`key_pem` được chép ra `Secret` (RAII, `OPENSSL_cleanse` khi hủy) và bản gốc trong cây JSON được xóa ngay.
  Adapter Drogon cũng cleanse bản sao body sau `dispatch`.
- Body lỗi luôn là `{"error":"<mã>"}`; thời gian mặc định khi thiếu: `now = steady_clock::now()`, `deadline = now + 3 s`,
  `now_utc = system_clock::now()`.
- `rotated_session_token` chỉ có ở `POST /api/v1/auth/password` thành công; lớp HTTP đặt lại cookie `Secure; HttpOnly; SameSite=Strict`.
  Token không bao giờ nằm trong body.

## Bảng endpoint

| Nhóm | Method và path | Quyền (zone) | Kết quả |
| --- | --- | --- | --- |
| OP04 | `POST /api/v1/auth/password` | `password_change` (`local_lan`; `restricted`/support/vpn/wan bị chặn) | Body `{current_password,new_password}`. `200 {"status":"ok"}` + `rotated_session_token`; `400/401/403/409/504` theo `change_password`. |
| OP04 | `GET /api/v1/auth/accounts` | `account_admin` | `200` = `format_accounts_json` (id/role/disabled/has_active_session + audit). |
| OP04 | `POST /api/v1/auth/accounts/reset-password` | `account_admin` | Body `{username,new_password}`; `200/400/403/404/409/504`. |
| OP04 | `POST /api/v1/auth/accounts/state` | `account_admin` | Body `{username, disabled?:bool, role?:string}` (ít nhất một); `409 last_active_admin_protected`. |
| OP04 | `POST /api/v1/tls/validate` | `account_admin` | Body `{cert_pem,key_pem}`; `200` nếu hợp lệ, `400` nếu không; trả `{valid,reason,subject,sha256_fingerprint_hex,not_before_epoch,not_after_epoch,key_bits}`. |
| MX10 | `GET /api/v1/support/sessions` | `account_admin` | `200` = `format_support_sessions_json` (không token). |
| MX10 | `POST /api/v1/support/sessions` | `account_admin` | Body `{support_actor,ticket_id,scopes:[...],ttl_seconds?}`; `201 {session_id,token,ttl_seconds}` (token chỉ trả một lần), `400/403/429`. |
| MX10 | `DELETE /api/v1/support/sessions/<id>` | `account_admin` | `<id>=all` thu hồi tất cả; `200 {"revoked":n}` hoặc `404`. |
| OP06/MX01 | `GET /api/v1/commissioning/status` | `read` (`local_lan` hoặc support trên `vpn`) | `200 {hardware_profile_hash,binding_digest,inventory_gate,preflight_gate,shadow_gate,invalidation_reason,consecutive_good_cycles,required_good_cycles,control_enable_eligible,binding_count,devices[]}`; `503` nếu không có engine. |
| OP06/MX01 | `POST /api/v1/commissioning/bindings` | `config_write` | Body `{hardware_profile_hash,bindings:[{device_id,role,profile_id,profile_version,transport,unit_id,rated_kw,bus_id?,host?,port?}]}` (tối đa 256). `200 {binding_digest,digest_changed,binding_count}`; `409` cho `duplicate_*`/`max_devices*`, `400` cho lỗi còn lại kèm `{reason,detail}`. |
| OP06/MX01 | `GET /api/v1/commissioning/report` | `read` | `200` báo cáo có `report_sha256` (`site_id` lấy từ `WebApiServices::site_id`); `409 report_not_ready` khi `control_enable_eligible=false`. |
| RL07 | `GET /api/v1/ota/jobs` | `read` | `200` = `OtaJobService::format_status_json`; `503` nếu không có service. |
| RL07 | `GET /api/v1/ota/jobs/<job_id>` | `read` | `200` snapshot công khai (không `idempotency_key`, không đường dẫn) hoặc `404`. |
| RL07 | `POST /api/v1/ota/jobs` | `ota_upload` | Body `{job_id,idempotency_key,release_id,target_version,artifact_sha256,artifact_bytes,max_boot_attempts?}`. Nguồn luôn là `web` (khóa `source` bị từ chối). `201/200 replay/400/409/500`. |
| RL07 | `POST /api/v1/ota/jobs/<id>/maintenance` | `ota_upload` | Body tùy chọn `{timeout_ms}` (1000–3600000, mặc định 60000); `deadline_ms = now_ms + timeout_ms` theo `steady_clock`. `200` (granted → `installing`), `409` (deferred), `503`. |
| RL07 | `POST /api/v1/ota/jobs/<id>/cancel` | `ota_upload` | Body tùy chọn `{reason}`. `200` (chưa cài), `409 cancel_forbidden_after_install_start`, `404`. |
| OP-vận hành | `GET /api/v1/telemetry/snapshot` | `read` | `200 {sampled_utc_ms,points:[{id,group,unit,value,quality,age_ms}]}`; `503` nếu chưa có `TelemetryProvider`. |
| OP-vận hành | `GET /api/v1/devices` | `read` | `200 {devices:[{id,bus_id,profile,poll_state,quality,age_ms}]}`; `503` nếu chưa có `DeviceStatusProvider`. |
| OP-vận hành | `POST /api/v1/control/intents` | `control_write` (`operator`/`admin` trên `local_lan`) | Body đúng 2 khóa `{target,setpoint_kw}`; `200 {id,stages}`; `400/409/503` kèm `{"error":reason}`. |
| OP-vận hành | `GET /api/v1/control/intents/<id>` | `read` | `200 {id,stages:{accepted,dispatched,readback_verified,effect_observed}}` hoặc `404`. |
| OP-vận hành | `GET /api/v1/history?series=&from_utc_ms=&to_utc_ms=&limit=&cursor=` | `read` | `200 {rows:[{utc_ms,value,quality}],next_cursor}`; `400`, `404 series_not_found`, `503`. |

Phản hồi ghi RL07: `{status, accepted, idempotent_replay, reason, stage, job_id, revision}`.

## Hợp đồng phiên và cảnh báo cho Vue (sửa lỗi nghiệm thu B3/B4)

`/api/v1/auth/session` do adapter `https_main.cpp` phục vụ (không nằm trong `WebApiRouter`), dùng `SessionAuthority::describe_session` và `format_session_info_json` để có test không cần Drogon:

| Method | Kết quả |
| --- | --- |
| `POST` (login) | `200 {"authenticated":true,"username":"<user>","role":"viewer|operator|admin|..."}` + cookie `__Host-sbk_session`; vẫn chứa `authenticated` nên tương thích client cũ. |
| `GET` | Không body/query. Cookie hợp lệ: `200` cùng body như trên. Thiếu/sai dạng/hết hạn/đã logout: `401 {"error":"unauthenticated"}`. Chỉ đọc: không tiêu rate credit, không gia hạn idle, không lộ token. |
| `DELETE` | `200 {"authenticated":false}` (không đổi). |
| Khác | `405 method_not_allowed` + `Allow: GET, POST, DELETE`. |

Vue (`web_ui/src/api/client.ts`) fail-closed: phản hồi thiếu `username` (chuỗi không rỗng) hoặc `role` ngoài `viewer|operator|admin` bị coi là phiên không hợp lệ (`user = null`).

MX05 (`mx05_alarms.cpp`): `GET /api/v1/alarms/current` trả `{manager_epoch, active:{rule_id,rule_revision,occurrence_id,acknowledged}|null, can_ack, source_state, production_kw, sample_age_ms, sample_max_age_ms}`; `POST /api/v1/alarms/ack` yêu cầu đúng ba khóa `{manager_epoch, rule_id, occurrence_id}`. Vue đọc đúng snapshot này (không còn `{alarms:[...]}` hay `{id}`); backend giữ nguyên.

## Quyết định thiết kế

- Router **không** tự tạo `site_id`; adapter cấp qua `WebApiServices::site_id`. `report_id` = `rpt-<UTC compact>`.
- `now_ms` của OTA/commissioning là `steady_clock` (cùng miền thời gian với `runtime_maintenance_client`).
- `409` cho trùng/vượt hạn mức binding, `400` cho dữ liệu sai (bus lạ, role lạ, hash rỗng, danh sách rỗng).
- Giới hạn tốc độ theo phiên của `SessionAuthority` (2 token/giây) vẫn áp dụng: client bị `429`; test dùng đồng hồ ảo.
- Adapter `https_main.cpp` (bật khi `SBK_EDGE_WEB_API_ROUTER`, tức khi target `sbk::edge::web_api_router` tồn tại) hiện chỉ có listener
  LAN nên `zone = local_lan`; `CommissioningEngine` và `OtaJobService` chỉ được Manager web sở hữu khi bật opt-in qua `WebStack` (mục
  "WebStack" bên dưới), nếu không các route phụ thuộc chúng trả `503 service_unavailable`. Phiên support trên `vpn` cần listener VPN riêng (ngoài phạm vi 3B).

## Build và test

```
cmake --preset linux-debug && cmake --build --preset linux-debug --target sbk-edge-web-api-router-tests
ctest --test-dir build/linux-debug -L web_api
```

Test `sbk-edge-web-api-router-tests` (nhãn `web_api;op04;mx10;rl07;concurrency`) có 7 nhóm: OP04, MX10, OP06/MX01, RL07 trên
`LinuxDurableFiles` thật, ma trận role/zone cho 16 cặp method+path, kiểm tra đầu vào (413/JSON/503) và đồng thời (TSan). Ba nhóm đầu và
nhóm RL07 dùng phiên thật của `SessionAuthority` (PBKDF2 600.000 vòng, băm một lần cho cả file). Test RL07 cần thư mục tạm là filesystem thật
(không phải tmpfs) vì `DurableFiles` yêu cầu FIEMAP và đường dẫn không cho group/other ghi.

## SpaAssetServer: phục vụ web_ui/dist (Đường 1 · Mục 1)

`SpaAssetServer` (`apps/manager/web/spa_assets.{hpp,cpp}`, thuộc `sbk_edge_web_api_router`, không phụ thuộc Drogon) phục vụ bản build `web_ui/dist/` chỉ-đọc.

- **An toàn filesystem:** constructor mở gốc bằng `open(O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)` và yêu cầu `index.html` là regular file, nếu không ném `runtime_error("spa_root_invalid")`. Mỗi request đi từng segment qua `openat(..., O_NOFOLLOW|O_CLOEXEC)`, thư mục trung gian thêm `O_DIRECTORY`, file cuối phải `S_ISREG`, `st_size ≤ 2 MiB` (vượt → 413). Symlink (kể cả symlink gốc), directory, dotfile → 404. Độ sâu ≤ 4, tên segment chỉ `[A-Za-z0-9._-]`, không bắt đầu bằng `.`.
- **Path:** chỉ `GET` (khác → 405). Bỏ query string. Path rỗng, không bắt đầu `/`, có NUL/`\`/`..`/`%`/ký tự điều khiển hoặc > 256 byte → 400. `/api` và `/api/...` luôn 404, không bao giờ fallback về `index.html`; `/assets/...` thiếu file cũng 404.
- **Route SPA (trả `index.html`, `Cache-Control: no-store`, CSP đầy đủ):** `/`, `/login`, `/status`, `/ports`, `/devices`, `/control`, `/history`, `/reports`, `/network`, `/alarms`, `/settings`, `/system`, `/support`, `/commissioning`, `/ota`.
- **MIME allowlist:** `.html`, `.js`/`.mjs`, `.css`, `.woff2`, `.svg`, `.png`, `.ico`, `.json`; đuôi khác → 404. File dưới `/assets/` có `public, max-age=31536000, immutable`, file tĩnh khác `no-cache`.
- **CSP:** `default-src none; script-src self; style-src self unsafe-inline; font-src self; img-src self data:; connect-src self; frame-ancestors none; base-uri none; form-action self` (không `unsafe-inline` cho script, không CDN). Asset không phải HTML và lỗi dùng `default-src none`. Adapter thêm `X-Content-Type-Options: nosniff` và `Referrer-Policy: no-referrer`.
- **Thread-safe:** `serve()` chỉ dùng fd gốc chỉ-đọc và fd cục bộ theo request.
- **Cấu hình Manager:** `https_main.cpp` chỉ bật khi file cấu hình có thêm trường `web_dist_dir` (đường dẫn thư mục dist). Không khai báo thì giữ nguyên trang `web_file` cũ ở `/` và `/web.html`; `web_file` vẫn là trường bắt buộc. Khi bật, `/` và các route SPA và `/assets/...` do `SpaAssetServer` phục vụ. `CMakeLists.txt` cài `web_ui/dist` vào `share/sbk-edge/web_ui` nếu `web_ui/dist/index.html` tồn tại lúc configure.
- **Test:** `sbk-edge-web-spa-assets-tests` (nhãn `web_api;op05;concurrency`) gồm 6 nhóm: index và route SPA, MIME/cache, chặn fallback API và sai method, traversal/symlink/dotfile/đuôi lạ, file quá cỡ và gốc không hợp lệ, đọc đồng thời 4 luồng.

## WebStack: composition độc lập Drogon (Chặng 4A)

`WebStack` (`apps/manager/web/include/sbk_edge/manager/web/web_stack.hpp`, `web_stack.cpp`, thuộc `sbk_edge_web_api_router`, không phụ thuộc Drogon, `libmodbus`, CURL; header không lộ `nlohmann/json` hay OpenSSL) nối `SessionAuthority` + `WebApiRouter` + `SpaAssetServer` và tùy chọn `OtaJobService` + `CommissioningEngine`, rồi cho một điểm vào duy nhất `handle_http(const WebHttpRequest&)`.

- **Điều phối:** path `/api`, `/api/...` hoặc path `WebApiRouter::handles_path` nhận → chỉ `WebApiRouter::dispatch` (route `/api/*` không tồn tại trả `404` JSON, **không bao giờ** rơi sang `index.html`). Path khác → `SpaAssetServer::serve` nếu có `web_dist_dir` (giữ status/content_type/body), nếu không → `404 {"error":"not_found"}`. Header bảo mật SPA (CSP, `Cache-Control`) vẫn do adapter Drogon lấy trực tiếp từ `spa_assets()`; `WebHttpResponse` không có trường header.
- **`WebStackConfig`:** `sessions` (bắt buộc, `nullptr` → `std::invalid_argument`), `site_id`, `ota_state_dir` + `ota_initial_slots` + `ota_maintenance`, `external_ota_jobs`, `enable_commissioning` + `commissioning_limits`, `external_commissioning`, `web_dist_dir`.
- **Fail-closed:**
  - Không đặt `ota_state_dir`/`external_ota_jobs` → `ota_jobs() == nullptr` → `/api/v1/ota/jobs*` trả `503 service_unavailable`. Tương tự commissioning.
  - `ota_state_dir` cùng `external_ota_jobs`, hoặc `enable_commissioning` cùng `external_commissioning` → `std::invalid_argument`.
  - `ota_state_dir` phải là thư mục có sẵn, chủ sở hữu euid, mode `0700` (theo `open_durable_files`); `WebStack` không tự tạo. Không mở được kho hoặc `ota_job_state.json` hỏng/sai slot → `std::runtime_error` (`web_stack_ota_store_open_failed` / `web_stack_ota_open_failed:<detail>`), **không xóa hay ghi đè** file hỏng, thông báo không chứa đường dẫn.
  - `web_dist_dir` sai → `std::runtime_error("spa_root_invalid")`.
  - `ota_maintenance == nullptr` → `POST .../maintenance` trả `503` theo contract `OtaJobService`.
- **`CommissioningEngine` nội bộ** (khi `enable_commissioning` và không có `external_commissioning`) dùng `commissioning_limits` nếu có, nếu không dùng giới hạn lab thận trọng (16 thiết bị, 8/bus, bus `rs485_1`/`rs485_2`, RTT 500 ms, 3 chu kỳ tốt, sai số 10%). Production nên truyền `external_commissioning` dựng từ hardware profile.
- **Cấu hình `https_main.cpp`** (chỉ khi `SBK_EDGE_WEB_API_ROUTER` và không `SBK_EDGE_HORUS_WEB`), mọi trường đều opt-in; không khai báo thì giữ 100% hành vi cũ:
  - `ota_job_store_dir` (string không rỗng) **đi cùng** `ota_slots` (object đúng 5 chuỗi `active_slot`, `inactive_slot`, `last_good_slot`, `current_version`, `last_good_version`). Thiếu một trong hai, sai kiểu hoặc thừa khóa → `web_config_invalid`, tiến trình thoát (fail-closed).
  - `commissioning_enabled` (boolean) và `commissioning_site_id` (string 1–64 ký tự, mặc định `"site"`; chỉ hợp lệ khi có `commissioning_enabled`).
  - `web_dist_dir` hoạt động y nguyên qua `WebStack`.
  - Manager web **chưa** có Runtime maintenance peer, nên khi bật OTA, `POST .../maintenance` trả `503` cho tới khi được nối.
- **Test:** `sbk-edge-web-stack-e2e-tests` (nhãn `web_api;op06;rl07;concurrency`, 7 ca) chạy HTTP → RBAC → `CommissioningEngine` (quét thật qua `BusOwnerScanAdapter` trên PTY, khung Modbus RTU CRC-16) → `OtaJobService` (`LinuxDurableFiles` + `SeqpacketMaintenanceClient` trên `socketpair(SOCK_SEQPACKET)`, kể cả khởi động lại stack trên cùng thư mục) → `SpaAssetServer` (cây dist trong thư mục tạm), cộng ca fail-closed và ca không rò FD/đường dẫn/secret. Không mock dịch vụ nào; chỉ Runtime ở đầu kia socket là giả.

```
cmake --preset linux-debug && cmake --build --preset linux-debug --target sbk-edge-web-stack-e2e-tests
ctest --test-dir build/linux-debug -L web_api --output-on-failure
```

## Endpoint vận hành: telemetry, devices, control intents, history (Chặng 4B)

Năm route mà `web_ui/src/api/client.ts` gọi. Router chỉ định tuyến, kiểm tra quyền và đầu vào, rồi serialize JSON; dữ liệu đến từ 4 provider trừu tượng trong `operational_providers.hpp` (kiểu thuần, không lộ nlohmann/SQLite/OpenSSL/Drogon). `WebApiServices` và `WebStackConfig` có thêm 4 con trỏ tùy chọn `telemetry`, `devices`, `control_intents`, `history` (mặc định `nullptr`): caller cũ biên dịch và chạy y nguyên.

- **Fail-closed:** thứ tự kiểm tra là xác thực/RBAC (`401/403/429`) → provider (`nullptr` hoặc provider báo không sẵn sàng → `503 {"error":"service_unavailable"}`) → kiểm tra tham số (`400`) → provider.
- **Chất lượng dữ liệu:** `quality` thuộc `GOOD|STALE|BAD|UNAVAILABLE`. `value` là `null` khi không có giá trị hoặc không hữu hạn (NaN/Inf); router **không bao giờ** biến giá trị thiếu thành `0` hay `GOOD`. `age_ms` là số nguyên không âm hoặc `null`.
- **Điều khiển:** `stages` có đủ 4 giai đoạn `accepted`, `dispatched`, `readback_verified`, `effect_observed` với giá trị `pending|done|failed|unknown` do provider báo; router không tự đặt giai đoạn nào thành `done`. `POST` nhận đúng 2 khóa; `target` 1–64 ký tự `[A-Za-z0-9._-]`, không chứa `..`; `setpoint_kw` là số hữu hạn (dấu âm thuộc ngữ nghĩa của provider). Provider từ chối trả `400`, `409` hoặc `503`; mã khác thành `500 internal_error`; `reason` ngoài `[a-z0-9_]{1,64}` bị thay bằng `rejected`. Phiên support (kể cả trên `vpn`) và `viewer` nhận `403` ở `POST`; các `GET` đọc được với support trên `vpn`.
- **History:** query string phân tích chặt, bắt buộc `series`, `from_utc_ms` (≥ 1), `to_utc_ms` (≥ from, bao gồm cả mốc này), `limit` (1–100, `HISTORY_MAX_LIMIT`), tùy chọn `cursor`; khóa lặp, lạ, giá trị rỗng, percent-encoding hoặc `..` trong `series` đều `400 bad_request`. `next_cursor` là `null` ở trang cuối. Router đọc query từ `WebHttpRequest::path`; trong `https_main.cpp`, `GET /api/v1/history` là route duy nhất nhận query (nối `?query` vào path), mọi route khác vẫn từ chối query.
- **`HistoryStoreQueryAdapter`** (`history_query_adapter.{hpp,cpp}`, target `sbk_edge_web_history_adapter`, chỉ có khi `SBK_EDGE_ENABLE_HISTORY_STORAGE=ON`): bọc `HistoryStore` (OP01, SQLite WAL) với bảng `tên series → history::Series`; một `std::mutex` nội bộ tuần tự hóa mọi `read` (mỗi kết nối `HistoryStore` thuộc một luồng) nên gọi đồng thời an toàn. Series lạ → `404 series_not_found`; cursor `"<start_utc_ms>:<segment_id>"` sai định dạng hoặc ngoài cửa sổ → `400 invalid_cursor`; lỗi kho → `503` (không lộ chi tiết SQLite hay đường dẫn). Ánh xạ `Minute` → dòng: có mẫu tốt và có giá trị hữu hạn → `value` lấy theo thứ tự `last`, `mean`, `delta`, `quality = discontinuity ? STALE : GOOD`; không có mẫu tốt → `null` + `UNAVAILABLE`; có mẫu nhưng đứt đoạn và không có giá trị → `null` + `STALE`. Kho OP01 không cho phép gauge có `discontinuity`, nên `STALE` thực tế chỉ xuất hiện ở bộ đếm năng lượng (`delta` là mức tăng trong phút).
- **`https_main.cpp`:** đăng ký 5 route (và regex `^/api/v1/control/intents/[A-Za-z0-9._-]{1,128}$`). Manager web **chưa** có nguồn telemetry/devices/control/history sống, nên chưa truyền provider nào: cả 5 route trả `503` cho tới khi cấu hình nối provider thật (ngoài phạm vi Chặng 4B).
- **Test:** `sbk-edge-web-operational-routes-tests` (nhãn `web_api;op01;concurrency`, 9 ca; 7 ca khi không bật history). Telemetry/devices/control dùng provider giả; history dùng `HistoryStore` và `HistoryStoreQueryAdapter` thật trên SQLite WAL (cần `-DSBK_EDGE_ENABLE_HISTORY_STORAGE=ON`).

```
cmake --preset linux-debug -DSBK_EDGE_ENABLE_HISTORY_STORAGE=ON && cmake --build --preset linux-debug --target sbk-edge-web-operational-routes-tests
ctest --test-dir build/linux-debug -L web_api --output-on-failure
```

## Giới hạn

- `https_main.cpp` cần Drogon nên không link được trên VM offline; adapter chỉ được đối chiếu chữ ký và chưa chạy thật. HIL/HTTP thật chưa xác minh.
- Chưa có route cho `POST /api/v1/ota/jobs/<id>` bước tải/preflight (do update-agent điều khiển, không qua HTTP).
