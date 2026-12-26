# NB02 · Outbox bền vững, retry/backoff, ACK/duplicate/quota/reboot và cách ly control command

Tài liệu kỹ thuật cho phần **phần mềm** của `NB02` (`8 SP`, Story back-end) trong `apps/connector/`. Đã xác minh 4 biến thể trên Ubuntu VMware ngày 26/12/2026. **Đối chiếu payload với backend SolarBK production thuộc `NB01`; rút/cắm SD vật lý, mount ext4 thật và power-cut trên Horus thuộc HIL/`RL03`**, nên roadmap không gạch ngang `NB02`.

## 1. API mới (tương thích ngược)

`put`, `peek`, `ack(stream, seq)`, `ack(stream, msg)`, schema `delivery.db` v1 (`user_version=1`, bảng `streams`/`messages`) và `mqtt_delivery.cpp`/`storage_cp2.cpp` không đổi. `OutboxResult::control_forbidden` đặt cuối enum; `mqtt_delivery.cpp` đã có nhánh `default`.

| API | Tệp | Hành vi |
| --- | --- | --- |
| `put_record(stream, kind, capture, bytes)` | `telemetry_outbox.{hpp,cpp}` | `control_command`: trả `control_forbidden` ngay, **không mở SQLite** (kể cả stream sai tên), tăng `control_rejected` cho stream hợp lệ. `telemetry`: ủy quyền `put`. |
| `stream_stats(stream)` | `telemetry_outbox.{hpp,cpp}` | `OutboxStreamStats`: `pending_records/bytes`, `acknowledged_sequence`, `last_capture`, `next_sequence` từ SQLite; `duplicate_replays`, `dropped_full`, `control_rejected` là bộ đếm trong bộ nhớ theo stream. Stream hợp lệ chưa có dữ liệu trả `ok`, `next_sequence = 1`. Media vắng trả `unavailable` kèm bộ đếm hiện có. |
| `OutboxTransport`, `PublishAttemptResult` | `outbox_retry_dispatcher.hpp` | Interface publish độc lập `libmosquitto`. `accepted` + `packet_id` chỉ nghĩa là đã đưa lên đường truyền, không phải PUBACK. |
| `OutboxRetryDispatcher` | `outbox_retry_dispatcher.{hpp,cpp}` | `step`, `on_puback`, `on_disconnect[_all]`, `metrics`; gắn vào `sbk_edge_delivery_outbox`. |
| `RetryPolicy`, `DeliveryMetrics`, `DispatchAction`, `to_string` | cùng tệp | Constructor ném `std::invalid_argument("retry_policy")` khi tham số sai. |

## 2. Hành vi dispatcher

- **1 in-flight mỗi stream.** PUBACK luôn khớp đầu hàng đợi của stream đó. `step` khi đang chờ trả `waiting_ack` và không publish thêm.
- **PUBACK sai `packet_id`, thừa, trễ hoặc cho stream chưa gửi** trả `false`, tăng `ack_mismatches` (với stream đã biết) và không gọi `outbox.ack`. Chỉ `outbox.ack == ok` mới tăng `acked`, đặt `consecutive_failures = 0`, `next_attempt_at_ms = now` và xóa in-flight.
- **`outbox.ack` lỗi** (media đổi/vắng): tăng `ack_failures`, hủy in-flight, backoff; bản ghi vẫn nằm trong outbox và sẽ được gửi lại. `OutboxMessage.mount_id` làm `ack` từ media khác trả `conflict`, nên PUBACK của gói thuộc thẻ A không xóa bản ghi trùng `sequence` ở thẻ B.
- **Backoff** `min(initial × 2^(k-1), max)` tính bằng phép nhân đôi có kẹp, không tràn; `next_attempt_at_ms` bão hòa ở `INT64_MAX`. Dùng monotonic ms do caller truyền, không đọc wall clock.
- **ACK timeout:** `now - sent_at >= ack_timeout_ms` → `ack_timed_out`, hủy in-flight, tăng `ack_timeouts` và `consecutive_failures`, backoff, gửi lại đúng bản ghi chưa ACK.
- **Offline:** có in-flight thì hủy claim và đặt backoff `initial` (không tăng `consecutive_failures`, để reconnect không phải chờ trần 60 s); không in-flight thì `offline_paused`. `on_disconnect` hủy in-flight và cho gửi ngay khi reconnect.
- **Giới hạn replay:** tối đa `max_replay_per_window` gói mỗi cửa sổ `replay_window_ms` và **mỗi stream**; vượt thì `rate_limited` (đếm trong `metrics`) cho tới cửa sổ kế.
- **Thread-safety:** mutex nội bộ bảo vệ trạng thái; `metrics()` đọc được từ luồng giám sát. `TelemetryOutbox` và SQLite vẫn chỉ do một owner dùng; bộ đếm của `stream_stats` thuộc owner đó.
- **Giới hạn tiến trình:** ba bộ đếm của `stream_stats` và `metrics` mất khi khởi động lại; dữ liệu và ACK bền nằm trong SQLite. Số stream theo dõi tối đa 256 mỗi đối tượng.

