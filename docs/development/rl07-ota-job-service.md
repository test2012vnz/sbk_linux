# RL07 · OTA Job API Service, maintenance handshake và truy vấn bền qua reboot

Tài liệu kỹ thuật cho phần **back-end** của `RL07` (`5 SP`, Story full-stack): `OtaJobService` trong `libs/update/` (target `sbk::edge::update_state`). Đã xác minh 4 biến thể trên Ubuntu VMware. **Web UI và route HTTP (Drogon trong `https_main.cpp`) thuộc FE**, chưa làm, nên roadmap không gạch ngang `RL07`. Runtime thật chưa nối `MaintenanceHandshakeClient`; test dùng mock.

## 1. Kiến trúc

| Thành phần | Đường dẫn | Vai trò |
| --- | --- | --- |
| `OtaJobService` | `libs/update/include/sbk_edge/update/job_service.hpp`, `libs/update/src/job_service.cpp` | Chủ sở hữu job duy nhất: bọc `OtaStateMachine` (RL02), lưu bền, handshake, truy vấn. Header pimpl, không lộ nlohmann/OpenSSL. |
| `OtaStateMachine` | `state_machine.{hpp,cpp}` | Không đổi; vẫn không có I/O. Mọi target OTA hiện có tương thích ngược. |
| Lưu trữ | `platform::DurableFiles` | File `ota_job_state.json` trong root của store. |
| Bộ nghiệm thu | `tests/unit/update/rl07_job_service_test.cpp` | Target `sbk-edge-ota-rl07-tests`, nhãn `rl07`, `ota_trial`, `concurrency`, 15 ca. |

`OtaJobService::open(store, initial_slots, maintenance, options)` trả `JobServiceOpenResult{service, error, detail}` với `error` là `io`, `corrupt` hoặc `invalid_initial_slots`.

### Khóa

- `op_mutex_`: tuần tự hóa mọi thay đổi, kể cả `request_hold` chậm và I/O đĩa.
- `view_mutex_`: chỉ bảo vệ `view` đã cache (job hiện tại, slot, `recent_jobs`). `current_job`, `get_job`, `current_slots`, `recent_jobs`, `format_status_json` chỉ lấy khóa này nên **không bao giờ bị chặn** bởi handshake hay ghi đĩa. View được thay thế sau khi ghi bền thành công.
- `OtaStateMachine` giữ mutex riêng; service luôn thao tác trên bản sao rồi mới hoán đổi.

## 2. Persist-before-ack

Mỗi lệnh thay đổi: (1) sao chép máy trạng thái qua `export_state_json` → `restore_from_state_json`, (2) áp dụng chuyển trạng thái lên bản sao, (3) mã hóa envelope, (4) `write_new(ota_job_state.json.tmp.<seq>)` → `replace_file(tmp, ota_job_state.json)` → `sync_directory("")`, (5) chỉ khi cả ba thành công mới hoán đổi bản sao vào RAM, cập nhật view và trả thành công.

- Lỗi `no_space`, `io`, `locked`, `cancelled`, … ở bất kỳ bước nào: RAM giữ nguyên, file tạm bị xóa, trả `500 persistence_failed`. Nếu `sync_directory` lỗi sau khi đã `rename`, service cố ghi lại bản trước (best effort) để đĩa không đi trước RAM; nếu bước đó cũng lỗi, trạng thái sau reboot có thể là bản mới (đã ghi nhưng chưa ack).
- Replay idempotent và chuyển trạng thái không đổi nội dung (`waiting_health`) không ghi đĩa.
- `update_download_progress` chỉ ghi đĩa khi phần trăm vượt `last_persisted + progress_persist_step_percent` (mặc định 25) hoặc đạt 100; còn lại chỉ cập nhật RAM (không bào mòn eMMC). Sau reboot, tiến độ có thể lùi về mốc đã ghi.
- Envelope: `{"envelope_version":1,"machine":"<state json RL02>","history":[...],"sha256":"<sha256(machine + "\n" + history.dump())>"}`. `machine` giữ nguyên `schema_version` 1 + `state_sha256` của RL02. File tối đa 1 MiB.
- Mở lại: file thiếu (`FileError::missing`) khởi tạo từ `initial_slots` và ghi nguyên tử; file tạm `ota_job_state.json.tmp.*` mồ côi bị xóa; file sai hash, sai envelope, cắt cụt, rỗng hoặc vi phạm bất biến RL02 trả `JobServiceOpenError::corrupt` và **không bị xóa hay ghi đè**.

