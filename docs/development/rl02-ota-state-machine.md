# RL02 · Update-agent: OtaStateMachine và nghiệm thu test backend

Tài liệu kỹ thuật cho phần **phần mềm** của `RL02` (`8 SP`, Story back-end): máy trạng thái OTA đơn chủ sở hữu trong `libs/update/` (target `sbk::edge::update_state`). Đã xác minh 4 biến thể trên Ubuntu VMware. **Boot confirmation thật trên bootloader/RAUC của board Horus thuộc HIL** và chưa được chạy, nên roadmap không gạch ngang `RL02`.

## 1. Thành phần

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| `OtaStateMachine` | `libs/update/include/sbk_edge/update/state_machine.hpp`, `libs/update/src/state_machine.cpp` | Máy trạng thái job OTA, slot ownership, idempotency, persistence JSON + SHA-256. Không có I/O. |
| Khối nền có sẵn | `libs/update/` (`TrialHealthGate`, `TrialJournal`, `ConfirmationOwner`, `UpdateBackend`, `FileTrialBackend`) | Xác nhận/rollback boot trial ở tầng backend; không đổi. |
| Bộ nghiệm thu | `tests/unit/update/rl02_state_machine_test.cpp` | Target `sbk-edge-ota-rl02-tests`, nhãn `rl02`, `ota_trial`, `concurrency`. |

`state_machine.cpp` được thêm vào `sbk_edge_update_state`; các target OTA hiện có không đổi API. Lớp này chỉ ghi lại và kiểm tra thứ tự chuyển trạng thái; ghi slot, bootloader và xác nhận boot thật vẫn thuộc adapter phía dưới.

## 2. Bảng chuyển trạng thái (mục 13.5)

`JobStage`: `idle`, `offered`, `downloading`, `verified`, `preflight_passed`, `waiting_maintenance`, `deferred`, `installing`, `pending_reboot`, `boot_trial`, `confirmed`, `rollback`, `reported`, `cancelled`, `failed`. Terminal: `reported`, `cancelled`, `failed`.

| Từ | API | Đến | Ghi chú |
| --- | --- | --- | --- |
| `idle`/terminal | `offer_job` | `offered` | Kiểm toàn bộ trường; `target_slot = inactive_slot`. |
| `offered` | `begin_download` | `downloading` | |
| `downloading` | `update_download_progress` | `downloading` | Đơn điệu, không vượt `artifact_bytes`. |
| `downloading` | `complete_download_and_verify` | `verified` / `failed` | Sai chữ ký, hash hoặc kích thước: `failed` (`verification_failed`). |
| `downloading` | `fail_download` | `failed` | Dọn gói dở thuộc staging `RL06`. |
| `verified` | `record_preflight` | `preflight_passed` / `failed` | Đủ 6 cờ; cờ lỗi đầu tiên vào `error_code` (`preflight_*`). |
| `preflight_passed`, `deferred` | `request_maintenance` | `waiting_maintenance` | |
| `waiting_maintenance` | `record_maintenance_result` | `installing` (`granted`) / `deferred` | Từ `installing` trở đi không hủy được. |
| `installing` | `record_install_result` | `pending_reboot` / `failed` | Lỗi: giữ `active_slot == last_good_slot`. |
| `pending_reboot`, `boot_trial` | `enter_boot_trial` | `boot_trial` / `rollback` | Xem mục 3. |
| `boot_trial` | `evaluate_trial_health` | `boot_trial` / `confirmed` / `rollback` | Xem mục 3. |
| `confirmed`, `rollback` | `mark_reported` | `reported` | |
| `offered` … `deferred` | `cancel_job` | `cancelled` | Các stage còn lại: `cancel_forbidden_after_install_start`. |
| `idle`/terminal | `reset_to_idle` | `idle` | Giữ slot state và khóa idempotency gần nhất. |

Mọi chuyển sai thứ tự, sai `job_id` hoặc không có job bị từ chối với `accepted = false`, **không đổi trạng thái** và không tăng `revision`. Ca kiểm kiểm tra bằng cách so sánh `export_state_json()` trước và sau.

