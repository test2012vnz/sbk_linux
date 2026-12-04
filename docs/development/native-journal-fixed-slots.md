# Native journal với fixed physical slots

Ngày04/12/2026. Component native đã đạt CP1 theo [plan](ota-root-journal-slot-adapter-plan.md).
Đây là storage adapter cho native LAB journal, chưa là global Root owner hoặc
Parent authority; chưa có CLI/profile/capability note kích hoạt writer mới.
Mode5 và frozen QEMU R2 giữ nguyên. Các kết quả kiểm thử được ghi riêng bên dưới.

`tests/lab/rauc_journal_slot_adapter.hpp` dùng application
`RootJobRecordSession`. Request gồm một `journal-binding` và pool cấu hình
1..126 entries ở Profile1, mặc định32. Profile2 có hai dedicated dispatch
records và tối đa124 generic entries, theo [dispatch technical](native-fixed-slot-dispatch.md).
Mỗi generic slot có payload tối đa4226byte: hai byte độ dài
tên (big endian), tên logical tối đa128byte, raw native record1..4096byte.
Tên `.json` và bytes được kiểm bằng native inventory/codecs/history trước ghi;
outer envelope/manifest giữ actual inode và full job/reset/release scope.
Physical manifest/rNNN.bin đã có từ store admission; publish không tạo tên
nonce mới trong journal. Adapter không tạo `.next` hoặc rename.

Binding v1 `sbk.edge.native-journal-slots` chứa device/inode của actual journal
root và owner.lock, UID/GID, hash planned install intent. Constructor cần phân
biệt initialize/open: initialize chỉ dùng toàn bộ virgin slots; open từ chối
binding thiếu/sai, không tự tạo lại. Planned install phải khớp generation,
installation-operation, release và source/target trong session. Adapter LAB này
giữ slot labels A/B của codecs native, không thay hardware config đa board.
Record install intent phải đúng toàn bộ planned bytes; disarm bind đúng hash
install; records có generation và health plan phải thuộc generation hiện tại.

Publisher có optional logical view; default implementation giữ named-file path.
Install/health/last-good/fallback journals và readonly inventory hợp nhất named
files với logical view. Trùng tên bị từ chối dù bytes giống nhau. Lỗi đọc,
binding, scope, inner/outer envelope hoặc namespace không được biến thành
absence/fallback. Consumer không nhận physical slot index làm semantic ID.
Legacy named history vẫn có thể được đọc cùng new records. Không tự migrate
hoặc sửa/xóa legacy stage; có stage thì mapped publish từ chối để cancellation
owner xử lý. Raw files vẫn theo các protected-file/lease checks hiện có.

Readonly `RootJobRecordSession::capture(maximum_payload_bytes)` trả bytes tự
sở hữu theo sorted keys của immutable request; giới hạn tổng declared payload
và caller budget≤1MiB. Kiểm header trước/sau, từng original inode/envelope,
không sync/allocate, không chứng minh unused extents hoặc grant. Việc này tránh
lặp full directory scan cho từng key trong pool. Adapter vẫn capture mới cho
mỗi thao tác; không giữ view cũ làm quyền ghi. Serial owner hiện chỉ mở một
active job session; multi-job composition/GC còn phải triển khai.

Exact retry logical gọi store.put cùng payload để confirm durability, không
ghi payload lần hai; exact legacy retry sync actual named file. Callback cut
của adapter chỉ báo directory_synced sau put hoàn tất; không báo create/rename
hoặc các điểm giữa write/fsync mà adapter chưa quan sát. Fault của platform
và process death là evidence riêng, không được suy thành power-cut.
Install/disarm/activation intent và receipt idempotent đều đi qua confirmation
đó khi dùng mapped backend; sync riêng thư mục legacy không đủ. Sáu regression
inject lỗi actual record sync xác nhận retry không trả thành công và session
bị revoke. Legacy publisher không thêm lần đọc receipt cho đường confirmation.

