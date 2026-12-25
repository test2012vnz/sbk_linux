# MX09 · Thiết kế Demand Window và Energy Ledger (GAP11 / MKT-T10)

Ngày chốt spike: 25/12/2026. Tài liệu này chốt hợp đồng dữ liệu, quy tắc
timestamp/quality/gap/reset/rollover, đối chiếu meter và ước lượng triển khai
P1 cho `MX09` (GAP11), kèm PoC thuần C++20 đã kiểm chứng trong
`libs/analytics/`.

## 1 Phạm vi và nguồn dữ liệu

- **Công suất (demand window):** sử dụng `ac.active_power.total` (đơn vị `W`)
  từ `DeviceSnapshot` bất biến.
- **Điện năng tích lũy (energy ledger):** sử dụng các bộ đếm `Wh` từ
  `point_catalog.def` (`energy.active.imported`, `energy.active.exported`,
  `energy.generated.daily`, `energy.generated.total` từ các profile như
  `schneider.pm5300` và `sungrow.string-inverter` SG33CX).
- **Thời gian UTC tin cậy:** lấy qua hợp đồng `sbk::edge::time::Snapshot`
  (`utc_min_ms = 946684800000`..`utc_max_ms = 4102444800000`, `clock_generation`,
  `valid`), còn khoảng thời gian liên tục giữa hai mẫu trong cùng phiên chạy
  đối chiếu bằng đồng hồ `monotonic` để phát hiện bước nhảy giờ.
- **Ranh giới spike:** PoC thuần C++20 trong [demand_ledger.hpp](../../libs/analytics/include/sbk_edge/analytics/demand_ledger.hpp)
  không ghi SQLite, không sửa IPC wire hoặc `OP01` schema hiện có.

## 2 Quy tắc Demand Window

- **Cửa sổ UTC cố định:** độ dài `window_duration_ms` chia hết `3.600.000 ms`
  (mặc định 15 phút = `900.000 ms`; hỗ trợ 5/10/15/30/60 phút), căn biên
  `[start_utc_ms, start_utc_ms + window_duration_ms)`.
- **Tích phân hình thang (trapezoidal) và cắt biên cửa sổ:**
  - Chỉ tích phân cặp mẫu liên tiếp `(prev, curr)` khi cả hai cùng `device_id`,
    `config_revision`, `identity_generation`, cùng `runtime_epoch`, cùng
    `clock_generation`, `PointQuality::good` với giá trị hữu hạn,
    `0 < dt_mono <= max_sample_gap_ms`, `0 < dt_utc <= max_sample_gap_ms` và
    `|dt_utc - dt_mono| <= max_clock_drift_ms` (mặc định `2.000 ms`).
  - Khoảng hợp lệ bắc qua biên cửa sổ UTC được nội suy tuyến tính tại mốc biên
    để tách chính xác phần năng lượng (`Wh`) và thời lượng (`covered_ms`) cho
    từng cửa sổ.
  - Hỗ trợ chế độ `import_only_demand` (kẹp công suất phát ngược âm về `0 W`
    cho demand nhập lưới trong khi vẫn giữ riêng `net_average_power_kw` có dấu).
- **Chặn dữ liệu giả (fail-closed) cho `MKT-T10`:**
  - **Không điền `0 W` cho đoạn thiếu mẫu, reboot hoặc clock jump.**
  - Đổi `runtime_epoch` đánh dấu `has_reboot` + `has_gap` cho hai cửa sổ liên
    quan và ngắt tích phân qua ranh giới reboot.
  - Đổi `clock_generation`, lùi giờ UTC hoặc lệch `|dt_utc - dt_mono|` vượt
    `max_clock_drift_ms` đánh dấu `has_clock_jump` + `has_gap` và ngắt tích phân.
  - Mẫu thiếu `utc_trusted`, lệch binding hoặc `quality != good` bị loại và
    đánh dấu anomaly tương ứng.
  - Nếu `covered_ms == 0` → `WindowQuality::invalid`, `integrated_energy_wh` và
    `average_demand_kw` là `nullopt` (không bao giờ trả `0.0`).
  - `WindowQuality::complete` chỉ cấp khi không có anomaly và
    `coverage_ratio >= min_coverage_ratio` (mặc định `0,80`); các trường hợp
    còn lại có `covered_ms > 0` là `WindowQuality::partial`.

## 3 Quy tắc Energy Ledger (counter rollover & reset)

- **Ưu tiên counter delta của meter** khi có thanh ghi `Wh` tích lũy, vì bộ đếm
  vật lý vẫn cộng dồn điện năng kể cả khi polling gián đoạn ngắn.
