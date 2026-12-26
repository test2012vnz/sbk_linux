# OP06 + MX01 · Bounded scanner, commissioning gate và báo cáo có hash (GAP01)

Tài liệu kỹ thuật cho phần **back-end** của `OP06` (`8 SP`) và `MX01` (`8 SP`) trong thư viện thuần C++20 `libs/commissioning/` (`sbk_edge_commissioning`, alias `sbk::edge::commissioning`). Đã xác minh 4 biến thể trên Ubuntu VMware; phần Web UI wizard (FE), nối vào Runtime/Manager và kiểm thử thiết bị thật/HIL thuộc mốc riêng.

## 1. Phạm vi và phụ thuộc

- Phụ thuộc: `sbk::edge::domain` (chỉ dùng `PointQuality`), `nlohmann_json::nlohmann_json` và `OpenSSL::Crypto` (PRIVATE, không lộ ra public header), `Threads::Threads`. Không kéo Protobuf, ZeroMQ hay Drogon.
- Thư viện **không mở transport**: dữ liệu vào là mẫu do Runtime/bus owner cấp. Scanner gọi thăm dò qua `ScanProbeBackend` (AGENTS.md §4: mỗi physical RS485 bus có đúng một owner).
- Không chứa secret/credential/token; báo cáo chỉ gồm định danh thiết bị, hash và trạng thái gate.

## 2. Bounded Scanner (`OP06`)

Tệp: `include/sbk_edge/commissioning/bounded_scanner.hpp`, `src/bounded_scanner.cpp`.

| Thành phần | Vai trò |
| --- | --- |
| `Endpoint` | RS485 (`bus_id` + `unit_id` 1..247, `host` rỗng, `port` 0) hoặc Modbus TCP (`host` + `port` 1..65535 + `unit_id` 0..255, `bus_id` rỗng). Dùng chung với `DeviceBinding`. `endpoint_key()` là khóa định danh chuẩn để phát hiện trùng. |
| `ScanLimits` | `max_targets`, `max_probes_per_sec`, `per_probe_timeout_ms`, `max_duration_ms` (mọi giá trị phải > 0). |
| `ScanProbeBackend` | Giao diện bus owner: `probe(endpoint, timeout_ms, stop_token)`. |
| `ScanClock` / `SteadyScanClock` | Đồng hồ monotonic (ms) và chờ có thể bị `stop_token` ngắt; thay bằng đồng hồ ảo trong test. |
| `BoundedScanner::scan` | Chạy tuần tự, mỗi lần một probe, theo thứ tự danh sách. |

Hành vi:

- **Validate trước khi chạm bus** (`validate`): `invalid_limits`, `empty_targets`, `too_many_targets`, `invalid_endpoint`, `duplicate_endpoint`. Yêu cầu sai trả `ScanStatus::invalid_request` kèm `error_code` và không gọi backend.
- **Rate limit:** khoảng cách tối thiểu giữa hai lần bắt đầu probe là `ceil(1000 / max_probes_per_sec)` ms theo đồng hồ monotonic, nên không bao giờ có quá `max_probes_per_sec` probe trong một cửa sổ 1 s.
- **Timeout:** `timeout_ms = min(per_probe_timeout_ms, thời gian còn lại)`. Phản hồi có `rtt_ms` vượt timeout không được tính là tìm thấy (`error_code = probe_timeout`).
- **Thời lượng tổng:** nếu probe kế tiếp không kịp trước `max_duration_ms` thì dừng với `ScanStatus::duration_exceeded`, giữ kết quả đã có.
- **Cancel tức thời:** `std::stop_token` được kiểm tra trước mỗi probe, trong lúc chờ rate-limit (đánh thức ngay) và truyền xuống backend. Kết quả `ScanStatus::cancelled` giữ nguyên `probed_count`, `found_count` và danh sách đã thu được **trước** probe bị hủy. Nếu `stop` được yêu cầu (hoặc backend trả `error_code = "cancelled"`) ngay lúc một probe đang chạy trả về, kể cả **probe cuối cùng**, scan trả `cancelled` và bỏ kết quả probe đó; không bao giờ báo `completed`.
- **Đo thời gian thật (B5):** ngoài `rtt_ms` backend tự khai, scanner đo bằng `ScanClock` quanh `probe()` và dùng `max(rtt backend, thời gian đo)`. Nếu vượt `timeout_ms` thì endpoint không được tính tìm thấy (`probe_timeout`) và `rtt_ms` ghi giá trị thật (không kẹp về timeout).
- **Kết quả:** `DiscoveredEndpoint` (endpoint, `reachable`, `model_hint`, `firmware_hint`, `rtt_ms`, `error_code`) cho mọi endpoint đã quét, cùng `probed_count`, `found_count`, `elapsed_ms`.

