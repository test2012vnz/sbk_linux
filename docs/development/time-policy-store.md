# Time-policy repository serial

T2A ngày 01/12/2026 theo [plan](ota-time-policy-catalog-plan.md#t2a-trước-source-repository-persistent-serial-chưa-nối-workeripc), dùng [typed parser T1](time-policy-parser.md) và FileConfigStore hiện có. Đây là component persistent của Manager, **chưa nối TimeOwner executable/worker hoặc catalog IPC**; raw-file time service vẫn giữ hành vi T1. Không có quyền OTA hoặc actual boot A/B từ component này.

## File, phiên bản và ownership

`manager::TimePolicyStore` sở hữu một FileConfigStore qua `platform::DurableFiles`; một serial caller, không tự tạo thread/listener hoặc gọi Linux/SDK trực tiếp. Target riêng `sbk::edge::time_policy_store` PUBLIC time_config/storage. Platform adapter giữ exclusive owner lock, được nhả khi repository bị hủy; immutable view giữ sau destruction không phải physical generation pin hoặc owner lease.

Binding cố định `time-policy-v1`, đúng một file `time.json`, schema `sbk.config.time`/version1. Backend giữ store.json/operations.json/bindings/generations/staging theo format FileConfigStore hiện có. Không sửa site/network bundle, không dùng SQLite cho config và không đặt thêm count/tên board vào business logic.

`StoredTimePolicy` immutable có ConfigCatalogMetadata và TimePolicyDocument. ConfigVersion gồm store/binding/epoch/revision/generation; metadata giữ hardware/content digest, generation/store format và document schema. Policy SHA là digest của **bytes thực đã lưu**: FileConfigStore normalize JSON trước commit nên không đồng nhất raw request SHA với persisted file SHA. File bên trong generation phải đi qua transaction, không chỉnh tay rồi bỏ qua manifest/hash.

Current generation cần audited format2/context hợp lệ; store audited format2..3. Metadata v1, schema/file count/hardware khác hoặc pending reset không được fallback default/raw seed, tự upgrade hoặc gán identity để nhận là lịch sử đã verified. Future/invalid storage format do backend chặn. Đây chưa là toàn bộ schema reader-floor hoặc proof current/fallback software đọc/ghi được cùng dữ liệu.

## API và transaction

Phải `open()` trước; root trống trả not_initialized và không tự enroll. `enroll(bytes, TimePolicyEnrollment, FileOperation)` cần IDs store/epoch/operation32hex/nonzero do trusted caller cung cấp, valid ChangeContext source provisioner. Source/context là provenance, **không tự là authentication/authorization**; composition phải cấp authority/admission từ policy đã kiểm. Không tạo UUID âm thầm cho file legacy. Ready store chỉ nhận initialize idempotent retry đúng IDs/op/request/context như backend.

`save(bytes, expected, operation_id, context, FileOperation)` parse lại với environment/hardware thật của repository, kiểm bounded IDs/version trước tạo request, rồi commit_audited/CAS. Không nhận digest hoặc document model do bên ngoài tự khai làm authority. Fixture bị chặn ở production. Parser/hash/allocation error không trả partial document và không log input/provider exception.

Result tách operation_version (có thể receipt lịch sử) và current (actual persisted state của lần thành công). Retry operation cũ sau restart không relabel current thành revision cũ. Failed validation/CAS/capacity trả result.current null; getter `current()` có thể giữ state cũ đã verified nếu backend vẫn ready và không có lỗi I/O. Getter không I/O, không tăng worker progress và không làm dữ liệu có hạn dùng mới.

No-change giữ revision và không tự ghi journal mới; không coi no_change là một durable operation receipt mới. Saved ghi nhận dữ liệu đã lưu. TimeOwner giữ riêng version đã áp dụng cho đến lần khởi động lại tiếp theo.

Từ B7, nếu commit trả `capacity` và store vẫn `ready`, repository kiểm lại
journal và tập tham chiếu dưới khóa owner. Nó chỉ thu hồi thư mục generation
hết tham chiếu. Các active, confirmed và pin của mọi binding được giữ lại,
cùng generation TimeOwner đang áp dụng trong process. Bản ghi thao tác
terminal vẫn giữ receipt theo giới hạn hiện hành. Có intent đang mở thì
cần reconcile trước khi thu hồi. Lỗi filesystem giữa lượt thu hồi chặn
save tiếp cho tới khi reopen xác minh lại store.

Sau thu hồi, repository thử lưu tối đa một lần bằng cùng expected revision,
operation ID, context và deadline. Nếu các generation còn lại đều được bảo
vệ hoặc dung lượng vẫn thiếu, save trả `capacity`.

## Deadline và phục hồi

FileOperation kiểm stop/deadline/admitted trước effect, callback returning true không được che stop/deadline phát sinh trong callback. Backend giữ admission checks của nó; repository kiểm lại sau parse/metadata và trước publish view. Final gate mất sau mutation, binding ACK mất hoặc terminal journal chưa reconcile trả commit_indeterminate, không view và latch chặn mutation tiếp. `reconcile()` thực hiện cùng verified reopen boundary như open; không tiếp tục dùng cached success để làm source mới.

Sau final cancellation đã commit, mutation mới trả recovery_required cho tới verified reopen, không lặp cancelled của token cũ rồi retry vô hạn. Guard/ChangeContext ở API in-process không thay authorization của Manager composition tương lai.

Backend lỗi recovery/maintenance/unsupported không fallback seed. Snapshot malformed dù checksum hợp lệ vẫn đi qua business parser; policy invalid chặn view. Mutations không chắc kết quả cần explicit reopen/reconcile và retry đúng operation ID/context, không tự gửi operation mới rồi suy kết quả cũ. Clean reads không ghi log/counter; open/reconcile có thể repair journal của operation trước, không phải disk read thuần. Byte/entry bounds và pre/post deadlines không cam kết interrupt được kernel I/O đang kẹt.

| Ngân sách mặc định | Giá trị |
| --- | --- |
| Document / generation | 8KiB / 8KiB |
| Manifest / control-binding record / journal | 8KiB / 4KiB / 64KiB, cố định theo format |
| Retained generations / operation records | 4 / 32 |
| Store quota / filesystem free-space floor | 1MiB / 16MiB |

Metadata budgets nhỏ tùy ý có thể làm partial initialization, nên constructor reject override trước mutation. Caller trusted có thể hạ payload/generation/retention/operation-count/quota/free-floor, không tăng envelope này. Caps không là allocation bắt buộc hoặc RAM reservation.

## Build và evidence

T2B1 đã thêm [TimeOwner worker](time-policy-worker.md) bọc repository serial, gồm
queue/deadline/lease/applied binding và capture có credit. Repository vẫn không tự
tạo thread hoặc cấp OTA grant. Managed executable/provisioning/IPC chưa nối ở
checkpoint component này.

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-time-policy-store-tests
"$LINUX_BUILD/tests/sbk-edge-time-policy-store-tests"
```

CP0 prototype21/21 đạt: real FileConfigStore/Linux adapter, explicit enroll/save/reopen/CAS/audit, historical receipt/current, wrong profile/schema/legacy/future/tamper/pending reset, stop/admission, lost ACK/reconcile, cap4 và immutable lifetime. Compile đầu lỗi thiếu stop initializer trong test đã sửa; không sửa app để né warning. Regression metadata budget1byte tái hiện fail với3/9/5 filesystem mutations ở record/manifest/journal case; guard fixed budgets đang được kiểm lại source cuối. Sanitizer/ARM và source evidence chỉ ghi pass sau job terminal, không full matrix/QEMU/TSan cho component serial chưa nối executable. Chưa commit/push/CI mới hoặc board/tunnel.

Chốt CP1 source cuối: **22/22 mỗi Debug, strict ASan/UBSan, ARM64 user-mode Cortex-A53 và native UID/GID65534** đạt, không skip/failure. ARM64 executable đã compile/link và kiểm ELF AArch64. Nonroot facts kiểm ba UID/GID65534, groups rỗng, CapEff/Prm/Inh/Amb=0 và NoNewPrivs=1 trước exec. Harness lần đầu dùng service umask0177 làm mkdtemp mode0600, bị adapter từ chối; đã chứng minh mode đó và chỉ chỉnh fixture sang0077. Manager development entry point vốn dùng0077; không nới policy ownership/permission hoặc thay service credentials. Một wrapper inline Python có lỗi newline escaping đã thay bằng runner evidence riêng; hai log lỗi harness được giữ, không tính pass.

[Verification](../../build/evidence/ota-u3c3b4-time-store/verification.json) xác nhận542 source inputs SHA62e5a52f578e6337194c1ff5f03973000b9a13e3da52940dfff506786ee5941f, flags/binary/static-library hashes ba build và identity facts. Mọi build/test/collector terminal/reaped, source freeze đã nhả; Markdown không chạy lại tests. FaultFiles là injection trên filesystem thật, không là power-cut eMMC/HIL. T2A vẫn chỉ repository serial; chưa có worker/enrollment provisioning/IPC hoặc actual applied binding, không lấy component pass thay QEMU mới/OTA authority.

### B7 · Kiểm native trên Ubuntu VMware ngày 12/12/2026

TimePolicyStore 25/25, TimeOwner 27/27 và FileConfigStore 148/148 đạt.
Ca lưu liên tiếp 100 lần giữ trần bốn generation. Ca hết quota với đủ
active, confirmed, pin và applied trả `capacity` với binding và journal
giữ nguyên. Sau unpin, chỉ generation hết tham chiếu được thu hồi.
Ca lỗi fsync và stop trong lúc thu hồi giữ nguyên binding đã chọn rồi
mở lại và thử lại cùng operation ID. Ca TimeOwner xác nhận generation
đang áp dụng còn đọc được qua nhiều lần save và chỉ được thu hồi sau
restart khi đã hết tham chiếu.
[Bằng chứng native](../../build/evidence/review-b6-b7-20261212/native-evidence.tar.gz).