## 3. Bảng đối chiếu tiêu chí

| Tiêu chí | Ca (`ctest -L nb02`, tiền tố `nb02-outbox-`) |
| --- | --- |
| ACK đúng thứ tự, không xóa nhầm (§8.2) | `ack_ordering_and_mismatch`: PUBACK sai/0/cũ/của stream khác/lặp/trễ không xóa gì; `ack` ngoài thứ tự, capture sai, mount sai bị `conflict`; hai stream tiến độc lập. |
| Duplicate, capture đơn điệu | `duplicate_policy_and_capture_monotonic`: cùng `(stream, capture)` + payload → `ok` và `duplicate_replays`, không bản ghi thứ hai; khác payload, capture lùi/0, payload rỗng/quá 64 KiB, tên stream sai → `conflict`; mất ACK và khởi động lại gửi lại đúng `sequence/capture/payload`. |
| Quota, thống kê drop | `quota_full_drop_stats_and_recovery`: chạm trần `stream_records`, `stream_bytes`, `pages` → `full`, `dropped_full` đúng, bản ghi pending nguyên vẹn đọc lại được, quota theo stream, giải phóng bằng ACK rồi `put` lại. |
| Retry/backoff, ACK timeout, rate limit | `retry_exponential_backoff_and_rate_limit`: 1 s → 2 s → 4 s → 8 s (trần), không tràn với tham số cực lớn, thành công reset về 0, timeout gửi lại đúng gói, burst bị chặn và mở lại ở cửa sổ sau, policy sai ném `invalid_argument`. |
| Offline/reconnect/reboot | `offline_reconnect_and_reboot_persistence`: 20 gói tích lũy khi offline, đóng sạch và mở lại, gửi bù đúng thứ tự `sequence/capture/payload`; rớt kết nối khi có in-flight; tiến trình con `_exit` giữ WAL trên đĩa (12 gói) và ca ACK 3 gói rồi mất trước ACK thứ 4 → tiếp tục đúng từ gói 4. |
| Cách ly control command (`AGENTS.md` §7) | `control_command_isolation`: `control_forbidden`, `control_rejected` đúng theo stream, không tạo `delivery.db`, xen kẽ với telemetry không lọt vào replay sau reconnect/reboot. |
| Đổi mount, đồng thời | `mount_change_and_concurrent_metrics_tsan`: thẻ B (mount ID mới) không bị xóa bởi PUBACK của gói thẻ A, media vắng báo `unavailable` ở mọi API, thẻ A quay lại còn nguyên; owner chạy `step/on_puback/put_record` cùng luồng giám sát đọc `metrics` liên tục (0 race dưới TSan). |

## 4. Test double của cổng mount

`TelemetryOutbox` khởi tạo `MountedStore`, vốn yêu cầu ext4 trên block device đã mount đúng (cần đặc quyền, đã kiểm trong fixture QEMU/HIL). Target `sbk-edge-nb02-outbox-tests` biên dịch **chính các nguồn production** `telemetry_outbox.cpp` và `outbox_retry_dispatcher.cpp` và chỉ thay `MountedStore` bằng `nb02_fake_storage_volume.cpp` ở bước link (điều khiển: media vắng, mount ID mới, thư mục khác). Ca này vì thế không chứng minh kiểm tra ext4/mode 0700/block device thật; phần đó vẫn thuộc fixture QEMU (`storage-feed` mount) và HIL.

## 5. Build và chạy

```bash
cmake -S tests/storage_cp2 -B build/storage_cp2 -G Ninja -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/storage_cp2
ctest --test-dir build/storage_cp2 -L nb02 --output-on-failure
ctest --test-dir build/storage_cp2 -R '^storage-feed$'
ctest --test-dir build/storage_cp2 -L op01
```

TSan: bọc `setarch x86_64 -R` trên kernel 6.8. `tests/storage_cp2` là project CMake độc lập, không thuộc cây chính. `mqtt_delivery.cpp` cần `SBK_EDGE_ENABLE_MQTT_DELIVERY=ON` và archive mosquitto; archive này không có trong cache offline của VMware nên chưa build/link được ở đó. Thay vào đó đã biên dịch `-fsyntax-only` với `-Werror` đầy đủ cờ trên VM (đạt) để chứng minh tệp vẫn hợp lệ với header `telemetry_outbox.hpp` mới.

## 6. Ngoài phạm vi

- Đối chiếu contract payload/topic với backend SolarBK production: `NB01`.
- Mount ext4 thật, rút/cắm SD vật lý và power-cut trên Horus: HIL/`RL03`.
- `MqttDelivery` vẫn dùng `put`/`peek`/`ack` trực tiếp, chưa chuyển sang `OutboxRetryDispatcher`. Dispatcher chưa nối với `libmosquitto` (cần adapter `OutboxTransport` và gọi `on_puback` từ callback PUBACK).
- Bộ đếm `stream_stats` chưa được xuất ra Web/MQTT.
