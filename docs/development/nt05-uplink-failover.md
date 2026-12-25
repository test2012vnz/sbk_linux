# NT05 · Failover uplink và trạng thái mạng

Tài liệu kỹ thuật cho hạng mục **`NT05`** (`5 SP` · Story back-end trong `apps/net-agent`), triển khai yêu cầu mục 4.4 và mục 11 của kế hoạch phát triển và đã xác minh 4 biến thể trên Ubuntu VMware.

## 1. Thành phần và tệp nguồn

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| Failover state machine | `apps/net-agent/include/sbk_edge/net_agent/uplink_failover.hpp`, `apps/net-agent/uplink_failover.cpp` | Phân loại 5 lớp health check, hysteresis lỗi/phục hồi, cooldown chống flap, chọn uplink theo ưu tiên cấu hình và đo 4 giai đoạn chuyển mạch theo đồng hồ monotonic. |
| Switch coordinator & JSON status | `apps/net-agent/include/sbk_edge/net_agent/uplink_switch_coordinator.hpp`, `apps/net-agent/uplink_switch_coordinator.cpp` | Bảo vệ đồng bộ đa luồng, cưỡng bức thứ tự an toàn khi chuyển uplink (`close_guard → invalidate_tcp → apply_route → notify_vpn`), bảo toàn LAN/polling và xuất JSON trạng thái mạng không chứa secret. |
| Bộ test đơn vị & concurrency | `tests/unit/net_agent/uplink_failover_test.cpp` | Target CTest `sbk-edge-uplink-failover-tests` (label `nt05;net_agent;concurrency`). |

## 2. Phân loại health check 5 lớp & hysteresis

Mỗi mẫu `UplinkHealthSample` gắn với `uplink_id` logic ổn định và dấu thời gian monotonic (`sampled_at_ms`), đánh giá theo đúng thứ tự 5 lớp:
1. `link_down` (`!link_up`)
2. `no_ipv4` (`!ipv4_ready`)
3. `gateway_unreachable` (`!gateway_reachable`)
4. `dns_failed` (`!dns_ok`)
5. `service_unreachable` (`require_service_reachability && !service_reachable`)

Quy tắc hysteresis trên từng uplink:
- `healthy → degraded` ngay khi gặp lỗi; chỉ chuyển sang `unavailable` nếu lỗi kéo dài liên tục ≥ `fail_confirm_ms` (lỗi thoáng qua tự hồi `healthy`, không gây chuyển mạch giả).
- `unavailable → recovering` khi khỏe lại; chỉ đạt `healthy` nếu ổn định liên tục ≥ `recover_confirm_ms` (rớt giữa chừng rơi thẳng về `unavailable`, chống flap).
- **Chuyển khẩn cấp** (uplink đang dùng rơi sang `unavailable`): chuyển ngay sang uplink `healthy` ưu tiên cao nhất còn lại (bỏ qua `switch_cooldown_ms`), hoặc vào `local_only` nếu không còn uplink nào.
- **Preempt về đường ưu tiên cao hơn** (mặc định `ethernet_wan → wifi_sta → cellular`, đổi được qua `priority`): chỉ thực hiện khi `preempt_higher_priority == true`, uplink ưu tiên cao hơn đã đạt `healthy` và đã qua `switch_cooldown_ms` từ lần chuyển trước.

## 3. Trình tự an toàn khi chuyển uplink & bảo toàn LAN

`UplinkSwitchCoordinator::ingest_health` thực thi nghiêm ngặt theo 4 bước dưới mutex:
1. Tăng `uplink_epoch` đơn điệu và gọi `VpnUplinkNotifier::close_vpn_guard_for_switch(epoch)` **trước khi sửa route**. Nếu không xác nhận đóng được guard → fail-closed (không sửa route, chuyển `local_only`).
2. Gọi `AppUplinkNotifier::invalidate_transport_sessions(epoch)` để báo các phiên TCP northbound (MQTT/SCADA) tái lập sạch trên IP/uplink mới. **Không bao giờ chạm interface LAN hay phiên polling thiết bị.**
3. Gọi `UplinkRouteApplier::apply_uplink_route_and_dns(target, epoch)` (hoặc `withdraw_uplink_routes(epoch)` khi vào `local_only`). Nếu apply route lỗi → rút route WAN và giữ `local_only` dưới guard đóng.
4. Gọi `VpnUplinkNotifier::notify_uplink_changed(target, epoch)`.

Các callback `on_vpn_ready(epoch, now_ms)` và `on_app_recovered(epoch, now_ms)` chỉ được chấp nhận khi khớp `uplink_epoch` hiện hành (chặn proof cũ).

## 4. Đo 4 giai đoạn & JSON trạng thái

`FailoverStageTimings` đo bằng đồng hồ monotonic:
- `detect_ms`: từ lỗi đầu tiên đến khi vượt ngưỡng `fail_confirm_ms`.
- `uplink_switch_ms`: từ khi bắt đầu chuyển mạch tới khi hoàn tất route/DNS.
- `vpn_ready_ms`: từ khi uplink sẵn sàng tới khi VPN xác minh lại SA/XFRM (kèm cờ `vpn_within_target()` so với ngưỡng 60.000 ms).
- `app_recover_ms`: từ lúc bắt đầu chuyển mạch tới khi ứng dụng northbound kết nối lại.

`format_network_status_json(snapshot)` xuất bản chụp bất biến (có `revision`, `uplink_epoch`, `lan_preserved`, `lan_reset_count`, trạng thái 5 lớp từng uplink và 4 số đo giai đoạn) không chứa credential hay secret.

## 5. Build và kiểm thử

```bash
cmake --build build/linux-debug --target sbk-edge-uplink-failover-tests sbk-edge-net-agent-tests
ctest --test-dir build/linux-debug --output-on-failure -L nt05
```

Đã kiểm chứng trên Ubuntu VMware (25/12/2026): **Debug** (`6/6` `nt05` + `46/46` `net_agent`), **ASan/UBSan** (`6/6` + `46/46`), **TSan** (`6/6`, 0 race), **Release** (`6/6` + `46/46`). Chi tiết tại [bằng chứng chốt NT05](../../build/evidence/nt05-failover-vmware/report.md).