## 3. `MaintenanceHandshakeClient`

```cpp
struct MaintenanceHoldRequest { std::string job_id, operation_id, release_id, target_slot; std::int64_t deadline_ms, now_ms; };
struct MaintenanceHandshakeOutcome { MaintenanceDecision decision; bool runtime_acknowledged; std::string detail; };
class MaintenanceHandshakeClient { request_hold(const MaintenanceHoldRequest&); release_hold(job_id, operation_id, reason) noexcept; };
```

`trigger_maintenance(job_id, deadline_ms, now_ms)`:

1. `maintenance == nullptr` → `503 maintenance_client_unavailable`, stage giữ nguyên.
2. Chuyển `preflight_passed`/`deferred` sang `waiting_maintenance` và **ghi bền trước** khi gọi runtime. Nếu stage đã là `waiting_maintenance` (lần trước bị ngắt) thì chỉ làm lại handshake.
3. Gọi `request_hold` ngoài `view_mutex_`. `granted` mà không có `runtime_acknowledged` bị coi là `deferred_unsafe_state` với `detail = "runtime_ack_missing"` (fail-closed).
4. `granted` + ack → ghi bền `installing` → `200 maintenance_granted`. Nếu ghi `installing` lỗi: `release_hold(…, "persistence_failed")`, không bao giờ vào `installing`, trả `500 persistence_failed`, rồi cố đưa stage về `deferred` (nếu đĩa vẫn lỗi, stage bền là `waiting_maintenance` và có thể thử lại).
5. Deferred/timeout/thiếu ack → ghi bền `deferred` (kèm `error_code`, `error_detail`) → `409 maintenance_deferred`.

`release_hold` còn được gọi khi `cancel_job` một job đã từng yêu cầu maintenance (kể cả sau reboot, suy từ stage `waiting_maintenance`/`deferred`) và khi job đến stage terminal.

## 4. Bảng mã `JobApiResponse`

| `status` | Ý nghĩa | Ví dụ `reason` |
| --- | --- | --- |
| 200 | OK hoặc replay idempotent | `ok`, `idempotent_replay`, `maintenance_granted` |
| 201 | Tạo job | `ok` (từ `submit_job`) |
| 400 | Đầu vào không hợp lệ | `invalid_input_hostile`, `invalid_offer_*`, `progress_not_monotonic`, `progress_exceeds_artifact_bytes` |
| 404 | Không có job | `no_active_job`, `job_id_mismatch`, `job_not_found` |
| 409 | Xung đột, bận, từ chối hủy, deferred | `busy_other_job_active`, `idempotency_conflict`, `cancel_forbidden_after_install_start`, `invalid_stage_transition`, `maintenance_deferred` |
| 500 | Ghi đĩa lỗi | `persistence_failed`, `state_clone_failed` |
| 503 | Chưa có client maintenance | `maintenance_client_unavailable` |

`submit_job` thêm chống đầu vào độc hại cho `job_id`, `idempotency_key`, `release_id`, `target_version`: từ chối `/dev/`, `..`, `; | & $ \``, ký tự điều khiển.

## 5. Truy vấn và `format_status_json`

- `get_job(job_id)` tìm job hiện tại rồi lịch sử; không thấy → 404.
- `recent_jobs()`: job đã kết thúc, mới nhất trước (gồm job hiện tại nếu đã terminal), tối đa `max_history_jobs` (mặc định 16), lưu cùng file, sống sót qua reboot.
- `format_status_json()`: `current_version`, `last_good_version`, `active_slot`, `inactive_slot`, `last_good_slot`, `candidate_version` (rỗng khi không có job đang chạy), `current_job` (`null` khi idle), `recent_jobs`. Không chứa secret hay đường dẫn đĩa (test kiểm tra root tạm, `/tmp`, `/dev`, `password`, `secret`, `token`).

## 6. Build và test

```
cmake --build <dir> --target sbk-edge-ota-rl07-tests
ctest --test-dir <dir> -L rl07 --output-on-failure
ctest --test-dir <dir> -L rl02          # hồi quy máy trạng thái
```

Kết quả 4 biến thể và SHA-256: [bằng chứng](../../build/evidence/rl07-job-service-vmware/report.md). TSan chạy bằng `setarch x86_64 -R`, không suppression.

## 7. Cầu nối Runtime: `SeqpacketMaintenanceClient` (Chặng 2B)

