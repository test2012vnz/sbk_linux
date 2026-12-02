# C4C2 — inventory thực từ owner qua IPC tới updater

Ngày01/12/2026, tự duyệt theo quyền tự động P0 active trước source. Kế tiếp
[C4C1](ota-config-inventory.md), giữ whole P0/OTA objective, RAM256MiB/two NIC,
tunnel/board/commit-push để sau. Không có job source freeze đang chạy khi lập plan.

## Mục tiêu và nhóm source

Nối actual read-only inventory trên đúng worker primary/polling/time, qua một
Manager session tới updater. Không gọi filesystem từ socket thread, không mở
store writer khác. Gom compact summary, observed ranges/known absence, owner,
wire negotiation, updater projection và regression/technical trước build/test.

File/component: storage_inventory.hpp + storage source/tests/CMake; Manager
config_catalog/pool, ConfigOwner/OwnerRequest, PollingConfigOwner, TimePolicyStore/
TimeOwner và config_catalog_ipc/config_ipc_lab; Manager proto/types/codec/wire
pre-scan/client/server/projection/descriptor fixture; update storage_readers,
manager_catalog/source_catalog/lab formatter; unit storage/update/manager/IPC,
gateway oracle và technical/SESSION. Giữ variant indices/tags58/59 cũ.

## Contract trước triển khai

1. Compact metadata giữ actual inventory hash, binding/generation counts, begin/
   sample/original expiry và sorted format IDs với optional observed min/max.
   Không instance đã được actual scan xác nhận (reset record/protocol) là known
   absence, không version0/1 giả hoặc missing proof. Đọc mọi retained generation
   để gộp đủ min/max; chỉ hợp lệ vì release reader ranges contiguous. Bounded
   tối đa16 contract IDs; future/unrepresentable schema version trả unavailable,
   không truncate hoặc bỏ format. No payload/actor/secret. Generic storage hard
   caps và deployed retention4 giữ nguyên.
2. StoredFormat C++ thêm optional observed range và known_absent, exclusive với
   exact version hiện hữu; legacy exact inputs giữ semantic. Assessment kiểm
   cả endpoints actual range; absence chỉ bỏ actual-instance check, vẫn kiểm
   writer floors của candidate/current/fallback và missing contract/declaration.
   Observed input cap16; signed release storage_support v1 cap8 giữ, actual hơn
   tám contracts vẫn bị thiếu declaration chặn cho tới release format phù hợp.
3. Append bool storage_inventory vào GetConfigCatalog C++ và optional request
   tag3; optional ConfigCatalog reply tag11 compact inventory. Khi false/absent
   encoder không phát fields mới, old golden bytes giữ. Feature mới
   `manager.config.storage-inventory.v1`, opt-in offer/enable defaultfalse, role
   catalog_reader hiện hữu. Reply có inventory phải đòi feature này; request có
   flag phải được chọn feature, time source vẫn cần managed time support. Old
   peers không nhận extension không thương lượng. Proto descriptor đổi có chủ
   đích, Runtime descriptor giữ. Không tăng 4096-byte catalog envelope cap/global
   limits/HWM/connections; oversized complete reply trả resource_limit, không
   partial/truncate. Pre-scan strict nested/duplicates/count/string trước alloc.
4. Cùng queue/sequence/pool8 samples mỗi owner, sample có optional summary, không
   thêm thread/context/listener/credit pool. Opt-in actual read chịu original
   deadline/stop/lease/reset/CAS và worker clock; storage failure cập nhật readiness
   đúng, không publish cached authoritative data. Request flag ngoài inspect action
   bị reject. Old metadata-only capture giữ hành vi và không tự đổi thành disk I/O.
5. Catalog adapter truyền flag tới worker, kiểm response flag/presence, original
   begin/sample/expiry/correlation/provenance, không refresh từ socket. Client
   requirements.storage_inventory opt-in; unified updater bắt buộc nó cho ba
   config owners qua cùng bốn remote captures/deadline tổng500ms, không query
   metadata rồi mở thêm session/query toàn kho lần hai. Standalone old modes giữ.
6. Source projection dùng actual contract ranges/absence khi available, không
   derive operations/reset/binding/retained từ active format. Report phân biệt
   config control/retained inventory đã có với catalog_complete/persisted startup/
   protected target/installed-state chưa đủ; install_authority luôn false.

## Checkpoint và tương thích

Viết toàn nhóm trước incremental Debug affected targets. Unit: summary mixed1/2,
absent vs unknown, unsupported/count/bounds, reader floor fallback narrow range,
old exact input/golden, owner worker/cancel/lease/reset/corrupt/missing/credit,
strict wire/feature/role/correlation/expiry/byte cap. Integration actual unified
gateway đối chiếu formats/known absence/hash theo file roots, reuse one client,
restart/lost ACK, missing/stalled sources no partial success. Descriptor regenerate
bằng lệnh repo và kiểm golden; không đổi dependency/toolchain/persistent formats.
Lỗi cụ thể mới rebuild subset. Sanitizer parser/ownership, full Debug/Release và
ARM/QEMU gom CP2 sau nhóm wire/target ổn định, không matrix từng bước con.

