# Triển khai kho time-policy trong Manager development

## Trạng thái và tương thích

T2B2 nối [worker TimeOwner](time-policy-worker.md) và repository FileConfigStore
vào executable `sbk-edge-manager-config-lab`. Đây là luồng development có filesystem,
quyền UID, bootstrap và durable commit thật; không phải production management API
hoặc cấp quyền OTA. Time-policy catalog IPC/required completeness thuộc T3.

Manager run-config **version1** giữ raw `time_policy` cũ; **version2** bắt buộc có
`time_store`, không được có `time_policy`. Object `time_store` bên trong version1.
Manager cũ chỉ chấp nhận outer1 nên dừng khi gặp cấu hình managed mới, tránh bỏ qua
field rồi chạy thiếu TimeOwner. Không đổi raw v1 hợp lệ hoặc tự chuyển file cũ vào
kho. Rollback cần cặp binary/run-config/metadata reader-floor hợp lệ; bước này chưa
chứng minh current/fallback support để cho phép install.

Ví dụ phần bổ sung vào run-config với các trường Manager/site/polling hiện có:

```json
{
  "schema_version": 2,
  "time_store": {
    "schema_version": 1,
    "root": "/var/lib/sbk-edge/time-store",
    "store_id": "11111111111111111111111111111111",
    "config_epoch": "22222222222222222222222222222222",
    "bootstrap": {
      "seed_file": "/etc/sbk-edge/time-seed.json",
      "operation_id": "33333333333333333333333333333333",
      "actor_id": "44444444444444444444444444444444",
      "trace_id": "55555555555555555555555555555555"
    }
  }
}
```

IDs trong ví dụ chỉ minh họa, không dùng làm identity sản phẩm. Root đã provision
Manager-owned0700, không trùng/nested với root site hoặc polling. Linux adapter
kiểm quyền/ancestor/lock thật; service không tự mkdir/chown/repair root. Mọi path
absolute, lexical-normal, không NUL,≤4096bytes. Run-config≤16KiB/depth8/events512,
reject duplicate key kể cả escaped spelling. Trường time_store/bootstrap closed-set.

## Enrollment và quyền sở hữu

Bootstrap là optional explicit initial enrollment directive: chỉ khi repository
open trả not_initialized, worker mới đọc seed regular file≤8KiB và validate typed
parser rồi commit audit source provisioner. Seed thiếu/sai/FIFO/oversize không
fallback. Store đã loaded dùng actual persisted bytes và không mở seed; seed bị
xóa/sửa không đổi cấu hình đang chạy. Bỏ bootstrap khỏi config sau enrollment là
hợp lệ. Sai expected store/epoch/hardware làm policy unavailable, không xuất UTC
hoặc applied binding; service còn sống để diagnostics/recovery có kiểm soát.

Shared native/QEMU provisioning fixture tạo time-store0700 thuộc Manager và
time-seed.json root-owned0644/preserve. Generic provisioner vẫn chỉ sở hữu cây,
identity và input seed; chỉ TimeOwner ghi kho. Fixture derive nonsecret IDs bằng
UUIDv5 với namespace factory device_id và từng label `sbk-edge.time-policy.v1.*`;
reprovision/reboot không mint IDs mới. Đây là initial lab directive, không chứng
minh lịch sử pairing, quyền recovery sau mất kho hoặc physical generation pin.
Không tự xóa/reenroll để xử lý unsupported/recovery/metadata mismatch.

## Lệnh pipe nội bộ

Các lệnh được gửi qua private stdin đã được launcher tin cậy. `LocalAdmission`
chỉ là LAB authority trong executable này; không liên kết vào owner library và
không tự áp dụng cho Web/Modbus/IEC104/Cloud. Actor/trace dưới đây là audit metadata,
không phải credential. Chưa có endpoint API ghi policy từ mạng.

| Lệnh | Kết quả |
| --- | --- |
| `time-policy-status` | Metadata immutable: phase, instance, persisted/applied version và active SHA256; không policy body |
| `time-policy-save /absolute/request.json` | CAS/audited save qua cùng worker, chỉ policy fields; saved không là applied |
| `time-policy-reconcile` | Verified reopen, phục hồi sau indeterminate; không tự áp dụng policy mới |

Request save≤4KiB, strict/closed keys; ví dụ (expected lấy từ status):

```json
{
  "schema_version": 1,
  "policy_file": "/etc/sbk-edge/candidate-time.json",
  "expected": {
    "store_id": "11111111111111111111111111111111",
    "binding_id": "time-policy-v1",
    "config_epoch": "22222222222222222222222222222222",
    "revision": 1,
    "generation_id": "66666666666666666666666666666666"
  },
  "operation_id": "77777777777777777777777777777777",
  "actor_id": "88888888888888888888888888888888",
  "trace_id": "99999999999999999999999999999999"
}
```

