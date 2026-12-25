# Lineage bền vững của kho lịch sử IEC104

Ngày 01/12/2026, C2C3A theo [kế hoạch](ota-archive-lineage-plan.md). Đây là metadata để owner phân biệt nhánh DB trước khi xây catalog OTA; chưa là install admission, maintenance grant, generation pin hoặc bằng chứng cặp software/data của bản fallback.

## Format và tương thích

`EvnArchiveStore::data_schema_version` vẫn là 1, application_id SBIE và SQLite user_version 1. Station identity/CA vẫn xác định trạm; cursor/last_sequence/expired tiếp tục thay đổi theo append/replay/retention. Chúng không thay thế branch ID. Không đổi payload 48 byte, schema sample, replay ACK hay quota.

Metadata optional format 1 dùng bốn cột nullable trong row `station` có id 1, không thêm table/index:

| Cột | Kiểu/giá trị hợp lệ |
| --- | --- |
| `sbk_lineage_format` | INTEGER 1 |
| `sbk_lineage_id` | BLOB 16 byte không toàn zero, branch ổn định |
| `sbk_lineage_origin` | INTEGER 1 (created) hoặc 2 (adopted) |
| `sbk_lineage_operation` | NULL với created; BLOB 16 byte không toàn zero với adopted |

`lineage(optional<ArchiveLineage>&)` trả success/absent cho DB legacy thiếu toàn bộ cột. Output được xóa trước khi đọc; metadata sai không trở thành legacy. Partial/corrupt fields bị chặn, format/origin tương lai và tên chưa biết trong namespace `sbk_lineage_` trả incompatible. Dùng `table_xinfo` để không bỏ qua generated/hidden fields; tối đa 32 cột, tên tối đa 64 byte. Bảng thiếu station/data vẫn bị validation open hiện có chặn. Namespace so sánh không phân biệt hoa thường như SQLite identifiers.

Open ba tham số cũ giữ khả năng tạo DB legacy phục vụ compatibility/fixture. Open overload có `ArchiveLineageSource&` chỉ tạo branch khi DB mới hoàn toàn rỗng. Nguồn ID phải bounded/non-reentrant và tạo ID độc nhất giữa các lần tạo DB; được gọi ngoài SQLite transaction, chỉ một lần cho DB mới. Null/zero/exception trả io, không fallback sang legacy. DB mới và metadata commit trong cùng transaction; reopen của DB có metadata hoặc legacy không lấy entropy mới. Connector composition Linux cung cấp `LinuxRuntimeEpochProvider` với operation 100 ms, lỗi entropy làm archive startup lỗi; không dùng thời gian/ID trạm làm ID thay thế.

Branch giữ nguyên qua capture/append/prune, ACK/cursor, checkpoint, reopen/service restart/reboot. Xóa và tạo lại chính DB phải sinh branch mới dù identity/CA giữ nguyên. C2C3A không hỗ trợ tự fork/copy một DB rồi coi đó là nhánh độc lập hoặc tự sửa ID khi migrate. Factory reset hiện tại reset config primary/polling, giữ archive; checkpoint chỉ xác minh hành vi đó, không thêm archive purge vào reset.

## Adoption legacy và xử lý lỗi

`adopt_lineage(ArchiveLineageAdoption, ArchiveLineageSource&)` là API cho **serial archive owner đã được caller kiểm quyền, đưa vào maintenance và quiesce capture/replay**. Chưa có endpoint Web/IPC/worker để gọi adoption, không auto-adopt production legacy. Request bind expected station, toàn bộ ArchiveState CAS, operation ID không toàn zero, stop token và steady deadline tối đa 5 s. Provider chạy trước transaction; recheck state/metadata trong transaction trước ALTER/UPDATE/commit.

