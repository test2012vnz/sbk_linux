# Contract Config owner dạng file — PL06.1

Ngày thiết kế24/11/2026. Contract0.1 được duyệt sau [G0.3](../releases/g0.3-github.md), user chọn config persistent bằng file. [Kế hoạch](../development/pl06-file-config-plan.md) chia source theo scope riêng; cập nhật hiện trạng bên dưới. Real service purge/GPIO/OTA trong contract vẫn gồm các gate thiết kế chưa triển khai.

Cập nhật25/11/2026: storage PL06.2, schema A/owner B và **PL06.4 factory reset đã được duyệt/triển khai native**. Hành vi theo [storage](../development/file-config-store.md)/[owner](../development/config-owner.md)/[reset](../development/factory-reset.md), kết quả [report C](../releases/pl06.4-factory-reset-native.md). Apply/reset dùng lab participants; config IPC/real purge/field/OTA còn scope sau.

[Contract Config owner PL06.3](config-owner-contract.md) cụ thể hóa site/network, hardware binding, normalization và flow owner. [Addendum B](config-owner-v2-contract.md) chốt metadata 2, reader-floor admission và bounded authority/worker/receipt model đã triển khai theo [plan B1–B3](../development/pl06.3b-config-owner-plan.md); không suy model pass thành network/health hoặc reset thật.

## 1 Mục tiêu và ranh giới

Cấu hình gốc là file JSON UTF-8 dễ đọc, có schema/version, revision, backup và recovery; Manager là writer duy nhất của site config. Không lưu config gốc trong SQLite rồi dùng JSON như bản export. SQLite vẫn dành cho history/event/audit/outbox theo owner hiện có.

Hardware config, device-profile package và update-platform config có vòng đời riêng theo [kế hoạch tổng mục 3.4/8.1/19](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md). Site config chỉ tham chiếu port/profile bằng ID ổn định và digest/version cần thiết, không giữ thêm count hoặc topology khác. Thay topology vẫn qua maintenance/restart. Backend OS sinh file NetworkManager/strongSwan từ desired config, không trở thành nguồn desired thứ hai.

Đợt đầu không triển khai Web/Drogon, Manager–Runtime config IPC, điều khiển, backend mạng/thời gian, SQLite history/outbox, RAUC hoặc GPIO. Các nhóm cấu hình dưới đây là catalog thiết kế: chỉ nhóm có schema và semantic validator thực sự được đăng ký mới được nhận khi triển khai. Không dùng document tùy ý hoặc cờ `validated=true` do caller cung cấp để bỏ qua validation.

## 2 Ownership và các lớp

| Component | Trách nhiệm |
| --- | --- |
| `libs/config` | DTO/schema/semantic validation; tạo candidate đã kiểm tra; không tự ghi persistent store hoặc OS |
| `libs/storage` | Giao thức generation/manifest/pointer, commit/reconcile/retention; cơ chế chung, không tự quyết role hoặc topology |
| Platform contract và Linux adapter | Descriptor/lock/read/write/sync/rename, kiểm file/directory và lỗi I/O; không quyết config nghiệp vụ |
| Config owner trong Manager | Serialize writer, CAS, admission/maintenance, commit, immutable snapshot, trạng thái apply, reset intent |
| Runtime | Apply phần config thiết bị/control qua contract riêng; giữ một owner mỗi bus; không đọc/ghi trực tiếp file của Manager |
| net-agent, Connector và time coordinator | Apply phần thuộc quyền; báo version/kết quả. Không tự lưu bản desired cạnh tranh |
| update-agent/UpdateBackend | Cung cấp release/data binding và pin rollback qua contract; không sửa config file trực tiếp |

Manager giữ exclusive lock của store trong suốt lifetime. Mỗi store chỉ có một writer loop; code store không được gọi đồng thời từ nhiều thread. Consumer nhận `shared_ptr<const ...>` hoặc projection immutable có lifetime rõ ràng. Không làm I/O hoặc callback service khác trong state lock; serialization/validation và snapshot được chuẩn bị trước publish.

Snapshot sở hữu DTO/bytes cần dùng, không chỉ giữ đường dẫn vào generation có thể bị GC. Export hoặc đọc lazy cần pin/lifetime có giới hạn riêng; không cho caller giữ file generation vô hạn chỉ bằng một request đọc.