Policy file≤8KiB, source audit fixed local_cli. Backend/chronyc/monitor port/fixture
epoch không đổi qua lệnh save; thay source cần provisioning riêng. Full ConfigVersion
là CAS, không tự thay bằng revision hiện tại. Retry dùng đúng request/op/context;
operation_version có thể historical, status.persisted luôn là actual current.

Response event `time_policy_reply` có closed outcome, saved boolean,
operation_version và status. `saved`/`no_change` không tự xác nhận applied.
Save mới giữ active hash/version cũ, phase pending_restart; chỉ worker mới sau
restart load thành ready. Timeout/signal sau accepted save trả indeterminate và
cancel job, không nói file chưa đổi. Chờ future có hạn5s, không `.get()` vô hạn;
kernel I/O đang kẹt vẫn cần platform/watchdog recovery như contract repository.

Framing dùng fixed buffer8193, line≤8192+newline; giữ nhiều line trong một read,
partial line không chặn health/SIGTERM. EOF partial là line cuối, foreground EOF
vẫn tiếp tục health. Oversize line dừng process bằng closed lab_failure; malformed
save metadata/file trả invalid và giữ service. Không echo request/policy body hoặc
exception chứa dữ liệu input. Raw mode status phase raw, storage commands unsupported.

## Health và factory reset

Managed health thêm time_policy_applied, chỉ true khi ready và persisted==applied.
Applied tuple (store/epoch/generation/revision) nằm trong bounded scope; Supervisor
và updater kiểm typed full tuple, chỉ Manager được phát. Tuple mới append vào
service config digest với tag `sbk.edge.time-policy.v1`; raw legacy digest không
đổi. Tuple này không dùng UTC time_epoch/generation thay persistent ConfigVersion.
Pending/unavailable thu hồi health kể cả OTA policy không yêu cầu UTC.

Factory reset hiện chỉ reset site/polling/runtime theo policy đã chốt, giữ nguyên
time-policy store/seed/identity. Shared test giữ bytes/version/hash qua Manager
restart và hai factory reset. Mở rộng reset time-policy cần policy/default/migration
riêng, không tự thêm participant xóa store. Retention vẫn cap4, không auto confirm/GC.

## Kiểm thử

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-manager-config-lab sbk-edge-time-owner-tests \
  sbk-edge-ota-service-health-tests sbk-edge-ota-health-probe sbk-edge-update-lab -j2
ctest --test-dir "$LINUX_BUILD" -R '^(time-policy-process|service-health-contract)$' --no-tests=error --output-on-failure
"$LINUX_BUILD/tests/sbk-edge-time-owner-tests"
"$LINUX_BUILD/tests/sbk-edge-ota-service-health-tests"
```

Process fixture dùng generic provisioner và actual Manager UID21001/cap rỗng/NNP,
UID Connector/updater để kiểm kernel từ chối đọc/ghi kho; không sửa account database
host. Shared gateway fixture chạy actual Manager/Runtime/Connector, health/time
fault/reset/restart. Evidence checkpoint chỉ ghi sau thực chạy; chưa có QEMU guest
mới, production auth, board/HIL, catalog completeness, target/prepare hoặc boot A/B.

T2B2 CP1 cuối: worker **25/25 mỗi Debug, strict ASan/UBSan, Clang19 TSan và ARM64
user-mode Cortex-A53**; C++ health **15/15 mỗi Debug/ASan/ARM-user**. Managed process
**9/9 Debug và9/9 ASan**, Supervisor health7/7, raw archive process4/4 đạt. Không
skip/failure trên source cuối. Native gateway-update-process1/1 đạt102,84s test
(104,29s CTest), gồm cùng boot/time/provision/reset flow và actual updater/file-slot.
Đã kiểm hai time-store read-denial bằng kernel ngoài bốn probe cũ, giữ bytes/hash/
ConfigVersion qua Manager restart và hai factory reset; telemetry2,5kW. Đây không
là QEMU RAM256MiB hoặc real boot A/B.

Gateway-time-service-process trước fix đã fail17,93s vì Supervisor không hiểu
scope mới. Đã sửa cả Supervisor/updater, bổ sung typed tuple/context regressions;
không bỏ scope/gate để qua test. Bài cuối chạy gateway-update-process rộng hơn có
cùng boot flow, không nhận ba bài gateway độc lập đã pass trên source cuối.
Frozen Manager C3B3 native ASan SHA1c181b1c… được hash-verify và thực chạy với outer2:
exit2, stdout/stderr rỗng trước listen. Đây chỉ là reject path, chưa là compatibility
hoặc rollback pairing/read-floor được chứng minh.

[Verification](../../build/evidence/ota-u3c3b4-time-deployment/verification.json)
xác nhận547 source inputs SHA2f698ebc73dce1ca8a72f494e53c7ec3283b1aa80506514dc945310426eb90c8,
compile flags/artifact hashes,14 changed/2 added so với T2B1. Không full Debug/matrix,
QEMU guest, hosted CI, commit/push hoặc thay môi trường build. T3 mới negotiate
time-policy catalog trên cùng ZeroMQ client/deadline, rồi gom checkpoint tích hợp.
