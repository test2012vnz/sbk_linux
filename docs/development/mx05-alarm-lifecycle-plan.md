# MX05 CP0–CP2 · Vòng đời cảnh báo

Ngày 10/12/2026. Người dùng duyệt CP0–CP1 cho [MX05/GAP05](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md)
với lõi cảnh báo trong bộ nhớ và test native trên Ubuntu VMware. Database,
lưu bền, board thật và OP01 để sau. CP2a và CP2b đã đạt LAB native.
[CP3 rà chốt LAB trong RAM](mx05-cp3-ram-lab-plan.md).

## OP02 dùng lại được gì

| Thành phần OP02 | Cách dùng cho MX05 |
| --- | --- |
| `AlarmFilter` | Dùng lại các ca debounce, clock lùi, input unavailable, chọn theo vòng và đếm sự kiện gộp. Filter hiện có 15 khóa cố định theo `source × condition` và giữ một trạng thái chờ mới nhất mỗi khóa. Lõi MX05 cần ngưỡng số, hai delay riêng và ID cho từng lần phát, nên thêm module riêng trong `libs/observability`. |
| `EventJournal` v1 | Một writer, transaction, cursor, retention và đối soát commit là các mẫu thiết kế cho đợt lưu bền sau. `events.db` dùng schema v1 với event hữu hạn. Chọn kho và bảng cho ACK, trạng thái đang mở và lịch sử thuộc phần người dùng để sau. |
| Manager OP02 | Dùng lại mẫu handoff typed, khóa một owner, private directory, trusted UTC, drain/stop và các ca reset/quota. `ConfigApplyAlarmSource` vẫn cung cấp cảnh báo trạng thái apply cho OP02. Rule ngưỡng MX05 thử với dữ liệu có quality từ Runtime. |
| Native/ARM và gói chẩn đoán | Dùng [bằng chứng OP02 đã đóng](../../build/evidence/op02-tsan-20261208-r1/summary.json) làm baseline và hồi quy đúng ranh giới bị chạm. Trong lần rà này, 30 tệp mã/test/CMake của hai cây observability khớp manifest sau chuẩn hóa LF. Hai README đã cập nhật. CP0 đối chiếu thêm dependency, hook Manager và flags trước khi dùng lại kết quả cũ. |

[Contract thư viện OP02](../../libs/observability/README.md) ·
[Contract Manager OP02](../../apps/manager/observability/README.md)

## CP0 · Chốt hợp đồng và ca đối chứng

Chọn một rule ngưỡng cao trên trường `EvnMetric::production_kw` của
`GetTelemetrySnapshot` hiện có. Snapshot này có runtime epoch, site
revision, sequence, timestamp và quality. `GetSnapshot` hiện trả trạng
thái phần cứng. Điểm inverter riêng lẻ có thể dùng trong fixture lõi,
còn mở IPC cho điểm thiết bị là phần mở rộng sau. Ví dụ LAB đặt ngưỡng
phát 75 kW, ngưỡng hết 70 kW, delay phát 1 giây và delay hết 2 giây.
Các giá trị này dùng làm oracle kiểm thử, lấy đơn vị từ trường dữ liệu.
Validate rule trước khi dùng, gồm nguồn hợp lệ, ngưỡng hữu hạn với `high > low`,
delay và `max_gap` trong ngân sách đã chốt.