`apps/update-agent/include/sbk_edge/update/runtime_maintenance_client.hpp` và `apps/update-agent/runtime_maintenance_client.cpp` (target `sbk_edge_runtime_maintenance_client`, alias `sbk::edge::runtime_maintenance_client`) cài `MaintenanceHandshakeClient` trên một fd `AF_UNIX`/`SOCK_SEQPACKET`. Header không lộ nlohmann hay OpenSSL. `apps/runtime/ota_maintenance.cpp` không đổi.

**Wire protocol `seqpacket-lab-v1` (khớp `LabOtaMaintenance`)**

- Request, gói JSON ≤ 512 byte: `{"op":"hold","boot":"<32hex>","job":"<32hex>","operation":"<32hex>","deadline_ms":<steady ms>}`.
- Reply: đúng 6 khóa (5 trường trên được echo nguyên văn cùng `"state"`). `state` thuộc `held`, `pending`, `expired`, `denied`. `pending` nghĩa là Runtime còn lệnh in-flight cần drain: caller gửi lại cùng bộ `(boot, job, operation, deadline_ms)` tới khi `held` hoặc hết hạn.
- Runtime từ chối (`denied`) khi `deadline_ms > now + 1000 ms`, nên client kẹp `deadline = min(req.deadline_ms, now + max_hold_window_ms)` (mặc định 1000 ms).

**Chuẩn hóa token:** `normalize_maintenance_token(domain, id)` giữ nguyên `id` nếu đã là 32 hex thường khác all-zeros; nếu không, lấy 16 byte đầu của `SHA-256(domain + ":" + id)` thành 32 hex (byte cuối đặt 1 nếu tình cờ toàn 0). `job_id` dùng domain `sbk.ota.maintenance.job.v1`, `operation_id` (`op-<job_id>` do service sinh) dùng `sbk.ota.maintenance.op.v1`.

**Kiểm tra kênh khi tạo:** fd ≥ 0, `SO_TYPE == SOCK_SEQPACKET`, peer `AF_UNIX`, `FD_CLOEXEC`, tùy chọn `SO_PEERCRED.uid`, `boot_id` (rỗng thì đọc `/proc/sys/kernel/random/boot_id`, bỏ dấu `-`) phải là 32 hex thường khác 0, giới hạn `max_hold_window_ms` 10..10000, `poll_interval_ms` 1..250, `io_timeout_ms` 5..1000. Sai thì ném `std::invalid_argument` và đóng fd nếu `close_fd_on_destroy`.

**Fail-closed (`request_hold`):** mỗi vòng gửi `MSG_DONTWAIT | MSG_NOSIGNAL`, chờ `::poll`, nhận `MSG_DONTWAIT | MSG_TRUNC`; gói tồn đọng từ lần trước bị bỏ trước khi gửi. Chỉ `held` với echo 100% khớp mới thành `granted` + `runtime_acknowledged`.

| Tình huống | Quyết định | `detail` |
| --- | --- | --- |
| `held`, echo khớp | `granted`, ack | `runtime_held` |
| `pending` quá hạn | `timed_out` | `runtime_drain_timed_out` |
| `expired` | `timed_out` | `runtime_hold_expired` |
| `denied` | `deferred_unsafe_state` | `runtime_hold_denied` |
| deadline đã qua | `timed_out` | `deadline_already_passed` |
| không trả lời trong `io_timeout` | `timed_out` | `runtime_reply_timeout` |
| echo lệch, thiếu/thừa khóa, JSON rác, `state` không phải chuỗi | `deferred_unsafe_state` | `runtime_reply_mismatch` |
| `state` lạ (kể cả `HELD`) | `deferred_unsafe_state` | `runtime_reply_unknown_state` |
| gói rỗng, peer đóng, > 512 byte | `deferred_unsafe_state` | `ipc_recv_invalid` / `ipc_peer_closed` |
| lỗi `send`/`poll` | `deferred_unsafe_state` | `ipc_send_failed` / `ipc_poll_failed` |

**Ranh giới `release_hold` v1:** wire v1 chỉ hiểu `op == "hold"` (mọi op khác nhận `denied`) và Runtime tự bỏ hold khi boot kết thúc, nên `release_hold` chỉ ghi nhận cục bộ (`release_count()`, `last_released_operation()`), không gửi gì và không ném. Khi giao thức mở rộng `op == "release"` thì nối vào đây.