Một install-history snapshot giữ một logical value view trong đúng call/lease
đang chạy, dùng lại bytes khi kiểm cross-reference. Không đọc lại toàn pool
cho từng reference; không giữ cache này qua publication hoặc effect. Bounded
capture vẫn được kiểm lại ở thao tác sau. Regression đếm actual LinuxFileIo
read calls để chặn việc một snapshot quay lại quét toàn pool nhiều lần.

Completion check đòi ít nhất6 unused slots và strict actual extent verification
của session; đây là margin storage cục bộ, chưa giữ đủ budgets của mọi writer
hoặc volume trong job. Không cho dùng capture/no-error/free-space thay check.
Protocol2 activation có witness liên quan Parent no-grant proof. Profile1
tiếp tục deny protocol2; raw-bank FD APIs/direct raw receipt path từ chối mapped
backend trước ghi. Explicit Profile2 có open_mapped_dispatch/resource path
riêng, marker/receipt append-only và checkpoint riêng trong technical dispatch.
Protocol1 record storage test không được coi là nghiệm thu protocol2, và native
dispatch storage test không được coi là live Parent/foreground/COW pass.

Mở rộng tiếp theo theo [dispatch plan](ota-fixed-slot-dispatch-plan.md), cần
compose actual dispatch resources, native owner/source/reset/
readers, metadata và Manager/Root broker; reader-first R→W, COW foreground,
retention/rollover và QEMU cuts. Không đóng RL09 từ component này.

## Checkpoint

Evidence `build/evidence/root-journal-slots/`, giữ attempts và baseline ELF
trước overwrite. Native1 compile failure do hai EXPECT_THROW cùng dòng;
native2 đã đạt346 journal+34store và UID12mapped+34store. Native3 (trước tối
ưu snapshot) đạt352+34, UID18+34/no skip: build3steps67,001s; XML65,454/2,200s,
UID21,358/2,154s.831observed sources giữ SHA, không là full dependency closure.
Native4 đạt354journal+34store, UID20mapped+34store/no skip;3steps68,591s,
XML38,070/1,111s, UID10,893/1,114s.831observed source inputs giữ SHA. Snapshot
read-count regression đã xanh; luồng install→last-good của named test
1,704s trên host lần đo này (không suy timing board/QEMU). Native cache
960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a;
journal ELF8f2b4304502e0090aa52f5dfccb880f18efae5182ebf8c2501984d0d5168e1b5;
store ELFe90f341787964ae5f6c8359b65dac4b4b3e414a0d74a002593a81899cc1e3abf.
Native runner cc23f6f1b9c63384ab2f1311c69274ba5c41da8f9a02bcb9d5743d56e0cd7e7b
được giữ nguyên tại native-checkpoint-runner.py trước khi chọn filter ASan.

ASan1 terminal exit0:261journal/health capacity/preinstall (gồm20mapped) và
34store đạt, không skip hoặc ASan/UBSan/LSan diagnostic.25steps229,246s;
XML105,496/1,794s.831observed inputs unchanged;4actual TUs có
-fsanitize=address,undefined, leak detection/halt-on-error bật. Không nhận
kiểm4TUs là full external dependency closure. ASan cache
9d82b3dbf73d2b93682b678d5b7ffabbc6e8a3f3d47e3c61d72462ca9c48f1c9;
journal ELF718678b9ac9334a75e30b937c5b474c9626e5b61cba85c421c84957d84f293f2;
store ELFdc4914d9ebce9cfac5ca5d4aab7c52a10614b387798fd02059bb918df3ed3d1f.
Runner908130c76fd12b920f4288f945d741b9f0814ffcfb74a31fdb694c23cc8b19e5.
Lý do kiểm sanitizer là mới có inner framing và FD/session lifetime boundary,
không full matrix. C8.882.335.744→8.911.921.152B trong wrapper; floor6GiB và
growth1GiB không bị kích hoạt. Không còn build/test handle cần poll. Chưa
ARM/QEMU/newCI/Git cho adapter; source seal R2 trước component này không được
tái dùng làm pass. Store34 là subset của388native, UID và ASan là rerun; không
cộng các môi trường thành số test distinct.
