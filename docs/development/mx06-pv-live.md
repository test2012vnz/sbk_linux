# MX06 · Phân tích lệch công suất PV live (CP0–CP2 LAB)

Tài liệu kỹ thuật cho `libs/analytics` và điểm lấy mẫu opt-in LAB trong
`apps/runtime`, triển khai theo [kế hoạch MX06](mx06-pv-live-lab-plan.md).

## 1 Kiến trúc và quyền sở hữu

- **`libs/analytics` (`sbk::edge::analytics`):** thư viện C++20 thuần, không
  giữ trạng thái giữa các lần gọi (`stateless`), chỉ phụ thuộc
  `sbk::edge::domain` và `sbk_edge_build_options`. Không truy cập DB, IPC,
  transport hay cấu hình persistent.
- **Runtime giữ quyền sở hữu bus:** `DevicePolling::lab_snapshot_capture()`
  thu gom cùng một mốc `captured_at`, `runtime_epoch`, `config_revision`,
  `max_age`, `max_skew` và bản `std::shared_ptr<const domain::DeviceSnapshot>`
  bất biến của từng thiết bị từ `latest` (trả `nullptr` nếu bus đang
  quarantine). Không mở transport riêng.
- **Tách nguồn dữ liệu (provenance):**
  - Công suất AC `ac.active_power.total` (đơn vị `W`, quy ước dương là phát,
    hỗ trợ `power_inverted`) và timestamp mẫu lấy từ `DeviceSnapshot` của
    Runtime.
  - Metadata nhóm (`device_id`, `group_id`, `installed_dc_kwp`) do cấu hình
    khởi chạy LAB cung cấp (tối đa `max_pv_analytics_devices = 60`, không suy
    `kWp` từ model hay cực đại đo được).
  - Trạng thái suppression (`unknown`, `normal`, `curtailed`, `maintenance`)
    cùng `DeviceSnapshotBinding`, `observed_at`, `expires_at` do fixture LAB
    cấp độc lập.

## 2 Hợp đồng đánh giá và xử lý lỗi

Public header: [pv_deviation.hpp](../../libs/analytics/include/sbk_edge/analytics/pv_deviation.hpp).

- **Hàm chính:** `evaluate_pv_deviation(scope, now, policy, inputs)` và hàm
  đối chiếu kênh MPPT tổng hợp `evaluate_mppt_deviation(...)` trên canonical
  `dc.mppt.power` (instance `1..64`).
- **Kiểm tra mức report (`PvAnalyticsError`):**
  - `invalid_scope` (thiếu `runtime_epoch` hợp lệ hoặc `config_revision == 0`)
  - `invalid_policy` (`max_age <= 0`, `max_sample_skew` ngoài `[0, max_age]`,
    `min_peers == 0`, `min_reference_ratio_kw_per_kwp <= 0`,
    `relative_deviation_threshold` ngoài `(0, 1)`)
  - `too_many_devices` (`> 60` inverter hoặc `> 64` kênh MPPT)
  - `duplicate_device` (trùng `device_id` khác 0)
- **Trạng thái từng inverter (`PvDeviationStatus`):** `unavailable`, `excluded`,
  `within_threshold`, `deviation`.
- **Chặn kết luận an toàn (fail-closed) và cô lập lỗi:**
  - Thiếu/hỏng metadata (`invalid_metadata`), thiếu snapshot (`missing_snapshot`),
    lệch `runtime_epoch`/`config_revision`/`binding` (`binding_mismatch`), thiếu
    điểm đo công suất đơn vị `W` (`missing_power_point`), mẫu hết tuổi
    (`stale_sample`), sentinel/không phải `good`/NaN/Inf/âm (`invalid_power_sample`)
    đều trả `unavailable` cho đúng inverter đó mà không làm nhiễm kết quả của
    các peer hợp lệ.
  - Giá trị `0 W` với `PointQuality::good` được giữ nguyên `0,0 kW`.
  - Thiếu bằng chứng suppression, trạng thái `unknown`, sai binding, hết hạn
    (`now > expires_at` hoặc `sample_at > expires_at`) hoặc mẫu trước
    `observed_at` quá `max_age` → `unavailable` (`suppression_unavailable`).
  - `curtailed` và `maintenance` → `excluded` và loại khỏi cả đối tượng chấm
    lẫn tập peer tham chiếu.
  - So sánh peer cùng `group_id` có `|t_peer - t_subject| <= max_sample_skew`:
    nếu ít hơn `min_peers` (mặc định 3) thì trả `unavailable` (`sample_skew`
    nếu đủ peer cùng nhóm nhưng lệch thời gian, ngược lại `insufficient_peers`).
  - Tính `reference = median(kW/kWp của các peer hợp lệ)`. Nếu
    `reference < min_reference_ratio_kw_per_kwp` (mặc định `0,20`) →
    `unavailable` (`low_irradiance_reference`).
  - Tính `relative_deviation = (ratio - reference) / reference`. Nếu
    `|relative_deviation| > relative_deviation_threshold + 1e-12` (mặc định
    `0,20`, giữ đúng biên `20%` là `within_threshold`) → `deviation`
    (`below_peer_median` hoặc `above_peer_median`), ngược lại
    `within_threshold`.

## 3 Hook LAB trong `sbk-edge-ipc-lab` và tính tương thích

- Chỉ bật trong bản build `development` khi có `SBK_EDGE_RUNTIME_POLLING_LAB=1`
  (`sbk-edge-ipc-lab` link thêm `sbk::edge::analytics`). `sbk-edge-runtime-production`,
  schema `hardware.json`/`site`/`polling v1/v2`, IPC công khai, EVN register/IOA
  và `dependencies.lock.json` giữ nguyên contract.
- Trong chế độ `serve-256mib-polling`, các lệnh opt-in mới là:
  - `pv-analytics-load <json_path>`
  - `pv-suppression <json>`
  - `pv-analytics-eval`
  Khi không gọi các lệnh này, hành vi của `sbk-edge-ipc-lab` và
  `runtime-device-polling-process` giữ nguyên.
- `tests/qemu/dv01-rtu-lab.cpp` (`serve-fleet`) bổ sung lệnh opt-in theo Unit ID
  (`unit-power`, `unit-invalid`, `unit-exception`) và giữ nguyên các lệnh cũ.

## 4 Cách build và kiểm thử

Trên Linux / Ubuntu Noble (hoặc qua `bwrap` trên Ubuntu VMware):

```bash
cmake --build build/linux-debug --target sbk-edge-pv-deviation-tests sbk-edge-ipc-lab sbk-edge-dv01-rtu-lab sbk-edge-dv02-tcp-lab sbk-edge-connector
ctest --test-dir build/linux-debug -N -L mx06
ctest --test-dir build/linux-debug -L mx06 --output-on-failure
ctest --test-dir build/linux-debug -R '^runtime-device-polling-process$' --output-on-failure
```

Bằng chứng CP0–CP2 trên Ubuntu VMware (Debug 8/8 `mx06`, 1/1 hồi quy
`runtime-device-polling-process`, ASan/UBSan 7/7, Release smoke 7/7) lưu tại
[report.md](../../build/evidence/mx06-pv-live-vmware/report.md).

## 5 Phần chưa kiểm chứng / ngoài phạm vi

- Chưa có đọc thanh ghi MPPT thực từ inverter, lưu bền kết quả vào DB, bằng
  chứng curtailment production từ bộ điều khiển, ARM64 QEMU hoặc thử trên board
  Horus thật.