## 3. Commissioning Engine (`MX01` + inventory của `OP06`)

Tệp: `include/sbk_edge/commissioning/commissioning_engine.hpp`, `src/commissioning_engine.cpp`. Toàn bộ trạng thái nằm sau một `std::mutex`; không gọi ra ngoài khi giữ lock.

### 3.1 Inventory và `binding_digest`

`set_bindings(hardware_profile_hash, bindings, now_ms)` là **giao dịch**: nếu bị từ chối, trạng thái đang chạy giữ nguyên.

| Mã lỗi (`BindingError`) | Điều kiện |
| --- | --- |
| `invalid_limits` | `CommissioningLimits` không hợp lệ (số 0, tolerance ngoài `[0,1]`). |
| `invalid_hardware_profile_hash`, `empty_bindings` | hash rỗng/ký tự điều khiển; danh sách rỗng. |
| `max_devices_exceeded`, `max_devices_per_bus_exceeded` | vượt `max_devices` hoặc `max_devices_per_rs485_bus`. |
| `empty_device_id`, `empty_profile_id`, `invalid_field` | rỗng, dài quá 128 ký tự, ký tự điều khiển, `profile_version` rỗng, role sai. |
| `invalid_endpoint`, `invalid_rated_kw` | sai dạng endpoint; `rated_kw` âm hoặc không hữu hạn. |
| `duplicate_device_id`, `duplicate_endpoint` | trùng `device_id`; trùng `bus_id + unit_id` hoặc `host + port + unit_id`. |
| `unknown_bus_id` | `bus_id` không có trong `allowed_bus_ids` (từ hardware profile). |

`binding_digest` là SHA-256 (hex thường, 64 ký tự) của JSON chuẩn hóa gồm tiền tố miền `sbk.commissioning.binding.v1`, `hardware_profile_hash` và toàn bộ binding **sắp theo `device_id`**: kết quả không phụ thuộc thứ tự đầu vào. Digest đổi khi đổi bất kỳ trường nào (`unit_id`, `bus_id`, `host`/`port`, `transport`, `role`, `profile_id`, `profile_version`, `rated_kw`), thêm/bớt thiết bị hoặc đổi `hardware_profile_hash`.

### 3.2 Preflight gate

`record_preflight_sample(device_id, sample, now_ms)` chỉ nhận mẫu thỏa **cả bốn** điều kiện: `quality == PointQuality::good`, `!stale`, `unit_and_sign_verified`, `read_rtt_ms <= max_rtt_ms`. Kết quả (`PreflightOutcome`): `passed`, `rejected_quality`, `rejected_stale`, `rejected_unit_sign_unverified`, `rejected_rtt`, `unknown_device`, `no_bindings`. Mẫu stale/invalid/unavailable không bao giờ trở thành GOOD hay số 0 hợp lệ (AGENTS.md §6). Mẫu xấu mới ghi đè mẫu đạt trước đó của thiết bị (fail-closed) và đưa bộ đếm shadow về 0. Gate chỉ `passed` khi **mọi** thiết bị của binding hiện hành đều đạt.

### 3.3 Shadow gate

`record_shadow_cycle(observation, now_ms)` yêu cầu preflight đã `passed` (nếu không trả `preflight_not_passed`). Một chu kỳ là **tốt** khi quan sát có đúng một mẫu cho mỗi thiết bị đã bind và mọi mẫu: `quality == good`, `!stale`, không lỗi truyền thông, và (trừ `weather_sensor`) có công suất hữu hạn thỏa:

- mọi thiết bị: `|P| <= rated_kw × (1 + power_tolerance_ratio)`;
- `pv_inverter` không hút công suất: `P >= -rated_kw × power_tolerance_ratio`, và tổng PV không vượt tổng định mức PV × `(1 + ratio)`.

Chu kỳ tốt tăng bộ đếm; chu kỳ xấu (hoặc thiếu/thừa/trùng thiết bị) đưa bộ đếm về 0 (`bad_cycle_reset`). Gate `passed` khi preflight `passed` và bộ đếm >= `min_consecutive_good_cycles`.

Quy ước dấu (kW): PV phát điện ≥ 0; PCC nhập từ lưới > 0, xuất < 0; BESS xả > 0, sạc < 0.

### 3.4 `control_enable_eligible()` và vô hiệu hóa khi đổi binding