Commit ghi đồng thời bốn cột và receipt operation. Retry **cùng operation ID** sau mất reply trả metadata đã adopt mà không cấp ID/ghi lại, kể cả counter đã tiến; operation khác hoặc kho đã created trả conflict. Receipt lưu chỉ operation trong chính DB/station; caller phải giữ operation độc nhất trong scope đó, không coi receipt là chứng nhận CAS lịch sử hoặc token phân quyền. Store không cung cấp lease/fence chống writer khác ngoài contract serial owner và SQLite lock.

Deadline/stop kiểm trước/sau provider, trước commit và qua SQLite progress callback mỗi 64 VM instructions. Guard được tháo trước rollback; cancellation không được cắt cleanup transaction. SQLite I/O vẫn có thể vượt deadline; expired/error khi commit có thể có durable effect. Caller inspect và retry **đúng operation**, không tự đổi ID rồi tiếp tục. SQL lỗi rollback toàn bộ DDL/update; DB legacy không được để lại metadata partial. `ArchiveError::conflict` được append cuối enum để giữ numeric value cũ.

## Worker và diagnostic

`EvnArchiveWorker::Config.lineage_source` optional được append cuối struct. Constructor open/read metadata trước khi chạy worker; `Report.lineage` là bản immutable từ startup, copy an toàn cùng report. Cache không được nhận là worker progress/fresh capture; constructor không tạo endpoint, queue hoặc writer mới. Chưa có adoption khi worker đang chạy.

Connector `iec104_archive_stats` thêm `lineage`: null cho legacy, object format/branch hex 32 ký tự/origin/operation cho metadata hợp lệ. Đây là fixture diagnostic, không đổi config JSON/schema hoặc northbound IEC104. Không đưa branch/cursor vào health generation hay gia hạn deadline catalog. IPC publication/completeness và reader/writer floor của software cài thực tế vẫn là bước tiếp theo.

## Kiểm chứng theo checkpoint

### Quota theo số bản ghi trên Horus

`EvnArchiveStore::append` giữ nguyên mã `ArchiveError::quota` và trả thêm
cờ tùy chọn khi batch vượt `max_records`. Worker giữ batch hữu hạn trong
RAM, tạm dừng capture mới và tiếp tục phục vụ catalog và replay từ SQLite.
Worker thử lại ở nhịp flush thông thường và tiếp tục capture khi batch đã
commit hoặc hết hạn theo policy hiện có. `iec104_archive_stats` công bố
`record_limit_reached` trong lúc chờ. `SQLITE_FULL`, lỗi I/O và hết dải
sequence vẫn là lỗi archive, có ảnh hưởng đến health.

Giữ nguyên quota, schema, cursor và quy tắc ACK/retention. Quota 256 bản
ghi với 255 mẫu pending và một batch hai mẫu giữ nguyên 255 mẫu đã commit.
Lượt native trên VMware đối chiếu sequence, timestamp, bitmap và payload
sau khi mở lại, đồng thời kiểm catalog vẫn hợp lệ. Batch chưa ghi nằm
trong RAM và có thể mất khi tiến trình dừng. Kết quả của bản sửa được ghi
riêng với kiểm boot của gói r28 đã ký.

### Kiểm tương thích lineage

CP0→CP1 Debug:17/17 archive tests và hai Connector process tests đạt. Actual frozen Connector trước lineage (SHA256 `bc8839a2df0f08cea9bb369a49ccf5a353f96839beb48bd17c3fb90cd5c698f7`) mở DB mới có metadata, capture3.5, replay2.5/ACK rồi new reopen giữ branch/cursor. Old executable cũng tạo DB legacy và new executable replay4.5 mà không annotate. Script [compatibility](../../tests/integration/iec104_archive_compatibility_test.py) bắt buộc truyền binary cũ khác hash; không nhận cùng binary làm bằng chứng rollback reader. Không thay historical release manifest/reader floor bằng hash binary lab này.