**Kiểm thử:** `tests/unit/update/rl07_runtime_maintenance_ipc_test.cpp` (`sbk-edge-rl07-runtime-ipc-tests`, 7 ca, nhãn `rl07;ota_trial;concurrency`) chạy `OtaJobService` + `LinuxDurableFiles` thật với peer giả lập `LabOtaMaintenance` trên `socketpair(AF_UNIX, SOCK_SEQPACKET)` thật. Chưa chạy `runtime-ota-maintenance-process` (Runtime thật) vì cần dependency libmodbus lab không có trong cache offline.

## 7a. `OtaUpdateCoordinator` (Đường 1 · Mục 2B)

`apps/update-agent/ota_update_coordinator.{hpp,cpp}` (target `sbk::edge::ota_update_coordinator`, build ở cả development và production, header không lộ `nlohmann/json` hay OpenSSL) là điểm nối giữa `OtaJobService` (đã gắn `SeqpacketMaintenanceClient`) và `ConfirmationOwner`. Nó không mở socket hay file; các thao tác được tuần tự hóa bằng một mutex. Các hàm `submit_job` … `reset_to_idle` chỉ chuyển tiếp sang `OtaJobService`. Logic mới nằm ở `reconcile_boot_trial` và `request_trial_rollback`.

Job chỉ sang `confirmed` khi `ConfirmationOwner` đã đạt `ConfirmationPhase::confirmed` (receipt thật từ `UpdateBackend`); `TrialHealthGateInput` đạt hoặc backend ACK một mình không đủ.

| `ConfirmationPhase` | Hành vi | `coordinator_detail` |
|---|---|---|
| (job không phải `job_id`) | 404, không gọi owner | `job_not_found` |
| (job không ở `boot_trial`) | 409, không gọi owner | `not_in_boot_trial` |
| (owner = `nullptr`) | 503, giữ `boot_trial` | `confirmation_owner_unavailable` |
| (binding lệch job: `!binding_matches_job`) | 409 `trial_binding_mismatch`; **không** gọi `observe(proof)` và không `tick()` nên backend không bị confirm; job giữ `boot_trial`. Nếu owner đã `confirmed` từ trước thì rơi vào dòng `confirmed` bên dưới (409 `backend_already_confirmed`). | `trial_binding_mismatch` |
| `confirmed` | gate không có cờ lỗi chết người (`health_deadline_exceeded`/`required_capability_missing`) và `binding_matches_job`: gọi `evaluate_trial_health`; job `confirmed` nếu gate đạt, `backend_confirmed = true`. Gate có cờ lỗi hoặc binding lệch: **409 `backend_already_confirmed`**, `backend_confirmed = true`, job không bao giờ bị ghi `rollback` (tránh split-brain backend `confirmed` / job `rollback`) | `confirmed_with_receipt` / `confirmed_by_backend_gate_pending` / `backend_already_confirmed_gate_conflict` |
| `rolled_back` | ghi rollback bền (gate có `health_deadline_exceeded = true`), `backend_rolled_back = true`; chỉ phase này (receipt thật sau khi slot dự phòng boot) mới ghi rollback | `rollback_recorded` |
| `rollback_requested` | **luôn** giữ `boot_trial`, `backend_rolled_back = false`, kể cả khi gate có cờ lỗi chết người: yêu cầu/ACK không phải receipt. Ghi rollback sớm làm lần đối soát sau (khi slot A boot thật, receipt `rolled_back`) bị `409 not_in_boot_trial` | `rollback_pending_backend_receipt` |
| `waiting_health`, `waiting_backend` | không bao giờ confirmed, 200 `accepted` và giữ `boot_trial`; có cờ lỗi chết người thì gọi `request_rollback()` rồi ánh xạ kết quả | `waiting_health` / `waiting_backend_receipt` |
| `not_applied` | 409 `accepted = false` | `confirmation_not_applied` |
| `needs_reconcile` | 503 `accepted = false` | `confirmation_needs_reconcile` |
| `cancelled`, `idle` | 409 `accepted = false` | `confirmation_cancelled` / `confirmation_idle` |

`request_trial_rollback` gọi `ConfirmationOwner::request_rollback()`; chỉ khi backend có receipt `rolled_back` mới ghi rollback vào job và đặt `backend_rolled_back`, còn `rollback_requested` giữ `boot_trial`. Nếu owner đã `confirmed` thì trả 409 `backend_already_confirmed` và không yêu cầu rollback.

