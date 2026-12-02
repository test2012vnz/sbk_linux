# C4C1 — inventory thực của FileConfigStore

Ngày01/12/2026, tự duyệt trong ủy quyền triển khai P0 đang active. Nhóm này tiếp
nối [C4B2](ota-source-catalog.md); không đổi mục tiêu admission/real A/B còn mở.

## Mục tiêu và phạm vi trước source

Đọc kiểm actual store/binding/operations/reset và mọi generation đang có trên
disk, gồm active/confirmed/pinned và generation chưa được GC. Không suy format
journal hoặc retained manifest từ writer/active format. Một serial owner dùng
DurableFiles/lock hiện hữu; không mở writer mới, reconcile, sync hoặc cleanup khi
inspect. Kết quả chỉ metadata/hash/schema/ref, không payload, actor hoặc secret.

File dự kiến: public `libs/storage/include/sbk_edge/storage/storage_inventory.hpp`
và declaration trong `file_config_store.hpp`; implementation trong
`libs/storage/src/file_config_store.cpp` để dùng chung strict codec/integrity;
`tests/unit/storage/storage_inventory_test.cpp`, tests/CMakeLists; tối ưu parse
Supervisor trong `apps/update-agent/lab_main.cpp`; technical/SESSION cùng đợt.
Đọc `config_reset` và durable adapter/test support hiện tại trước sửa. Không sửa
proto/descriptor/IPC role/cap hoặc ghép facts chưa có vào complete catalog.

## Cách triển khai

1. Additive typed inventory/result, expected active full CAS bắt buộc. Inventory
   giữ raw control/binding/operations/reset/manifest SHA, actual format versions,
   tất cả binding refs, mọi generation/schema/hardware/content hash, fingerprint
   metadata và sample/deadline. Không document body hoặc hash JSON dump thay raw
   file identity. Fingerprint riêng có version, không thay format persistent.
2. Tách decode journal thuần khỏi publish cache để inspect kiểm exact cached
   entries mà không đổi owner state khi đọc thành công. Dùng lại snapshot loader
   strict cho payload/hash/canonical/schema/manifest checks; chỉ giữ một generation
   scratch tại một thời điểm, metadata bounded8 bindings/8 generations/8 docs.
   Manager deployed retention cap4 không tăng. Operations actual1 trong store2/3
   và mixed retained generation1/2 đều phải phản ánh đúng.
3. Validate exact root/layout, private empty lock, không staging/temp/unknown.
   Kiểm mọi ref phải có generation/full ref khớp; generation không còn ref vẫn
   được validate và đưa vào inventory. Actual reset codec/linkage phải khớp state
   owner; pending reset trả maintenance. Kiểm current disk snapshot bằng cached
   snapshot full equality, không dùng cache thay disk read.
4. Window steady-clock tối đa500ms, deadline/cancel/admission gốc không renew.
   Kiểm giữa các I/O; caller OTA vẫn phải kiểm MONOTONIC/BOOTTIME/boot bằng window
   ngoài. Re-read raw file hashes và directory inventories trước return để phát
   hiện thay đổi trong capture; check root trước/sau. Không hứa ngắt kernel I/O.
   Integrity/unsafe/unsupported fence ready state; conflict/cancel/allocation
   không phá store khỏe. Không trả partial inventory hoặc physical pin.
5. Cùng nhóm tối ưu updater: file-only không parse startup inventory; unified
   reuse context khi inventory đã validate thành công, lỗi/legacy vẫn theo
   service_context hiện hữu. Không đổi health/provenance/deadline/output contract.

## Tương thích và kiểm thử theo nhóm

Không migration hoặc ghi format mới. Public C++ API additive cần consumer build
lại; old store/open/commit/reset bytes giữ. Không nhận C4A MODEL là installed
conformance. Metadata API chưa được feature-gated qua IPC: nhóm handoff kế tiếp
cần wire/owner queues/required floor và budget riêng, không claim source complete.

Viết source/regression/technical cả nhóm trước một incremental Debug build cho
file-store tests/probe, updater và source tests. Unit kiểm no mutation/sync,
mixed formats/retention/all-bindings, raw hash/refs/reset, actual corruption/
missing/unknown/temp/old-cache, clock deadline/cancel/admission và mid-read change.
Chạy file-store/reset suite, source subset và process file-store/updater/gateway
trực tiếp bị ảnh hưởng. Lỗi cụ thể mới rebuild/rerun subset. ASan/TSan/full Debug/
Release/ARM/QEMU gom CP2 sau owner/wire integration; không thêm matrix ở CP1 này.
Giữ QEMU256MiB/hai Ethernet WAN-LAN, tunnel/board để sau, không commit/push/CI.

CP1 đầu build đạt86,223s; file-store128 cases có15 lỗi mới cùng fail sớm trước
metadata vì read(owner.lock) bị DurableFiles cố ý từ chối invalid_path. Giữ log/
snapshot ba8e, chưa chạy source/process sau failure. Sửa đúng inspector dùng
check_root cho pinned lock identity và directory entry size0 trước/sau để chứng
minh empty lock, không đọc reserved lock hoặc mở rộng quyền adapter. Bổ sung case
nonempty lock bị reject. Rebuild library/test và link consumers bị ảnh hưởng,
chạy tiếp cùng nhóm, không mở sanitizer/full/ARM mới.

## CP1 đã chốt

[Verification](../../build/evidence/ota-c4c1-config-inventory/verification.json)
chốt561 inputs SHA3642ab88afcae9058276811b1f280451e4fcccbc72eed2c44458c017abb9c415.
Rebuild affected14,690s, file-store/reset/inventory129 (28 inventory)+source12 và
ba process file-store/updater/gateway đạt, source/binary/flags/descriptors audit
khớp. R1 failed source/log giữ riêng, r2 sửa đúng inspector/test không adapter.
Không sanitizer/ARM/full/guest mới, các jobs/collector terminal và freeze nhả.
Gateway chỉ regression existing capture, actual inventory chưa qua owner/IPC.

Handoff kế tiếp phải giải quyết đúng mixed actual versions **và known absence**:
reset record/protocol có thể chưa tồn tại dù software hỗ trợ ghi nó. Không thêm
fact version1 giả hoặc bỏ writer contract khỏi kiểm tra để nhận compatible.
Chọn typed observed range/absent với completeness proof từ actual owner, negotiate
feature riêng, giữ old catalog semantic, một client/queue/credits và wire budget.
Sau đó protected target/installed current-fallback, startup/retention/pins/prepare
và U3D vẫn thuộc objective active, không đóng scope tại pure inventory metadata.