### Slot ownership

- Slot state hợp lệ: `active != inactive`, tên `[a-z0-9_-]{1,32}`, `last_good` là một trong hai slot, phiên bản `[A-Za-z0-9._+-]`.
- Ngoài `boot_trial`, luôn có `active_slot == last_good_slot`. Trong `boot_trial`, `active = target` và `inactive = last_good` (hoán đổi ngay khi vào trial).
- `confirmed` đặt `last_good_slot`, `last_good_version` và `current_version` theo job. `rollback` đưa `active` về `last_good` và trả slot đã thử về làm `inactive`. Mọi nhánh `failed` và `cancelled` không đụng slot.

## 3. Boot trial và health gate (mục 13.6)

`enter_boot_trial(job, booted_slot, booted_version)`, theo thứ tự:

1. Báo cáo boot sai định dạng: `invalid_boot_report` (từ chối).
2. `booted_slot == last_good_slot`: bootloader đã tự fallback, `rollback` (`bootloader_fallback_to_last_good`).
3. `booted_slot != target_slot`: `unexpected_boot_slot` (từ chối, không tính lần thử). Phiên bản lạ: `unexpected_boot_version`.
4. Tăng `boot_attempts_used`; vượt `max_boot_attempts` (mặc định 3, biên 1..5): `rollback` (`boot_attempts_exhausted`).

`evaluate_trial_health` chỉ hợp lệ ở `boot_trial`:

- `binding_matches_job == false`: từ chối (`trial_binding_mismatch`), không xác nhận nhầm job cũ.
- `required_capability_missing` hoặc `health_deadline_exceeded`: `rollback`. Quá deadline là rollback ngay cả khi các điều kiện khác vừa đạt (chọn nghiêm ngặt, khớp `TrialHealthGate`).
- Đủ 6 điều kiện local (`data_writable`, `hardware_resolved`, `config_schema_valid`, `services_ipc_ready`, `runtime_heartbeat_ok`, `required_bus_ok`) và `stable_window_elapsed`: `confirmed`.
- `field_devices_offline` và `wan_or_vpn_offline` chỉ được ghi nhận, **không** ảnh hưởng quyết định. Điều kiện local chưa đạt khi chưa quá deadline: giữ `boot_trial` (trả `accepted = true`, `reason = waiting_health`).

## 4. Idempotency và chủ sở hữu cài đặt duy nhất

- Web, MQTT và cloud tạo cùng một `OtaJobOffer`; nguồn chỉ được lưu để báo cáo.
- Cùng `idempotency_key` với cùng `job_id`, `release_id`, `artifact_sha256`, `artifact_bytes`: `idempotent_replay = true`, không đổi trạng thái. Khác payload: `idempotency_conflict`. Replay vẫn hoạt động khi job đã terminal và cả sau `reset_to_idle` hoặc sau export/restore, vì `last_completed` được lưu.
- Còn job chưa kết thúc và key khác: `busy_other_job_active`.
- Hợp lệ hóa offer: không nhận đường dẫn thiết bị, ký tự điều khiển, SHA-256 viết hoa hay sai độ dài, `artifact_bytes` bằng 0 hoặc quá `max_artifact_bytes`, `max_boot_attempts` ngoài `1..5`.

## 5. Persistence qua reboot

`export_state_json()` ghi `schema_version: 1`, `revision`, `slot_state`, `job`, `last_completed` và `state_sha256`. Hash là SHA-256 của JSON chuẩn hóa (khóa theo thứ tự, không có chính trường hash).

`restore_from_state_json()` trả `std::nullopt` (và `error_out`) khi: quá 64 KiB, không phải JSON, sai `schema_version`, sai hash (`CRYPTO_memcmp`), sai kiểu hoặc thừa/thiếu khóa, hoặc vi phạm bất biến slot/stage ở mục 2. Test thử **mọi** thay đổi một byte và **mọi** bản cắt cụt của một file trạng thái thật. Các bản đã ký lại hash sau khi sửa cũng bị chặn bởi kiểm schema và bất biến.

