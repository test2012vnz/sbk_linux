# MX04 · Thiết kế điều khiển Q/PF tại PCC và phối hợp P/Q (GAP04 / MKT-T04)

Ngày chốt spike: 25/12/2026. Tài liệu này chốt hợp đồng dấu/đơn vị, bảng ánh
xạ thiết bị/meter tham chiếu, đường đặc tính capability $P/Q/S$, cơ chế ramp và
fail-safe, kế hoạch HIL và bảng ước lượng triển khai P1 cho `MX04` (GAP04),
kèm PoC thuần C++20 trong `libs/control/`.

## 1 Quy ước đơn vị và dấu (Sign & Unit Contract)

Public header: [reactive_pq.hpp](../../libs/control/include/sbk_edge/control/reactive_pq.hpp).

| Đại lượng | Điểm canonical (`point_catalog.def`) | Đơn vị | Quy ước dấu bắt buộc |
| --- | --- | --- | --- |
| Công suất tác dụng PCC (`P_pcc`) | `ac.active_power.total` (`0x000d`) | `W` | `+W`: nhập từ lưới; `-W`: phát ngược lên lưới (nhất quán với `CT01`/`SitePower`) |
| Công suất phản kháng PCC (`Q_pcc`) | `ac.reactive_power.total` (`0x0011`) | `var` | `+var`: nhập Q cảm tính (lagging) từ lưới; `-var`: phát Q dung tính (leading) lên lưới |
| Công suất tác dụng Inverter/PCS (`P_inv`) | `ac.active_power.total` / `battery.active_power` | `W` | `+W`: phát/xả lên bus AC; `-W`: sạc/tiêu thụ |
| Công suất phản kháng Inverter/PCS (`Q_inv`) | `ac.reactive_power.total` (`0x0011`) | `var` | `+var`: phát Q cảm tính vào bus AC (giảm `Q_pcc` nhập lưới); `-var`: hấp thụ Q (tăng `Q_pcc`) |
| Công suất biểu kiến định mức (`S_max`) | Capability thiết bị | `VA` | Dương hữu hạn (`> 0`) |
| Hệ số công suất (`PF`) | `ac.power_factor.total` (`0x0017`) | `ratio` | Độ lớn $pf \in (0, 1]$, đi kèm cờ hướng `target_pf_inductive` (lagging/leading) |

Cân bằng vật lý tại PCC:
$$Q_{\text{pcc}} = Q_{\text{load}} - Q_{\text{fleet}} \implies Q_{\text{desired,fleet}} = Q_{\text{current,fleet}} + (Q_{\text{pcc}} - Q_{\text{target,pcc}})$$

Mọi khác biệt cực tính của đồng hồ hoặc inverter hãng ngoài được chuẩn hóa tại
lớp adapter thông qua `PowerPolarity` (`as_reported` / `inverted`) trước khi
đưa vào lõi tính toán.

## 2 Bảng ánh xạ thiết bị / meter tham chiếu và khoảng trống profile

| Thiết bị | Profile hiện có | Trạng thái map P/Q/PF hiện tại | Việc cần bổ sung trước HIL |
| --- | --- | --- | --- |
| **Schneider PM5300** (PCC meter) | `configs/device-profiles/schneider-pm5300-v1.json` | Đã đọc `ac.active_power.total`, `energy.active.*`, `ac.voltage.l1_n`, `ac.frequency`. **Chưa map** `ac.reactive_power.total`, `ac.apparent_power.total`, `ac.power_factor.total`. | Thêm thanh ghi đọc Q tổng, S tổng, PF tổng vào profile v2 có golden vector; xác minh quy ước dấu 4 góc phần tư IEEE/IEC của PM5300 trên meter thật. |
| **Sungrow SG33CX** (PV inverter) | `configs/device-profiles/sungrow-sg33cx-v1.json` | Đã đọc `ac.active_power.total`, `energy.generated.*`. **Chưa map** Q đọc, chế độ điều khiển Q/PF và thanh ghi ghi setpoint Q/PF. | Khai báo profile đọc Q và adapter ghi có validation/readback cho Q mode (`Fixed Q` / `PF` / `Off`), bước nhảy, thời gian đáp ứng và timeout an toàn theo tài liệu Sungrow. |
| **EH12 PCS/BESS** | `configs/device-profiles/eh12-emu-v1.json` | Đã đọc SOC/SOH/limits/active power. **Chưa map** Q đọc/ghi và giới hạn $S_{\max}$ theo trạng thái BMS/nhiệt độ. | Bổ sung map đọc/ghi Q, xác minh capability 4 góc phần tư khi sạc/xả và thứ tự ưu tiên với `CT04` `BessDispatch`. |

Spike này **không** thêm thanh ghi đọc/ghi suy đoán vào các profile hiện hành;
mọi thanh ghi mới đều phải có tài liệu hãng, golden vector và kiểm chứng bench
theo mục 7 `AGENTS.md`.

## 3 Phối hợp P/Q, đường đặc tính capability và giới hạn ramp

1. **Chế độ mục tiêu (`ReactiveControlMode`):**
   - `fixed_q_var`: đặt thẳng tổng Q phát cho cụm thiết bị.
   - `pcc_q_target_var`: điều chỉnh tổng Q cụm để giữ `Q_pcc` quanh `target_q_var`
     trong vùng `deadband_var`.
   - `pcc_pf_target`: quy đổi sang $Q_{\text{target,pcc}} = \pm |P_{\text{pcc}}| \cdot \frac{\sqrt{1 - pf^2}}{pf}$,
     kèm cổng bảo vệ `|P_pcc| < min_pcc_active_power_for_pf_w` (`low_active_power_for_pf`)
     để tránh dao động mạnh khi tải gần 0.