`flock` là advisory lock, không thay ACL. Lock file không bị unlink/replace khi còn owner; descriptor dùng close-on-exec, đóng đúng lifetime. Một owner thứ hai bị từ chối, không chờ vô hạn. [Linux flock](https://man7.org/linux/man-pages/man2/flock.2.html)

## 3 File và layout logic

`<config-root>` do trusted bootstrap/image policy cung cấp; path minh họa không hard-code trong business logic. Nó nằm trên persistent critical filesystem, tách quota/space của history.

```text
<config-root>/
  owner.lock
  store.json
  operations.json                  # bounded dedup/commit journal
  reset-state.json                 # chỉ có khi từng yêu cầu reset
  bindings/
    <binding-id>.json              # active + confirmed cùng một record
  generations/
    <generation-id>/
      manifest.json
      site.json
      devices.json
      network.json
      vpn.json
      schedules.json
      time.json
      storage.json
      access.json
  staging/
    <operation-id>/                # candidate chưa commit, không được bootstrap chọn
```

Generation hoàn chỉnh là immutable. Catalog đề xuất gồm tám nhóm; danh sách file được hỗ trợ và trạng thái absent/disabled phải khai báo tường minh trong schema registry. Không suy absent thành default có khả năng điều khiển. Device profile package chỉ được tham chiếu, không nhân bản toàn bộ register map trong mỗi generation.

- `store.json`: format version, store identity và config epoch hiện hành. Không sửa theo heartbeat; epoch chỉ đổi qua quy trình reset/migration đã chốt.
- Manifest: format version, store ID, config epoch, revision, generation ID, operation ID, hardware-profile binding, từng file/schema/version/size/SHA-256, metadata thay đổi đã loại secret. Hash kiểm tính nhất quán, không thay chữ ký hoặc bảo vệ khỏi full root.
- Binding record: binding ID, store/epoch, active generation/version/hash và confirmed generation nếu đã có. Cả hai pointer nằm trong một file để không giả định hai lần rename là atomic chung. Record còn có version riêng để kiểm tra trước cập nhật.
- `operations.json`: journal có giới hạn cho request thay đổi persistent, digest/context và outcome; được ghi bằng atomic file. Generation manifest giữ operation/digest gốc để reconcile journal chưa kịp hoàn tất. Không coi journal là bản config thứ hai.
- Metadata audit tối thiểu đi cùng generation; event/audit DB sau này là projection theo commit ID, không cùng transaction với file config và không là nguồn config thứ hai.
- Secret/private key/password verifier ở secret store dạng file có ACL riêng; JSON thường chỉ chứa logical secret reference. Không đưa secret hoặc digest của secret vào manifest/export/log. Secret dependency phải tồn tại bền vững trước config trỏ tới nó.

Các file thật chưa được tạo trong PL06.1. Hardware CLI/schema v1 hiện tại giữ nguyên; không đổi `/etc/.../hardware.json` thành site config hoặc copy profile mặc định vào board khác.

## 4 Identity, revision và CAS

Config identity độc lập với Runtime epoch, registry generation, status revision và IPC sequence của G0.3.

| Trường | Ý nghĩa |
| --- | --- |
| `store_id` | Identity của store gắn gateway, không lấy từ backup của gateway khác |
| `binding_id` | Chọn context software/data qua trusted bootstrap; không nhận filesystem path từ client |
| `config_epoch` | Era persistent; thay khi factory reset để vô hiệu version/lệnh cũ |
| `revision` | Số tăng trong cùng epoch/binding; JSON dùng chuỗi thập phân uint64 để tránh mất chính xác ở JavaScript |
| `generation_id` | ID duy nhất của bộ file immutable, không suy ordering từ tên hoặc UTC |
| `operation_id` | Định danh yêu cầu để tra kết quả/reconcile retry; không tự cấp quyền |

Token CAS là toàn bộ `(binding_id, config_epoch, revision, generation_id)`, không so riêng revision. Revision JSON có grammar `[1-9][0-9]{0,19}` và phải nằm trong uint64, không leading zero. Binding ID tối đa 64 ký tự ASCII `[a-z0-9][a-z0-9_-]*`, không phải đường dẫn. ID 128 bit dùng biểu diễn 32 hex thường, khác zero. Generation ID do owner sinh qua nguồn ngẫu nhiên được kiểm lỗi, tên được tạo exclusive và retry collision hữu hạn. Operation ID do owner cấp hoặc nhận từ caller đã xác thực sau kiểm định dạng/context; ID không tự cấp quyền. Không dùng UTC làm identity, không dùng `rand()` hoặc mặc định generation/epoch khi entropy lỗi. Thiết kế không phụ thuộc kernel mới hơn board tham chiếu; production entropy/backoff có gate riêng.

Mỗi request ghi bắt buộc có expected token; initialization của store mới dùng operation riêng có authority. Owner kiểm CAS khi nhận và kiểm lại ngay trước commit sau validation. Hardware/profile binding cũng được kiểm lại nếu thay đổi trong thời gian chuẩn bị; admission/maintenance phải giữ topology ổn định qua bước publish, không chỉ check rồi cho phép thay topology đồng thời. Revision hết uint64 trả `revision_exhausted`, không wrap hoặc tự đổi epoch.

Nội dung không đổi sau normalization và cùng schema/dependency là `no_change`: không rewrite config hoặc tăng revision; không bắt buộc ghi journal persistent cho no-op. So sánh nội dung không tính timestamp/operation/audit metadata vừa được owner sinh, nhưng không bỏ qua thay đổi role, secret reference hoặc metadata nghiệp vụ. Với operation thay đổi persistent, retry cùng operation ID và cùng request digest trả kết quả đã biết trong cửa sổ giữ record; cùng ID nhưng khác request là conflict. Request digest bind operation kind, expected token, normalized file/schema/dependency và logical secret reference, không chứa secret. Hết cửa sổ dedup hoặc no-op đã mất cache sau restart phải CAS/read lại, không hứa exactly-once vô hạn.

Unknown schema/field có ý nghĩa nghiệp vụ bị từ chối hoặc đưa về read-only theo compatibility đã đăng ký, không tự xóa unknown rồi ghi lại. JSON chỉ là định dạng; thiếu semantic validator thì `unsupported`, không nhận là cấu hình hợp lệ.

## 5 Hợp đồng nội bộ dự kiến

Chữ ký C++/enum cụ thể chốt theo từng scope source, không tạo public header trong đợt này. Public header theo `include/sbk_edge/<module>/`, namespace `sbk::edge`; không lộ nlohmann/Protobuf/Linux descriptor trong domain.

| Operation | Kết quả cần có |
| --- | --- |
| `open/recover(binding)` | Snapshot đã validate hoặc lỗi có trạng thái recovery; không tự initialize store lỗi |
| `validate_candidate(input, expected)` | Candidate immutable, normalized content/digest, diagnostics đã loại secret và budget |
| `commit(candidate, expected, operation, deadline)` | Outcome/commit identity và saved version; chưa có nghĩa applied |
| `current()/status()` | Immutable snapshot/projection và trạng thái freshness/apply; không đọc disk trong getter |
| `operation_status(id)` | Kết quả trong cửa sổ giữ record; hỗ trợ lost reply và commit indeterminate |
| `confirm(version, receipts)` | Ghi confirmed sau đủ receipt đúng version; không coi process alive là apply proof |
| `factory_reset(context)` | Một điểm vào reset có authority/operation ID; accepted/in-progress/completed/failed rõ ràng |

Timeout/deadline/cancellation dùng monotonic. Kiểm cancellation trước bước publish; syscall sync có thể block trong kernel nên không hứa hard deadline. Không kill thread đang giữ commit/lock để giả lập cancel. Khi publish đã có thể xảy ra, không trả kết quả khiến caller tin chắc "chưa lưu".

## 6 Commit generation

Điều kiện đầu: store locked, không reset/reconcile/OTA maintenance, candidate đã validate và có space/budget; expected token còn đúng. Chuẩn bị snapshot/result cần cấp phát trước điểm commit để tránh lỗi allocation sau durability bị báo thành rollback.

1. Chuẩn bị generation dưới staging bằng tên owner sinh; chỉ tạo file whitelist bằng exclusive create. File tạm/generation/binding phải trên cùng filesystem, không tự fallback copy khi `EXDEV`.
2. Ghi đủ từng file, xử lý short write/EINTR với retry hữu hạn; set ACL, kiểm metadata và sync file. Ghi/sync manifest sau khi có digest/size chính xác. Secret dependency cần được chuẩn bị bởi đúng owner trước.
3. Sync staging directory; publish tên generation đích bằng primitive không ghi đè tên đã tồn tại, kiểm capability và không dùng check-exists/rename racy làm thay thế; sync cả directory cha nguồn/đích liên quan. Generation lúc này đủ điều kiện được tham chiếu nhưng chưa active.
4. CAS/admission check cuối, lưu operation intent trước khi thử publish; dựng binding record mới, giữ confirmed/pin đang cần. Ghi/sync binding temp, rename thay đúng binding record, rồi sync directory chứa binding.
5. Sau khi durability thành công mới publish snapshot và trả `saved`. Hoàn tất operation journal trước nhận mutation tiếp theo hoặc chạy GC; nếu journal lỗi sau commit thì config vẫn saved, store chuyển write-blocked/reconcile thay vì báo đã rollback. Notify bên ngoài chạy ngoài state lock; mất notify yêu cầu consumer resync, không sửa ngược file đã commit.

Rename một tên file là atomic đối với người đọc, không biến cả chuỗi nhiều rename thành một transaction. Sync file không tự sync directory entry; adapter phải thực hiện cả hai theo layout. [Linux rename](https://man7.org/linux/man-pages/man2/rename.2.html), [Linux fsync](https://man7.org/linux/man-pages/man2/fsync.2.html)

Generation chưa được binding commit tham chiếu là orphan/candidate; bootstrap không chọn nó vì ID cao hơn hoặc file mới hơn. Metadata/manifest không chứa setpoint đang chờ, control lease hoặc quyền được replay.

## 7 Kết quả lỗi và reconcile

| Outcome | Diễn giải |
| --- | --- |
| `saved` / `no_change` | Version đã biết; saved chưa chứng minh applied |
| `validation_failed` / `unsupported` / `conflict` | Không publish candidate; có diagnostics bounded |
| `busy` / `maintenance` / `store_locked` | Không nhận ghi; retry có backoff và đọc trạng thái phù hợp |
| `not_committed` | Xác định binding chưa thay; có thể còn orphan cần cleanup |
| `commit_indeterminate` | Publish có thể đã xảy ra nhưng durability/result chưa chắc; chặn write mới để reconcile |
| `recovery_required` / `io_failed` / `corrupt_store` | Không tự dùng config trắng, không báo thành công hoặc tự format |

Từ lúc bắt đầu thay binding, lỗi sync/exception/lost reply phải giữ khả năng outcome indeterminate. Không đổi thành `not_committed` chỉ vì request hết hạn. Owner đang giữ lock đọc lại store/binding/generation qua descriptor, kiểm identity/digest, hoàn tất sync cần thiết trước khi quyết version đã bền. Nếu chưa xác định được thì giữ read-only/recovery; không nhận request sau dựa trên cached revision cũ.

Nếu binding vẫn trỏ bộ cũ hợp lệ, candidate không tự được activate. Nếu binding trỏ bộ mới đầy đủ và durability được xác nhận, operation status phải phản ánh commit mới dù caller trước đã timeout. Nếu binding hoặc dependency hỏng, không suy ra bản đúng bằng directory scan. Generation confirmed chỉ được dùng qua recovery policy đã validate/persist, không tự khôi phục topology khác.

Operation intent đang pending được đối chiếu với binding và manifest đã commit trước mở writer; giữ original expected token/digest để phân biệt orphan với commit thật. Không cho commit sau vượt qua terminal journal chưa bền, nếu không sẽ mất khả năng xác định operation cũ sau khi active pointer tiếp tục đổi. Khi binding mới đã durable nhưng terminal journal lỗi, có thể phục hồi từ chính manifest đang active rồi sync journal; không tìm kết quả bằng cách activate candidate khác.

## 8 Bootstrap và initialization

Bootstrap giữ lock → kiểm root/control metadata → xử lý reset intent chưa xong → nhận binding ID từ trusted composition → đọc đúng binding/generation → xác minh manifest/schema/secret/profile binding → dựng snapshot → mở consumer.

Store hoàn toàn mới chỉ được initialize qua authority factory/lab rõ ràng với bộ default tương thích. Store đã có dấu vết nhưng thiếu/hỏng pointer không được coi là first boot. Không tự merge các file rời hoặc xem staging là nguồn authoritative. UTC sai không ngăn đọc config/reset; metadata UTC có time quality và không dùng làm thứ tự commit.

Sau restart, persisted confirmed chỉ là cấu hình từng được xác nhận; applied hiện tại là `unknown` cho tới khi service mới báo lại. Chưa biết hardware/profile hiện hành hoặc config không tương thích thì chức năng phụ thuộc chưa ready.

## 9 Saved, applied và confirmed

Saved là durability của desired config. Applied là receipt từ owner đúng phần cấu hình. Confirmed cần đủ required participant và health/probation của nghiệp vụ; không gộp ba nghĩa thành một boolean.

Một apply transaction đang chạy cho mỗi binding; bước đầu trả busy đối với save mới có thể chồng apply. Receipt bind đầy đủ config token, participant identity/epoch và outcome; receipt cũ/sai binding/timeout không nâng trạng thái. Status revision của apply độc lập revision config, heartbeat không ghi lại generation.

Cross-service apply không atomic như file commit. Thể hiện pending/applying/applied/failed/partial và per-owner reason. Runtime không được điều khiển theo snapshot mới chỉ vì Manager lưu xong; khi cần maintenance thì giữ gate tới khi required owners đồng bộ. Apply mạng có confirmed/rollback riêng. Apply thất bại không âm thầm ghi config cũ đè revision mới; rollback là commit/recovery action có version mới và policy tương thích.

PL06.2 chỉ kiểm storage outcome, PL06.3 kiểm owner qua receipt test double; không công bố field apply hoặc IPC write pass trước PL06.5. Mọi control intent vẫn qua arbitration Runtime theo DEC02; config apply không phải đường điều khiển thứ hai.

## 10 File policy và quản lý thủ công

- Store directory do đúng service UID sở hữu, private theo policy triển khai; file thường tối đa 0600, directory private 0700 trong lab. Production UID/group access chốt ở gate riêng, không tự dùng quyền IPC lab cho mọi service.
- Descriptor walk trong root, tên whitelist, cấm path traversal/absolute path từ file/request, symlink/hardlink không hợp lệ, FIFO/device/directory giả file. Kiểm ownership/mode/type/size; không đọc FIFO để kiểm sau.
- File descriptors có RAII/CLOEXEC; directory dùng để sync phải mở với quyền phù hợp, không gọi fsync trên `O_PATH` rồi coi thành công. Không tái dùng mù quáng helper IPC hiện trả `O_PATH`.
- `read_regular_file` hiện có cố ý cho phép symlink theo contract CLI. Backend store mới có policy riêng; không sửa semantics loader/CLI G0.1 để đạt yêu cầu store. Chống symlink cần kiểm cả ancestor/leaf, không chỉ flag ở leaf. [Linux open](https://man7.org/linux/man-pages/man2/open.2.html)
- Không sửa active generation trực tiếp. Người vận hành mở/backup file, sửa candidate rồi import/reload qua validator/CAS; hoặc vào maintenance đã dừng owner và dùng cùng công cụ import/recovery. Không cần Web, nhưng không tự apply mỗi event file watcher.
- Tài khoản, session, credential không được clone khi restore gateway khác. Export chọn một generation nhất quán, loại secret và chỉ kèm metadata board/profile cho kiểm tra. Import tạo commit mới, không đặt revision/epoch từ backup làm active trực tiếp.

## 11 Limits và retention khởi đầu

Đây là baseline thiết kế để kiểm áp lực trên host, không phải capacity đã đo trên board. Config policy có version; chỉ cho phép điều chỉnh trong hard ceiling đã hỗ trợ, không để request nâng trần parser/queue.

| Giới hạn | Giá trị khởi đầu đề xuất |
| --- | --- |
| File config trong catalog v1 | Tối đa 8; fixed logical names, không tùy ý upload file |
| Một document | 1 MiB UTF-8; depth 32; string 4096 byte; event parser tối đa 131072 |
| Tổng document/generation | 8 MiB; manifest tối đa 64 KiB |
| Binding/store/reset record | Tối đa 16 KiB mỗi record |
| Operations journal | Tối đa 128 KiB, 64 record; record/status đều bounded và được compact nguyên tử |
| Writer | 1 in-flight, tối đa 4 request pending; serialized candidate ledger tối đa 16 MiB |
| Retained generation | Tối đa 8 kể cả staging đã admit; active/confirmed/OTA pin không bị GC |
| Store quota tham chiếu | 128 MiB, tính cả staging/temp/journal và headroom thao tác |
| Free-space floor khởi đầu | 16 MiB và đủ estimate của operation, lấy điều kiện chặt hơn |
| Dedup record | 64 operation gần nhất; record được giữ cùng metadata generation/operation state cần thiết |

Giới hạn site parser riêng, không thay hằng số hardware loader v1. Tổng decoded DTO, snapshot consumer giữ, secret và allocator overhead phải có ngân sách riêng; 16 MiB ledger không là hard RSS bound. Snapshot lâu do client giữ không được ngăn tiến trình kiểm lifetime/quota hoặc cho giữ vô hạn qua API.

GC chỉ xóa generation không được tham chiếu sau khi kiểm lại pins/lock; chỉ thao tác trong root qua descriptor. Nếu pins làm hết chỗ, báo capacity/busy, không xóa rollback target. Metadata dedup còn trong cửa sổ phải được giữ dù generation dữ liệu đã hết hạn; compact journal có cùng quy tắc atomic file. Free-space check không phải reservation chắc chắn: ENOSPC/EIO vẫn phải được xử lý ở mọi bước.

Config chỉ ghi khi có thay đổi; không có autosave heartbeat hoặc định kỳ rewrite toàn bộ store. Confirm/reset journal chỉ ghi khi đổi phase. Chưa tối ưu hardlink/reflink để chia sẻ file giữa generation; baseline dùng file riêng để đơn giản ownership, hashing và cleanup.

## 12 Một hàm factory reset

Cập nhật25/11/2026: [contract reset PL06.4](factory-reset-contract.md) đã được triển khai theo [C1–C3](../development/pl06.4-factory-reset-plan.md), [technical](../development/factory-reset.md)/[report](../releases/pl06.4-factory-reset-native.md). Một API, classification/owner, envelope pending+completed, floor3/epoch fence và participant recovery có evidence native model; không nhận real service purge/GPIO/OTA đã có.

Điểm vào nội bộ duy nhất là `factory_reset(context)` của Manager, không thêm các hàm reset mạng/site riêng hoặc dịch vụ recovery mới. Authority lấy từ backend đã xác thực; trường `source=button` do client gửi không tự cấp quyền. Chưa tạo Web/IPC reset endpoint.

Khi lên board: adapter ánh xạ nút từ hardware capability/profile, debounce, đo giữ liên tục 10 giây bằng monotonic. Nhả sớm hủy; đủ ngưỡng gọi một lần, chỉ rearm sau nhả. Sau reboot khi nút còn bị giữ phải chờ nhả trước khi arm lại để tránh reset lặp. Không hard-code GPIO hoặc số port trong core; test sự kiện nút không thay HIL.

| Giữ | Xóa/vô hiệu hóa |
| --- | --- |
| Firmware, slot/boot metadata, hardware/update-platform profile, board identity/serial, trust anchor và credential nhà máy | Config công trình/devices/network/VPN/schedules, tài khoản/session và credential công trình |
| Bộ default/onboarding riêng gateway, không dùng password chung | History/outbox/log vận hành, candidate và backup config nội bộ thuộc site cũ |
| Record reset tối thiểu không chứa secret | Command queue/lease/config epoch cũ; không tác động reset thanh ghi hoặc bộ đếm của thiết bị ngoài board |

Credential nhà máy và credential công trình phải được phân loại trước khi triển khai; loại chưa biết không tự xóa/giữ theo phỏng đoán. Offline reset không đồng nghĩa unlink Cloud thành công. Xóa logic không cam kết secure erase eMMC/FTL; cryptographic erase có thiết kế key lifecycle riêng nếu sản phẩm yêu cầu.

Flow đề xuất:

1. Preflight bộ default theo board/schema, dung lượng, participant inventory và rollback bindings. Nếu OTA install/trial giữ maintenance, trả busy; không tự hủy job OTA.
2. Quiesce các owner, chặn lệnh/ghi mới và xác nhận Runtime vào trạng thái an toàn theo policy. Không đủ điều kiện thì chưa thực hiện xóa.
3. Ghi/sync reset intent gồm operation ID, epoch cũ/mới và phase/participant receipts. Từ đây bootstrap giữ reset gate tới khi kết thúc; cancellation không bỏ dở bằng cách xóa intent.
4. Chuyển epoch guard trong `store.json` qua atomic file. Binding/generation mang epoch cũ không được chạy sau đó; nếu mất nguồn giữa các bước, intent điều phối tiếp tục, không mở consumer với config cũ.
5. Owner tương ứng invalidate/purge dữ liệu cũ idempotently, tạo/publish factory generation; cập nhật mọi software/data binding cần giữ để rollback không phục hồi site/credential cũ. Thiếu participant hoặc factory default tương thích thì reset pending/failed, không giả receipt thành công.
6. Lưu completed record sau khi đủ xác nhận reset persistent. Reboot/restart có điều phối, trở về uncommissioned; trạng thái apply thực tế vẫn cần receipt mới, không tự mở control/WAN management.

Factory reset là transaction có journal qua nhiều owner/store, không phải atomic transaction SQLite hoặc `remove_all(config-root)`. Resume sử dụng operation/epoch/phase đã lưu, không sinh epoch mới cho mỗi lần restart. Không báo completed nếu vẫn có internal backup/pin có thể phục hồi credential/site cũ. Copy backup ngoài gateway không thuộc khả năng xóa của hàm.

Chưa có history/outbox/backend mạng thật nên phải công bố phạm vi participant của bản lab; test double không chứng minh reset production. Khi thêm owner mới, participant bắt buộc được khai báo, không tự bỏ qua service đang lỗi. Recovery khi kernel/cả hai slot không boot thuộc DEC06, không được nhận là tính năng của hàm reset này.

## 13 OTA và compatibility

Bootstrap nhận binding từ software/slot thực đang boot, không suy ra bằng global active file do release mới vừa ghi. Trên host dùng binding `local` được composition chọn; đó không phải implementation RAUC. Binding schema admission phải đối chiếu release read/write range, hardware digest và global config epoch.

Maintenance/trial khóa config writes; migration tạo generation mới và pin cặp rollback như [service evolution/OTA](service-evolution-ota.md). Shared-compatible generation chỉ được chia sẻ khi cả hai release được kiểm cùng policy; nếu không thì binding riêng. Sau confirm vẫn phải giữ đường rollback hợp lệ trước khi mở writes; không tự clone config cũ đè thay đổi sau confirm.

Factory reset đổi global epoch nên cả candidate/rollback binding đều phải tuân thủ; không boot binary không hiểu guard rồi load site cũ. Điều này là gate production/OTA trước khi phát hành, không suy từ filesystem pass. Security revocation/anti-replay state có owner riêng, không rollback theo config backup.

## 14 Ma trận nghiệm thu dự kiến

| ID | Scenario / bằng chứng cần có |
| --- | --- |
| F01 | Một owner; lock contention/process exit; không unlink lock inode đang dùng |
| F02 | JSON duplicate/depth/size/string/field/schema và unsupported group; không rò secret qua diagnostics |
| F03 | CAS/epoch/binding conflict, no-change, revision overflow, operation ID duplicate/mismatch |
| F04 | Nhiều file cùng generation; input đổi giữa validate/commit bị reject; immutable snapshot giữ lifetime |
| F05 | Short write/EINTR/open/close/fsync/rename/ENOSPC/EIO tại từng phase, cleanup trong root |
| F06 | Publish đã có thể xảy ra: outcome indeterminate, chặn write, reconcile old/new, lost reply không tạo commit lặp |
| F07 | Restart ở từng phase; không chọn orphan/staging/latest-ID; store hỏng không first-boot/default |
| F08 | Symlink ancestor/leaf, hardlink, FIFO/device, mode/UID sai, root bị thay; descriptor pin và no-follow |
| F09 | Queue/byte/quota/pin/GC; reader giữ snapshot; storage chậm không giữ state lock hoặc dừng Runtime loop |
| F10 | Saved/applied/confirmed tách biệt; stale/foreign participant receipt, partial/timeout/restart |
| F11 | Export/import đúng board/profile/schema, loại secret, tạo revision mới và không replay lease/control |
| F12 | Reset keep/delete/authority, idempotent, OTA conflict, missing participant, crash từng phase, old epoch bị chặn |
| F13 | Release/data binding + reset qua rollback, migration pin; host model không là boot A/B pass |
| F14 | QEMU/board gate riêng: filesystem/flush/power-cut, nút 10 giây/chống dội và startup khi còn giữ nút |

Tại PL06.1 chỉ review contract/traceability/Markdown, chưa có test source. Sau đó PL06.2 đã có bằng chứng cho phần storage F01/F04–F09 và các guard JSON/CAS liên quan, theo báo cáo native; không nhận toàn bộ business-schema/owner/apply/reset/OTA của F01–F14 đã đạt. Các scope tiếp theo phải có regression/integration và technical docs/SESSION tương ứng; không chạy full matrix sau mỗi vòng nhỏ.