| Tình huống | Hành vi đề xuất |
| --- | --- |
| Raise và clear | Khi chưa mở, mẫu `good` hữu hạn đạt `value >= high` bắt đầu delay raise. Khi đang mở, mẫu đạt `value <= low` bắt đầu delay clear. Dải giữa hai ngưỡng giữ trạng thái đã xác nhận và hủy ứng viên không còn thỏa. Xác nhận cần mẫu mới cùng điều kiện ở hoặc sau deadline monotonic, cùng nguồn/revision. |
| Mẫu lỗi, mất dữ liệu, trùng hoặc đến muộn | Mẫu `stale`, `unavailable`, giá trị thiếu, NaN/Inf và gián đoạn quá `max_gap` hủy delay đang đếm và giữ occurrence đã mở. Sequence lặp hoặc đến ngược không xác nhận transition. Gap do queue báo mất mẫu cũng hủy delay. Mẫu 0 với quality `good` giữ giá trị 0. |
| ACK | Mỗi lần raise nhận một `occurrence_id` duy nhất trong vòng đời instance và giữ rule ID/revision lúc phát. ACK chỉ áp dụng với occurrence đang mở được chỉ đích danh. ACK lặp khi vẫn mở giữ nguyên actor/timestamp và không sinh event nữa. ACK đến sau clear hoặc cho ID cũ bị từ chối. Event clear giữ ACK nếu có. |
| Đổi nguồn và đổi rule | Đổi Runtime epoch, site revision hoặc vượt thời gian lấy mẫu hủy delay, giữ occurrence đã mở. Khi rule được thay/xóa bằng revision mới do caller tin cậy cấp, đóng occurrence cũ với lý do `rule_replaced` hoặc `rule_removed`. Mẫu cũ hơn thời điểm cài rule bị bỏ qua. Khôi phục ID/ACK sau restart thuộc đợt lưu bền. |
| Maintenance | Owner cung cấp trạng thái maintenance tin cậy. Khi vào maintenance, hủy delay đang đếm và giữ cảnh báo đang mở. ACK có quyền vẫn áp dụng khi owner đang nhận ghi. Reset, stop hoặc mất quyền ghi trả trạng thái từ chối phù hợp. Khi hết maintenance, cần mẫu `good` mới và chạy lại đủ delay. Escalation, lịch suppression chi tiết và notification thuộc GAP05 P1. |
| Thời gian và vòng đời | Delay tính từ timestamp lấy mẫu monotonic và cần mẫu thứ hai có timestamp tiến, kể cả khi delay bằng 0. Tuổi mẫu và khoảng giữa hai mẫu cùng scope có hai giới hạn riêng. Đọc lại đúng snapshot khi quá tuổi có thể hủy delay đang đếm. `alarms.db` còn là một đề xuất cho đợt lưu bền. |

CP0 chốt trần 16 rule và một occurrence đang mở cho mỗi rule, nguồn/đơn vị
và điều kiện mẫu mới. Lõi nhận một thao tác tại một thời điểm từ caller
tuần tự. Nó trả event cho caller và giữ trạng thái hiện tại trong bộ nhớ.
Lịch đọc Runtime, queue ACK, giới hạn journal và retention được chốt cho
đợt tích hợp sau.

**Đạt CP0 khi** review xong bảng chuyển trạng thái, nguồn/đơn vị và quyền
ACK. Có oracle cho biên ngưỡng/delay, maintenance, lỗi dữ liệu và thay rule.
Có manifest baseline OP02 và lệnh kiểm native thực tế.

## CP1 · Lõi cảnh báo trên Ubuntu VMware

Gom bộ đánh giá rule và mô hình occurrence/ACK vào một lượt build native.
Dùng đồng hồ và fixture điều khiển được, tách target lõi khỏi SQLite.
Manager/Web và lưu bền thuộc đợt sau.

1. **Ngưỡng và chất lượng.** Kiểm bằng ngưỡng, ngay trước deadline, đúng
   deadline và dao động trong hysteresis. Trộn mẫu cũ/trùng, chất lượng
   lỗi, giá trị 0 hợp lệ, timestamp lùi, nguồn đổi epoch và khoảng mất
   mẫu. Xác nhận không raise/clear chỉ vì tick đồng hồ hoặc lặp snapshot.
2. **Vòng đời và ACK.** Raise → ACK → ACK lặp → clear → raise ID mới.
   Kiểm hai ACK tuần tự cùng timestamp, ACK sai quyền, ACK cho ID cũ,
   maintenance và đổi rule khi đang mở. So event, actor, revision và ID
   với oracle sau từng bước.
3. **Giới hạn trong bộ nhớ.** Kiểm rule thứ 17 bị từ chối, dùng lại slot
   sau xóa rule và chạy burst qua 16 rule. Đối chiếu tổng mẫu, occurrence
   và kích thước evaluator. Kiểm commit, lưu bền và reopen để sau.

Lệnh native standalone. Cấu hình OP02 hiện kiểm SQLite đã pin để chọn
target hồi quy AlarmFilter. Target MX05 độc lập với SQLite.

```sh
cmake -S libs/observability -B "$op02_build" \
  -DSBK_EDGE_SQLITE_AMALGAMATION_DIR="$op02_sqlite"
cmake --build "$op02_build" --target mx05_alarm_lifecycle_test op02_alarm_test -j2
ctest --test-dir "$op02_build" \
  -R '^(mx05-alarm-|op02-alarm-(debounce|bounded|recovery|validation|context)$)' \
  --no-tests=error --output-on-failure
```