`control_enable_eligible()` chỉ `true` khi `inventory`, `preflight` và `shadow` đều `passed` trên **binding hiện tại**. Mọi mẫu và bộ đếm gắn với binding hiện hành nên không có gate nào "thừa hưởng" từ binding cũ.

Khi `set_bindings` đổi `binding_digest` (và trước đó đã có binding): xóa mọi mẫu preflight, đưa bộ đếm shadow về 0, `preflight` và `shadow` thành `GateStatus::invalidated` với `invalidation_reason = "binding_changed"` và `control_enable_eligible()` về `false` ngay. Gate hết `invalidated` khi chạy lại và đạt trên binding mới. Gọi lại `set_bindings` với cùng nội dung (kể cả đổi thứ tự) không đổi gì.

## 4. Báo cáo có hash

`export_report_json(site_id, report_id, generated_at_utc)` trả `std::optional<std::string>` (`nullopt` nếu đối số rỗng, có ký tự điều khiển hoặc `generated_at_utc` không phải UTC, tức không kết thúc bằng `Z`). JSON compact, khóa theo thứ tự chữ cái:

`schema_version` (1), `report_id`, `site_id`, `generated_at_utc`, `hardware_profile_hash`, `binding_digest`, `control_enable_eligible`, `gates` (`inventory`, `preflight`, `shadow`: `status`, `reason` khi invalidated; shadow thêm `consecutive_good_cycles`, `required_good_cycles`), `devices[]` (binding đầy đủ + `preflight.passed/rtt_ms/reason`) và `report_sha256`.

`report_sha256` là SHA-256 của JSON chuẩn hóa **không có** trường `report_sha256`. `verify_commissioning_report_hash(json)` parse (không ném ngoại lệ, giới hạn 1 MiB), yêu cầu `schema_version == 1` và `report_sha256` là 64 ký tự hex thường, tính lại hash trên payload chuẩn hóa và so khớp bằng `CRYPTO_memcmp`. Trả `false` khi thiếu trường, JSON lỗi hoặc nội dung bị sửa. Bộ test quét đảo 1 bit tại **mọi** byte của báo cáo mẫu và xác nhận 100% bị phát hiện.

Báo cáo gắn với `report_id` và `generated_at_utc` do caller cấp. Hash bảo vệ tính toàn vẹn khi lưu/truyền, không phải chữ ký xác thực nguồn: nếu cần chống giả mạo thì ký bằng khóa của Manager ở tầng trên.

## 5. Thread-safety

Mọi hàm public của `CommissioningEngine` khóa một mutex duy nhất; `export_report_json` chụp trạng thái trong lock rồi mới băm, nên báo cáo luôn nhất quán và verify được ngay cả khi đang đổi binding đồng thời. `BoundedScanner` không giữ trạng thái chung giữa các lần `scan`.

## 6. Build và kiểm thử

```bash
cmake --build build/linux-debug --target sbk-edge-commissioning-tests
ctest --test-dir build/linux-debug --output-on-failure -L op06
ctest --test-dir build/linux-debug --output-on-failure -L mx01
```

Target `sbk-edge-commissioning-tests` có 6 ca (`tests/unit/commissioning/commissioning_test.cpp`), nhãn `op06`, `mx01`, `concurrency`. Lưu ý `gtest_discover_tests(... LABELS "a;b")` làm phẳng danh sách và chỉ giữ nhãn đầu, nên `tests/CMakeLists.txt` gắn lại đủ ba nhãn cho từng ca bằng một file include riêng (đã kiểm `ctest -N -L mx01` và `-L concurrency` đều thấy 6 ca).

| Ca kiểm thử | Phủ |
| --- | --- |
| `Op06Scanner.BoundedScanRateLimitCancelAndBounds` | rate-limit theo đồng hồ monotonic, cancel giữa probe/lúc chờ/trước khi chạy, `duration_exceeded`, phản hồi quá timeout, chặn rỗng/vượt `max_targets`/trùng/endpoint sai/limits sai và không chạm bus khi yêu cầu sai. |
| `Mx01Binding.BindingValidationRejectsDuplicateIdEndpointUnknownBusAndCapacity` | mọi `BindingError`, cùng unit khác bus hợp lệ, giao dịch từ chối giữ nguyên trạng thái. |
| `Mx01Gates.PreflightAndShadowGateRequireGoodQualityAndConsecutiveCycles` | quality/stale/unit-sign/rtt, bộ đếm shadow reset, 8 dạng chu kỳ xấu, mẫu preflight xấu hạ `control_enable_eligible`. |
| `Mx01Binding.ChangingBindingInvalidatesPreflightAndShadowGates` | 10 kiểu đổi binding đều đổi digest và `invalidated`; cùng nội dung/đổi thứ tự thì không; chạy lại gate trên binding mới. |
| `Mx01Report.ReportHashVerifiesAndDetectsSingleByteTampering` | verify đúng, đảo bit từng byte, sửa nội dung, thiếu trường, hash sai định dạng, không có từ khóa secret. |
| `Mx01Concurrency.ConcurrentReadsAndGateUpdatesAreRaceFree` | 5 luồng đọc/xuất/verify, nạp mẫu preflight/shadow và đổi binding liên tục; mọi báo cáo đều verify, 0 race dưới TSan. |