Feature-gated wire additive, C++ consumers rebuild; không migration. Compact
summary không thay full inventory/pins hoặc persisted startup verification.
Required protected platform/actual ABI/layout/boot, signed installed current và
fallback/conformance, startup policy, maintenance/pins/prepare/admission và U3D
inactive install/trial/rollback tiếp tục, không nhận metadata pass là đóng OTA.

CP1 đầu: source562 SHA95468c2c83ff7eae56743e233e1a135305315057f8eb8ba1a087af30d97f22a5,
build cả nhóm294,881s đạt; tám nhóm store/readers/source/primary/polling/time/
primary-polling adapter/time adapter đạt. Manager wire91/92 đạt, một legacy test
vẫn gắn unknown varint vào request tag3 vừa được định nghĩa. Sửa test request
unknown sang4 và reply unknown sang12 (11 nay là nested inventory), giữ kiểm strict
unknown thực sự thay vì chỉ nhận wrong wire type. Không đổi product/descriptor.
Rebuild riêng manager-config-tests, rerun wire group; reuse tám nhóm còn nguyên
inputs/binary, rồi chạy client/process/gateway chưa chạy. Không full rebuild/matrix.

## Review bổ sung trước chốt: composite inventory/time feature gate

R2 đạt447 unit/seven process và descriptor strip-reproduction, source562 SHA2aa05d.
Collector ban đầu quên synthetic proto3-optional oneofs; sửa đúng evidence parser
và đối chiếu old SHA đạt, không source/test rerun cho lỗi collector.

Review server phát hiện Access hiện chỉ giữ một required feature. Với actual
time-policy inventory, client C++ kiểm cả hai nhưng raw peer có thể chỉ negotiate
storage-inventory rồi request owner3. Bổ sung Access secondary feature cho query
time-policy+inventory, kiểm độc lập ở server trước handler và trước reply khi
handler trả inventory owner3; không coi client preflight là boundary. Role64,
cap4096/deadline/session/proto/descriptor giữ. Unit raw peer kiểm missing-time
negative và fully-negotiated positive; regression forced owner3 reply còn phải
chịu time feature gate. Scope source server.cpp, manager_config_catalog_test.cpp
và technical/evidence. Rebuild affected wire/client/Manager executables theo nhóm,
rerun wire/client và gateway (binary Manager mới), reuse owner/storage results
không đổi. Không full Debug/sanitizer/ARM lại cho sửa gate này.

R3 build28,514s đạt, wire93/94 đạt; composite negative/reply gate chạy được nhưng
test positive dùng lại raw peer để gửi Hello với capabilities khác, vi phạm session
immutable và helper encode reject expected_server trên Hello. Sửa positive dùng
peer/session mới negotiate đủ hai capabilities từ đầu, giữ product/session policy.
Rebuild test target thôi, sau đó wire/client/gateway đang thiếu; không chạy lại
store/owner hoặc thay window để che fixture lỗi. Giữ R3 failure riêng.

R4 wire94/client24 đạt; gateway thất bại ở catalog.healthy ngay sau Connector
SIGCONT, returned unavailable sau window8s. Trước đó actual inventory/enrolled và
Manager recovery đạt; chưa có evidence nói lỗi thuộc source nào hoặc composite
gate. Bổ sung diagnostic chỉ tại lỗi trong gateway_update.py: snapshot metadata
service health và actual archive_stats/catalog publisher status, không payload/
secret hoặc kéo dài timeout/retry. Không sửa product/clock/cap/publisher khi chưa
có root cause. Rerun gateway-only trên same binaries, giữ failed log. Chạy relink/
adapter tests liên quan server mới khi chốt reuse; không full matrix.

## Kết quả nhóm và việc tiếp theo

[Final verification](../../build/evidence/ota-c4c2-inventory-ipc/verification.json)
chốt562 inputs SHA09a8b26471fd3e8d502b26e2687bcca111938497b4beaac0dd29ecbcdfc4ea01.
449 unit theo mười nhóm đạt với reuse ghi rõ snapshot; final wire94/client24 và
ba adapter/owner groups41 đã kiểm gate cuối. R5 gateway101,990s đạt same app
binaries với failure-only diagnostic; sáu legacy process r2 giữ riêng. Descriptor
strip extension+synthetic optional oneofs tái tạo old SHA, Runtime unchanged.
Các jobs/collectors terminal, không full/sanitizer/ARM/guest/CI/commit mới.

CP1 chức năng có evidence; **CP2 recovery reliability vẫn mở**: R4 sau Connector
SIGCONT trả unavailable trong8s, R5 pass chưa chứng minh nguyên nhân hoặc fix.
Đợt CP2 cần dùng diagnostic mới, xác định failing source/publisher/worker/session
nếu tái hiện, regression theo cause thực trước sửa; không nới timeout mặc định.
Gom cùng protected target và installed current/fallback integration, rồi một mốc
Debug/Release/ASan/TSan theo boundary/ARM/QEMU256MiB hai NIC. Không nhận C4C2 là
complete catalog/admission hoặc real boot A/B; startup/pins/maintenance/prepare/
U3D vẫn nằm trong objective active.