2. **Đường tròn biểu kiến $P^2 + Q^2 \le S_{\max}^2$ (`compute_device_pq_envelope`):**
   - **`p_priority` (ưu tiên P — mặc định cho phát tối đa PV/anti-export):** giữ
     `p_ceiling_w = p_max_w`, kẹp Q khả dụng trong
     $\min(q_{\max}, \sqrt{\max(0, S_{\max}^2 - P^2)}, q_{\text{pf\_cone}})$.
   - **`q_priority` (ưu tiên Q — hỗ trợ điện áp/lưới theo grid code):** cấp Q
     trong dải `[q_min_var, q_max_var]`, đồng thời tính ngược trần công suất
     tác dụng `resulting_p_ceiling_w = min(p_max_w, sqrt(max(0, S_max^2 - Q^2)))`
     để phối hợp cắt giảm P an toàn cùng `AntiExportShadow`/`SolarCeilingShadow`.
3. **Phân bổ đa thiết bị & bão hòa:** chia tỷ lệ theo headroom Q khả dụng của
   từng thiết bị, lượng tử hóa theo `q_step_var`, phân bổ bước dư xác định theo
   thứ tự tăng dần `device_id`; nếu tổng cầu vượt năng lực cụm thì đánh dấu
   `saturated = true`, `applied_saturated` và ghi rõ `unallocated_q_var`.
4. **Ramp-rate và cổng `readback` vs `effect` (`MKT-T04`):**
   - Tốc độ thay đổi Q bị chặn đồng thời bởi `max_q_step_var` và
     `max_q_ramp_var_per_second * dt_monotonic` (chặn khoảng `dt <= 60 s`).
   - Mỗi lệnh phát mới gắn `command_ticket`. `resolve_command` với `accepted`
     hoặc `readback_only` chỉ cập nhật chẩn đoán và **không mở khóa** bước kế
     tiếp; chỉ `effect_observed` hoặc `definitively_not_applied` mới giải phóng
     cổng và yêu cầu mẫu PCC mới hoàn toàn sau `evidence_at`.
5. **Fail-safe khi mất dữ liệu / mất quyền:**
   - Mất PCC, PCC stale, skew vượt `max_sample_skew`, mất owner hoặc đổi
     `SiteControlAuthority` đều chuyển sang `fallback_active = true` theo chính
     sách `fallback_zero_var` hoặc `hold_last_target`, đặt lại `armed_ = false`
     và ghim `pcc_through_ = window.now` để buộc mẫu sau phục hồi phải mới hơn
     thời điểm phục hồi. Không bao giờ biến dữ liệu stale/lỗi thành `0 var` GOOD.

## 4 Kế hoạch kiểm thử HIL (cho giai đoạn triển khai P1)

| Giai đoạn HIL | Kịch bản bắt buộc (`MKT-T04`) | Tiêu chí đạt |
| --- | --- | --- |
| HIL-1 · Đọc & xác minh dấu | Đo 4 góc phần tư trên PM5300 + 1 inverter/PCS ở chế độ giám sát (không ghi) | Đúng đơn vị `var`/`VA`/`PF`, đúng dấu khi tải cảm/dung và khi inverter phát/hấp thụ |
| HIL-2 · Ghi `Fixed Q` & readback/effect | Ghi bước nhỏ (±5%..±20% $S_{\max}$), đo riêng thời gian ACK, readback thanh ghi và thời gian Q đo được tại PCC chạm mục tiêu | Không báo thành công ở bước readback; đo được settle time thực tế và giới hạn ramp |
| HIL-3 · Bão hòa P/Q/S | Tăng tải P gần $S_{\max}$ ở cả `p_priority` và `q_priority` | $P^2+Q^2 \le S_{\max}^2$ luôn giữ; ở `q_priority`, `p_ceiling_w` cắt P đúng mức |
| HIL-4 · Mất đầu vào & fail-safe | Ngắt dây RS485 PCC, dừng owner, đổi authority, timeout thiết bị | Chuyển đúng `fallback_zero_var` hoặc `hold_last_target`, không replay lệnh cũ sau reconnect/reboot |

## 5 Ước lượng triển khai GAP04 P1

| Hạng mục triển khai P1 | Phạm vi | Ước lượng |
| --- | --- | --- |
| Mở rộng profile đọc Q/PF (PM5300/SG33CX/EH12) + golden | Thêm block/point đọc Q/S/PF và bộ test golden 4 góc phần tư | 2 ngày công |
| Adapter ghi Q/PF + readback/effect trace trong Runtime | Tích hợp `CommandArbiter`, `ReactivePqShadow` và phối hợp trần `p_ceiling_w` với `AntiExport`/`SolarCeiling` | 3–4 ngày công |
| Cấu hình site/API/UI (tắt mặc định, opt-in theo công trình) | Schema policy Q/PF, trạng thái bão hòa/fallback và audit | 2–3 ngày công |
| Bench & HIL 4 giai đoạn trên thiết bị thật | Thực thi HIL-1..HIL-4 và chốt biên bản đúng model/firmware | 3–4 ngày công |
| **Tổng ước lượng GAP04 P1** | | **10–13 ngày công** |

## 6 Bằng chứng kiểm chứng PoC

Xem chi tiết kết quả Debug, ASan/UBSan và Release trên Ubuntu VMware tại
[report.md](../../build/evidence/mx04-reactive-pq-vmware/report.md).
Spike chỉ chứng minh lõi toán học/trạng thái PoC trong `libs/control/`; chưa
thực hiện ghi thanh ghi Q/PF hoặc HIL trên thiết bị thật.