- **Phân loại 4 sự kiện trên cặp mẫu hợp lệ `(prev, curr)`:**
  1. `normal`: `curr >= prev` và `curr - prev <= max_plausible_step_wh` → cộng
     delta phân bổ theo tỷ lệ thời gian cho các cửa sổ UTC nằm trong `[t0, t1]`.
     Nếu `dt_utc > max_sample_gap_ms`, vẫn ghi nhận delta vật lý nhưng đánh dấu
     `has_gap` (`WindowQuality::partial`).
  2. `rollover`: có cấu hình `rollover_modulus_wh`, `curr < prev`, `prev` nằm
     trong biên `rollover_near_modulus_margin_wh` trước modulus, và
     `(modulus - prev) + curr <= max_plausible_step_wh` → tính đúng delta vòng.
  3. `counter_reset`: `curr < prev` không phải rollover; nếu cùng epoch, không
     gap lớn, `allow_reset_post_delta = true` và `curr <= max_plausible_step_wh`
     (ví dụ reset cuối ngày của inverter) → ghi nhận `counter_reset_events`,
     tính phần sau reset `curr` và hạ chất lượng cửa sổ xuống `partial`.
  4. `discontinuity`: bước tăng vượt `max_plausible_step_wh`, nhảy đồng hồ UTC
     hoặc sụt counter bất thường sau gap/reboot → từ chối cộng delta, tăng
     `discontinuity_events` (nếu không còn bước hợp lệ → `WindowQuality::invalid`).

## 4 Đối chiếu meter (`reconcile_energy_with_power`)

- So sánh `delta_energy_wh` (từ counter meter) với `integrated_energy_wh` (từ
  tích phân công suất) trên cùng cửa sổ `[start_utc_ms, end_utc_ms)` khi cả hai
  không `invalid`.
- Sai lệch cho phép `max(min_absolute_tolerance_wh, scale * max_relative_error)`
  (mặc định `5 Wh` hoặc `2%`).
- Golden test `ReconcilesPm5300MeterCounterAgainstPowerIntegration` đã kiểm
  chứng trên mẫu PM5300 15 phút (`18 kW` → `4.500 Wh`): lệch `+0,5%` đạt đối
  chiếu (`reconciled = true`), lệch `+10%` bị phát hiện (`reconciled = false`).

## 5 Đề xuất triển khai và ước lượng cho P1 (GAP11)

| Hạng mục triển khai P1 | Phạm vi dự kiến | Ước lượng |
| --- | --- | --- |
| Lưu bền bảng `demand_windows` & `energy_ledger` (SQLite `OP01` / Manager) | Thêm bảng v2 hoặc tách kho ledger, retention theo quota, đóng cửa sổ bền qua restart | 2–3 ngày công |
| Kết nối luồng `Runtime → Manager` với `TimeService` | Gắn `TrustedUtcStamp` thật từ `TimeService` và chốt cửa sổ theo lịch UTC | 2 ngày công |
| API đọc & xuất báo cáo (`GET /api/v1/analytics/demand`, `energy-ledger`) | Phân trang, lọc theo thiết bị/khoảng ngày, hiển thị rõ `complete`/`partial`/`invalid` và lý do | 2 ngày công |
| Kiểm thử tích hợp & đối chiếu HIL trên meter thật (PM5300/SG33CX) | So sánh 24h liên tục với thanh ghi meter thật, thử mất nguồn và nhảy NTP | 2–3 ngày công |
| **Tổng ước lượng GAP11 P1** | | **8–10 ngày công** |

## 6 Kiểm thử đã chạy

PoC và 6 nhóm test `MKT-T10` ([demand_ledger_test.cpp](../../tests/unit/analytics/demand_ledger_test.cpp))
cùng hồi quy 7 ca `MX06` đã chạy trên Ubuntu VMware (Ubuntu Noble `bwrap`,
GCC 13.3):
- Debug: **13/13 đạt** (`mx09` 6/6, `mx06` 7/7)
- ASan/UBSan: **13/13 đạt** (`mx09` 6/6, `mx06` 7/7)
- Release: **13/13 đạt** (`mx09` 6/6, `mx06` 7/7)

Xem chi tiết log, lệnh chạy và SHA-256 tại [report.md](../../build/evidence/mx09-demand-ledger-vmware/report.md).
Lưu bền DB, nối `TimeService` thật, API Web và HIL meter thật thuộc phần triển
khai P1 ở mục 5.