**Sửa lỗi nghiệm thu B1/B2 (27/12/2026):** (B1) nhánh `rollback_requested` không còn gọi `record_rollback` dù gate xấu; (B2) binding lệch được kiểm trước khi nạp proof vào owner, và backend đã `confirmed` không bao giờ bị chuyển thành `rollback` ở tầng job. Regression: `HealthDeadlineRequestsBackendRollbackNeverConfirms` (chờ receipt rồi mới `rollback`, không `not_in_boot_trial`), `BindingMismatchNeverFeedsProofOrConfirmsBackend`, `ConfirmedBackendNeverRecordsRollbackOnLaterFatalGate`.

**Test:** `sbk-edge-ota-coordinator-e2e-tests` (nhãn `rl07;rl02;ota_trial`) dùng `LinuxDurableFiles` thật, `socketpair(AF_UNIX, SOCK_SEQPACKET)` thật với peer giả lập, `TrialJournal` và `development::FileTrialBackend` thật. 10 ca: vòng đời trọn vẹn qua reboot, không confirmed khi backend chưa có receipt, rollback có receipt, rollback do quá hạn health, fail-closed khi thiếu owner/`needs_reconcile`/`not_applied`, maintenance `denied`/`pending` quá hạn, hủy trước/sau cài, không rò fd/path.

**Giới hạn trung thực:** `FileTrialBackend` là mô hình file marker cho lab, không phải bootloader/RAUC thật; `SeqpacketMaintenanceClient` nói chuyện với peer giả lập, chưa với Runtime thật; coordinator chưa được nối vào binary `update-agent`/Manager. Sau một lần `confirm` không có kết quả (`indeterminate`), owner không tự thử lại trong cùng phiên; phải `resume()` sau restart.

## 7b. `sbk-edge-ota-coordinator-lab` (Chặng 4C · Hướng B1)

`apps/update-agent/ota_coordinator_lab_main.cpp` là tiến trình **chỉ build ở biến thể `development`** (khối `if(SBK_EDGE_BUILD_VARIANT STREQUAL "development")`; production không tạo target này). Nó nối thật `OtaJobService` (`LinuxDurableFiles`), `SeqpacketMaintenanceClient` (FD `AF_UNIX`/`SOCK_SEQPACKET` thừa kế từ tiến trình cha) và, tùy chọn, `ConfirmationOwner` + `TrialJournal` + `development::FileTrialBackend`, rồi điều phối qua `OtaUpdateCoordinator`.

**Tham số CLI** (khóa lạ hoặc lặp là lỗi, thoát mã `2`):

| Tham số | Ý nghĩa |
|---|---|
| `--job-store <DIR>` (bắt buộc) | thư mục store của `OtaJobService`; phải tồn tại sẵn, mode `0700`; lab không tạo thư mục |
| `--slots a:i:lg:cur:lgv` (bắt buộc) | `OtaSlotState` khởi tạo khi chưa có `ota_job_state.json`; nếu file đã có thì khôi phục từ đĩa |
| `--maintenance-fd <FD>` | FD seqpacket đã mở; thiếu thì `maintenance = nullptr` và `trigger_maintenance` trả `503 maintenance_client_unavailable` |
| `--boot-id <32hex>` | `SeqpacketMaintenanceOptions::boot_id` (mặc định đọc `/proc/sys/kernel/random/boot_id`) |
| `--trial-dirs <CONTROL> <JOURNAL> <BACKEND>` | mở `admission.json` trong `CONTROL`, `TrialJournal`, `FileTrialBackend` và gắn `ConfirmationOwner` |
| `--enroll` (chỉ cùng `--trial-dirs`) | `backend.open(.., true)` + `owner.enroll(true)`; không có thì `open(.., false)` + `owner.resume()` (mô phỏng khởi động lại) |

Store hỏng hoặc không mở được: một dòng `stderr` ngắn (không có đường dẫn/secret), thoát mã `3` và **không xóa/ghi đè** `ota_job_state.json`. Lỗi pha trial: mã `4`; lỗi ghi `stdout`: mã `5`.