Kết quả 4 biến thể và đối chiếu SHA-256 xem [bằng chứng kiểm thử](../../build/evidence/op06-mx01-commissioning-vmware/report.md).

## 6a. BusOwnerScanAdapter và RegisterBusOwner (Đường 1 · Mục 2A)

- `RegisterBusOwner` (`bus_owner_scan_adapter.hpp`) là giao diện đọc chỉ đọc mà bus owner Runtime cung cấp: `owns_bus`, `bus_quarantined`, `read_registers` (FC03 holding / FC04 input). Không có hàm ghi nào trên đường scan; `PtyRtuPool` (libmodbus) khi tích hợp chỉ cần bọc `read_holding`/`read_input` thành giao diện này. Adapter không mở transport riêng (AGENTS.md §4: một owner mỗi bus), không phụ thuộc libmodbus.
- `BusOwnerScanAdapter` kế thừa `ScanProbeBackend`. Thứ tự kiểm tra: transport khác `rs485` → `unsupported_transport`; stop → `cancelled`; `!owns_bus` → `unknown_bus`; quarantined → `bus_quarantined` (0 byte ra bus). Sau đó lấy khóa theo `bus_id` (chờ khóa vẫn tôn trọng stop và ngân sách `timeout_ms`; hai bus khác nhau không chặn nhau) và duyệt bảng `ProbeSignature` trong tổng ngân sách đo bằng `ScanClock`.
- Kết quả theo signature: đọc được và khớp `expected_first_word` (hoặc không đặt) → `reachable` với `model_hint`; đọc được nhưng lệch hoặc exception → đánh dấu sống, thử signature kế; hết bảng mà đã thấy sống → `generic_modbus_rtu`. `timeout`/`crc_error`/`io_error` dừng ngay với mã tương ứng (nếu trước đó đã thấy sống thì vẫn báo `generic_modbus_rtu`); `quarantined`/`cancelled` dừng ngay.
- **Không kẹp RTT, không nhận phản hồi quá hạn (B5):** `rtt_ms` là thời gian đo thật (51 ms khi hạn 50 ms, chỉ chặn ở `UINT32_MAX`). Sau mỗi `read_registers`: stop được yêu cầu → `failed("cancelled")`; `elapsed > timeout_ms` → `failed("timeout")` dù bus owner báo `BusReadError::none`; kiểm lại hạn trước khi trả `generic_modbus_rtu`.
- Constructor ném `std::invalid_argument` khi bảng rỗng, `word_count` ngoài 1..16 hoặc `model_hint` rỗng/có ký tự điều khiển.
- Khóa theo bus dùng `std::mutex` + `try_lock` ngủ 1 ms thay vì `timed_mutex`, vì libtsan của gcc 13 báo sai với `pthread_mutex_clocklock`.
- **Bằng chứng tích hợp:** `sbk-edge-commissioning-pty-tests` (nhãn `op06;mx01;concurrency`) chạy `BoundedScanner` → adapter → bus owner dùng `openpty()` thật + khung Modbus RTU FC03/FC04 CRC-16 thật, có thread responder đóng vai thiết bị. Gồm: tìm 3/4 thiết bị với đúng model, từ chối bus lạ/quarantined/TCP, khung sai CRC, hủy giữa chừng, nạp kết quả vào `CommissioningEngine::set_bindings`, hai bus song song cộng thêm luồng thứ ba quét cùng bus (`max_concurrent_on_bus == 1`), và kiểm tra constructor.

## 7. Phần ngoài phạm vi (còn lại để đóng Story full-stack)

- Web UI commissioning wizard (FE) và HTTP route trong Manager; nối `ScanProbeBackend` vào bus owner thật của Runtime; lưu bền báo cáo và binding qua Manager config owner.
- Nguồn `hardware_profile_hash` và `allowed_bus_ids` từ `hardware.json` thật của board; ký báo cáo ở tầng Manager nếu cần xác thực nguồn.
- Kiểm thử trên thiết bị thật/HIL: hiện chỉ chạy host native với backend và đồng hồ giả lập.