Tests gồm source failure/reopen không cần entropy, metadata malformed/partial/future, CAS/deadline/cancel/provider faults, idempotent receipt qua reopen, injected SQL ABORT và cancellation race với connection tiếp tục dùng được. Optional columns không thêm page/table/index cho hai empty DB trong fixture16-page cap;100 lần metadata read không tăng WAL. Đây là số đo fixture, không khẳng định mọi layout không tăng page hoặc độ bền eMMC. Review phát hiện `table_info` bỏ sót generated metadata: regression fail trước fix, đạt sau đổi table_xinfo.

Lệnh native theo build đã cấu hình IEC104/archive opt-in:

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-iec104-archive-tests sbk-edge-connector -j2
"$LINUX_BUILD/tests/sbk-edge-iec104-archive-tests"
ctest --test-dir "$LINUX_BUILD" -R '^iec104-connector(-ipc)?-process$' --output-on-failure
python3 -B tests/integration/iec104_archive_compatibility_test.py \
  "$LINUX_BUILD/apps/connector/sbk-edge-connector" "$FROZEN_LEGACY_CONNECTOR" "$REPORT_JSON"
```

CP1 cuối: Debug, strict ASan/UBSan và Clang19 TSan mỗi loại 17/17 archive tests đạt; actual legacy compatibility đạt với cả ba current binaries (binary cũ được giữ nguyên, không có instrumentation của lượt này). Debug và ASan mỗi loại hai Connector process tests đạt. ARM64 Release build/link và QEMU user-mode 17/17 đạt; user-mode được ghi riêng với full-system guest.

Native gateway actual Manager/Runtime/Connector cùng updater/catalog đạt 1/1 trong 100,90 s: branch giữ qua restart và hai factory reset config. Source đã pin trước khi thu guest evidence. QEMU full-system ARM64 Release đạt hai boot/19 pha lấy mẫu RAM, 256 MiB, hai virtio Ethernet WAN/LAN bind theo MAC. Branch không đổi qua Connector SIGKILL, Manager/Runtime restart, đóng/mở network gate, hai factory reset config và boot ID mới. Last sequence cuối boot đầu 176, đầu boot sau 181 và cuối 221; không dùng counter này làm schema generation. Primary/polling config catalog vẫn giữ pairing qua reboot, Manager stall không renew; mỗi boot kernel chặn bốn file probes cũ và ba catalog probes. File-model resume không confirm lặp.

Min sampled MemAvailable 98.200 KiB (~95,9 MiB). Max sampled PSS KiB: Manager 7.997, Runtime 7.262, Connector 7.098, supervisor 14.211, updater file-model 2.768 và catalog 4.748. Đây là sample ở các pha khác nhau, không phải simultaneous peak, minimum RAM bảo đảm hoặc board reservation.

Evidence [verification.json](../../build/evidence/ota-u3c3a-archive-lineage/verification.json): 525 source inputs SHA `14ea1031a5fa098d737186262dc7aa2349ee5fe8d7a0dcb0475ed0c60a3457f2`, 278 input rows QEMU còn tồn tại và 87 package rows khớp. Hai mươi scratch paths đã cleanup được ghi là chưa verify sau cleanup; 17 allowlist exports (gồm hai tarball) khớp checksum, không xuất private key hoặc data disk. CTest JUnit cắt stdout, collector giữ full native report từ LastTest.log trước khi log bị thay. Mọi build/test/collector đã terminal và thu kết quả, source freeze đã nhả; chỉ cập nhật Markdown sau đó.

Đây là component checkpoint và guest smoke, không đóng required catalog C2C3 hoặc nhận full Debug toàn repository mới; full Debug tích hợp được gom tại C3B/completeness ổn định theo [kế hoạch tiếp theo](ota-archive-catalog-plan.md). Không commit/push/hosted CI, không thao tác board/block device host. QEMU direct-kernel/file-slot không là real A/B. [Catalog target/completeness còn mở](ota-target-catalog-plan.md).