**Giao thức NDJSON** (mỗi lệnh một dòng JSON trên `stdin`, mỗi phản hồi một dòng JSON + flush trên `stdout`): dòng đầu là `{"event":"ready","has_maintenance":..,"has_confirmation":..,"status":{..}}`. Dòng `stdin` tối đa **16384** byte; dòng quá lớn, JSON lỗi, `op` lạ, khóa thừa/thiếu hoặc sai kiểu đều trả `{"ok":false,"status":400,"error":"bad_request"}` và tiến trình vẫn chạy. Lệnh: `status`, `submit_job`, `begin_download`, `update_download_progress`, `complete_download_and_verify`, `fail_download`, `record_preflight`, `trigger_maintenance`, `record_install_result`, `enter_boot_trial`, `reconcile_boot_trial`, `request_trial_rollback`, `complete_lab_rollback`, `mark_reported`, `cancel_job`, `reset_to_idle`, `quit` (trả `{"ok":true,"event":"bye"}`, thoát `0`). Phản hồi thao tác job gồm `ok` (HTTP 2xx), `status`, `accepted`, `reason`, `stage`, `job`, `slots`; `reconcile_boot_trial`/`request_trial_rollback` thêm `coordinator_detail`, `backend_confirmed`, `backend_rolled_back`, `confirmation_phase` (số, kèm `confirmation_phase_name`).

`reconcile_boot_trial` nhận `gate` (8 cờ bắt buộc cộng 4 cờ tùy chọn của `TrialHealthGateInput`) và `proof` tùy chọn. Khi có `proof` (object, mọi cờ tùy chọn: `healthy`, `services_healthy`, `config_current`, `io_progress`, `storage_healthy`, `time_trusted`) lab dựng `TrialHealthProof` hợp lệ bằng đồng hồ thực của tiến trình (`CLOCK_MONOTONIC`/`CLOCK_BOOTTIME`) và binding từ `admission.json` để `ConfirmationOwner::observe` đánh giá thật trên `FileTrialBackend`; không có `proof` thì chỉ `tick()`. `complete_lab_rollback` gọi `FileTrialBackend::complete_rollback` (mô phỏng slot dự phòng đã boot) để tạo receipt `rolled_back` thật trên đĩa; tiến trình resume sau đó thử context chính trước, rồi context slot dự phòng.

**Chạy:** `ctest -R '^ota-coordinator-process

- **FE/HTTP:** chưa có route `POST/GET/DELETE` trong `https_main.cpp` và chưa có màn hình Web UI; `OtaJobService` là điểm nối duy nhất cho web/mqtt/cloud.
- `SeqpacketMaintenanceClient` (mục 7) đã có nhưng chưa có tiến trình update-agent nào tạo nó trên kênh thật tới Runtime, và chưa chạy với Runtime thật (xem mục 7); các test mục 1–6 dùng mock. Boot confirmation/slot switch thật vẫn thuộc HIL (`RL02`).
- `stage_entered_at_ms` là đồng hồ monotonic của phiên trước, chỉ mang tính thông tin sau reboot.
- Tiến độ tải giữa hai mốc ghi đĩa không bền qua mất điện.
 --output-on-failure` (`tests/integration/ota_coordinator_process_test.py`, nhãn `rl07;rl02;ota_trial`, 6 ca: vòng đời xuyên reboot 2 tiến trình, B1 rollback không ghi sớm rồi `kill` + resume sang slot A, B2 binding lệch, maintenance `denied` + `cancel_job` trên `SOCK_SEQPACKET` thật, fail-closed thiếu FD/state hỏng/dòng quá lớn/không rò đường dẫn, store không tồn tại không bị tạo).

**Giới hạn trung thực:** `FileTrialBackend` là mô hình file marker cho lab, **không** tương đương boot A/B trên board, bootloader hay RAUC; "boot" của lab là boot ảo lấy từ `admission.json`. Đây chưa phải daemon production (chưa có socket/HTTP/service unit), peer maintenance trong test là Python giả lập wire `seqpacket-lab-v1`, chưa phải Runtime thật. `TrialHealthGate` yêu cầu `probation_ms >= 250` nên test dùng 250 ms.

## 8. Giới hạn và việc còn lại

- **FE/HTTP:** chưa có route `POST/GET/DELETE` trong `https_main.cpp` và chưa có màn hình Web UI; `OtaJobService` là điểm nối duy nhất cho web/mqtt/cloud.
- `SeqpacketMaintenanceClient` (mục 7) đã có nhưng chưa có tiến trình update-agent nào tạo nó trên kênh thật tới Runtime, và chưa chạy với Runtime thật (xem mục 7); các test mục 1–6 dùng mock. Boot confirmation/slot switch thật vẫn thuộc HIL (`RL02`).
- `stage_entered_at_ms` là đồng hồ monotonic của phiên trước, chỉ mang tính thông tin sau reboot.
- Tiến độ tải giữa hai mốc ghi đĩa không bền qua mất điện.