`stage_entered_at_ms` là mốc monotonic của phiên chạy trước; sau reboot nó chỉ có ý nghĩa thông tin, không dùng để tính deadline. Deadline của trial thuộc `TrialHealthGate`/`ConfirmationOwner`.

JSON không chứa secret, khóa hay đường dẫn thiết bị: các trường chỉ là định danh đã kiểm ký tự, hash và mã lỗi; `error_detail` bị cắt 256 byte và thay ký tự điều khiển bằng `?`.

## 6. Thread safety

Mọi phương thức public lấy một `std::mutex` nội bộ. `snapshot()`, `slot_state()` và `export_state_json()` có thể chạy đồng thời với chuyển trạng thái; mỗi lần đọc là một bản nhất quán. Ca `Rl02Concurrency` chạy 3 luồng đọc (snapshot, export + restore) trong khi luồng chính chạy 40 vòng đời đầy đủ, kiểm `revision` không lùi và mọi export đều restore được, 0 data race dưới TSan.

## 7. Tích hợp với `FileTrialBackend` + `ConfirmationOwner`

Ca `Rl02Integration` (chỉ biên dịch khi target `sbk_edge_update_file_backend` có, tức biến thể `development`; `BUILD_TESTING` luôn dùng biến thể này) nối state machine với backend thật trong thư mục tạm:

- **Xác nhận:** `ConfirmationOwner` nhận chuỗi health tốt, backend ghi receipt `confirmed`; từ kết quả đó state machine nhận `evaluate_trial_health` -> `confirmed` -> `reported`.
- **Rollback:** `ConfirmationOwner::request_rollback()` -> backend `rollback_pending`; `complete_rollback` bị từ chối khi chưa reboot, chỉ được chấp nhận sau khi boot mới vào đúng cặp fallback; state machine đi `rollback` -> `reported` và giữ nguyên `last_good_slot`.

Việc nối hai phía hiện nằm trong test; chưa có adapter production gọi state machine từ runtime.

## 8. Đối chiếu tiêu chí `RL02`

| Tiêu chí | Chứng cứ |
| --- | --- |
| Update-agent/state machine với test backend | `OtaStateMachine` và 9 ca `rl02`. |
| Trial / last-good / health / rollback logic | Mục 3 và nhóm `Rl02BootTrial`. |
| Sai thứ tự bị từ chối, slot không đổi khi lỗi | `Rl02Failures`. |
| Không hủy sau khi bắt đầu ghi slot | `Rl02Maintenance`. |
| Offline hiện trường/WAN không rollback oan | `Rl02BootTrial`. |
| Bền qua reboot, chống sửa/cắt cụt | `Rl02Persistence`. |
| Boot confirmation thật | **Chưa**: thuộc HIL Horus. |

## 9. Build và test

```bash
cmake --build build/linux-debug --target sbk-edge-ota-rl02-tests
ctest --test-dir build/linux-debug --output-on-failure -L rl02
ctest --test-dir build/linux-debug --output-on-failure -L ota_trial
```

`gtest_discover_tests(... LABELS "a;b")` chỉ giữ nhãn đầu, nên `tests/CMakeLists.txt` gắn lại `rl02;ota_trial;concurrency` cho từng ca bằng file include riêng (cùng cách với `sbk-edge-commissioning-tests` và `sbk-edge-op04-auth-tests`). Kết quả 4 biến thể xem [bằng chứng](../../build/evidence/rl02-state-machine-vmware/report.md).

## 10. Ngoài phạm vi

- Boot confirmation thật trên bootloader/RAUC của Horus (HIL), adapter cài đặt gọi state machine từ runtime và việc cơ chế lưu JSON trạng thái xuống đĩa (cần ghi atomic bằng `DurableFiles`).
- Báo cáo job lên MQTT/Web (`Reported` mới chỉ là trạng thái).