**Đạt CP1 khi** các ca lõi native đạt, cùng các ca AlarmFilter chạy trong
bộ nhớ của OP02. Lưu test log, oracle, số đo giới hạn và hash source/binary.
CP1 độc lập với lịch triển khai Web.

### Kết quả CP0–CP1 native ngày 10/12/2026

Đã chốt hợp đồng trong bộ nhớ và kiểm trên Ubuntu VMware 22.04.5 x86_64,
GCC 11.4 với C++20 và warnings-as-errors. `mx05_alarm_lifecycle_test`
đạt 10/10 ca, gồm ngưỡng 75/70 kW, delay mở 1 giây và hết 2 giây,
freshness, quality, gián đoạn/đổi nguồn, ACK, maintenance, revision,
giới hạn rule và burst. Test đối chứng OP02 AlarmFilter trong bộ nhớ đạt
5/5. ACK cùng ID được xử lý tuần tự, actor đầu tiên được giữ và ID cũ
bị từ chối. Sau clear, lần raise tiếp theo có ID mới.

Ở ca burst, 16 rule xử lý 262.144 mẫu và 65.536 occurrence. Kích thước
evaluator là 3.360 byte trên build x86_64 này. Số đo chỉ thuộc lõi và
fixture. Lệnh link và danh sách symbol xác nhận target MX05 không dùng
SQLite. Kiểm lưu bền và restart chờ chốt phương án dữ liệu.

[Tóm tắt](../../build/evidence/mx05-cp1-20261210/summary.json) ·
[Bằng chứng](../../build/evidence/mx05-cp1-20261210/mx05-cp1-evidence.tar.gz) ·
[Biên nhận dọn dẹp](../../build/evidence/mx05-cp1-20261210/cleanup.json).

## CP2 · Tích hợp native

**CP2a — Runtime → Manager, trạng thái trong RAM.** Bản
[kế hoạch CP2a chi tiết](mx05-cp2a-runtime-manager-plan.md) chốt hướng
dùng IPC telemetry, SG33CX mô phỏng, worker và ACK LAB. Kiểm đúng lifecycle
native, phân biệt Runtime restart giữ trạng thái trong Manager với
Manager restart bắt đầu vòng đời RAM mới. Thiết kế kho/lưu bền để sau.

**CP2b — API/Web qua HTTPS.** [Kết quả CP2b](mx05-cp2b-pl10-web-plan.md#kết-quả-trên-ubuntu-vmware)
ghi nhận view hiện tại qua PL10 và ACK theo Manager epoch, rule ID và
occurrence ID. Actor từ phiên được cấp quyền, qua IPC typed đến Manager.
API và Firefox đạt ba ca restart, kiểm quyền và đối soát trạng thái sau
khi mất phản hồi ACK. Danh sách lịch sử và phục hồi bền thuộc đợt sau.

**Đã đạt CP2a và CP2b LAB** theo hai kế hoạch chi tiết. CP2 full-stack
còn kiểm khôi phục sau restart khi phương án lưu bền được giao. Gom ASan/UBSan
cho phần parse/lifetime và TSan cho worker/queue có thay đổi ở CP2.
Chạy ARM64 QEMU
khi thay đổi composition/ABI làm phát sinh gate target, dùng lại kịch bản
native và tách evidence. Board và OP01 không nằm trong đợt này.

## Phạm vi tệp dự kiến và bàn giao

| Lát | Thành phần dự kiến |
| --- | --- |
| CP0 | Tài liệu này, bảng checkpoint MX05 và `SESSION.md`. |
| CP1 | Thêm `alarm_lifecycle` dưới `libs/observability/{include/sbk_edge/observability,src}`, test dưới `libs/observability/tests/` và target riêng trong CMake của module. |
| CP2a | Manager adapter/worker RAM, Runtime telemetry read-only và process native. File/component cụ thể ở [kế hoạch CP2a](mx05-cp2a-runtime-manager-plan.md). |
| CP2b | Adapter route, quyền ACK và UI trong `apps/manager/web/`, `web_ui/` và `tests/pl10/`. Contract typed nằm ở tầng Manager IPC (`libs/ipc/manager_config/`, header và schema tương ứng). |

Mỗi checkpoint ghi log, số ca/exit code, hash đầu vào, kết quả reboot hoặc
fault injection theo nền tảng và giới hạn đã đo. Lưu evidence trước khi
dọn scratch, fixture và file chuyển Windows/Ubuntu, giữ cache đang dùng.
Các phần tích hợp/lưu bền tiếp tục theo phạm vi người dùng giao sau.
