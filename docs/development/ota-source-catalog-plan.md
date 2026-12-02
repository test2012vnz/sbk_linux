# C4B2 — gom actual storage sources và startup receipts

Ngày01/12/2026. Tự lập/tự duyệt trong quyền tự động hiện có. C4B1 đã terminal và
chốt553 inputs SHAd416f06444a4d65600a35e2edb3f1a023d8486d6151a917692e0da89669ffa37;
không còn job đang giữ source. Đợt này tiếp tục actual target/reader-floor handoff,
không thay mục tiêu P0 bằng metadata model. Theo yêu cầu mới, viết và nối cả nhóm
trước một incremental build/test Debug ở CP1; không ASan/ARM/full Debug cho từng
component con. CP2 gom với protected target/installed-state khi luồng ổn định.

## Mục tiêu và ownership

1. FileTrialBackend xuất actual storage metadata từ ledger đang giữ lock: read-only,
   exact current CAS/checksum/format/root/shape và platform context; không gọi open
   có thể cleanup/sync. Trả raw record SHA, canonical admitted-content SHA đã bind
   trong ledger, revision/phase, sample/deadline≤500ms. Pending temp/foreign older/
   corrupt/lost current/changed context không xuất cached sample; disk fault fence,
   window expiry không được thành data proof. Giữ original clock continuity như
   journal. Không nhận file marker model là real boot/backend admission.
2. Bổ sung startup metadata helper trong libs/config: schema ID/version và SHA256
   raw JSON mà caller đã parse/validate; helper không tự cấp schema validation.
   Manager run-config, Runtime service và Connector emit receipt trong READY từ
   đúng bytes đã đọc, không đọc file lần hai để gán vào parse cũ. Strict integer
   startup schema version; không đưa document body/path/secret vào receipt.
3. Supervisor giữ receipt theo child/PID hiện tại, clear khi launch/restart/exit,
   chỉ expose metadata valid/đúng component vào status. Receipt không tự làm service
   healthy/ready, không refresh thời điểm child sample hoặc trở thành persisted-file
   pin. Legacy READY thiếu receipt vẫn vận hành; actual catalog yêu cầu nguồn này
   sẽ báo thiếu, không giả version1. Cấu hình main đã áp dụng không bao phủ tự động
   mọi file bindings/device-profile/credential/update-platform; persisted startup
   bytes phải revalidate ở target/prepare sau.
4. Thêm updater development source projection/collector. Bắt buộc primary/polling/
   time-policy/archive qua ManagerCatalogClient hiện có một connection, cùng
   original window tổng≤500ms với journal/backend/control re-read; exact boot,
   hardware/provenance/version và deadlines. Chiếu actual document IDs (site/network
   dùng sbk.config.site/sbk.config.network, polling sbk.polling, time sbk.config.time),
   generation/store/control formats theo verified owner contract, không dùng health
   digest thay inventory. Unknown/new documents/formats/missing owner không bị lọc.
   Update.state phải gồm trial journal, LAB backend ledger và admission; re-read
   admission hiện hữu/check exact typed content, hash raw bytes, không rewrite.
5. Nối command local `storage-catalog` vào cùng file-backend updater owner, optional
   --catalog-config FILE chứa version1/hardware/Manager endpoint/keydir. Manager IPC
   luôn require archive+time-policy ở mode này. Startup receipts lấy từ trusted
   local supervisor input, bind supervisor instance/PIDs/ready; thiếu nguồn trả
   unavailable thay partial success. Giữ report catalog_complete:false và
   install_authority:false: protected platform/installed current-fallback, full
   persistent-source policy/lineage/physical pins/maintenance/prepare còn thiếu.
   Không deserialize output thành authority, không giữ raw health JSON/secret.
6. Điều chỉnh golden MODEL physical/startup IDs đang dùng nhãn giả sbk.site và
   sbk.network cho khớp actual owner labels; fixture model/version1.1 vẫn không là
   release image/installed support proof. Chưa có production deployment nên không
   migration disk/IPC hoặc thay legacy fixture v1.0/signature evidence cũ. Storage
   support của update.state trong MODEL cần đủ ledger/admission/journal để kiểm
   việc bỏ quên một updater-owned source.

## File/component

libs/update/{include/sbk_edge/update/development/file_backend.hpp,src/file_backend.cpp};
libs/config/{include/sbk_edge/config/startup_metadata.hpp,src/startup_metadata.cpp,CMakeLists.txt};
apps/manager/config_ipc_lab.cpp, apps/runtime/managed_main.cpp, apps/connector/main.cpp;
packaging/service/sbk-edge-supervisor.py; apps/update-agent/{lab_main.cpp,CMakeLists.txt,
source_catalog.cpp,include/sbk_edge/update/development/source_catalog.hpp};
tests/CMakeLists.txt, unit config/update/source/Backend tests, integration service/
updater/Manager catalog/actual gateway fixtures cần cho luồng mới;
tests/fixtures/update/release-storage-v1.json và storage_readers_test.cpp cho IDs;
technical/source-catalog, startup/service/OTA docs, SESSION/evidence trong cùng đợt.
Đọc chính xác các seam/test trước sửa; bổ sung scope cụ thể trước thay đường IPC
hoặc production platform nếu phát sinh (hiện không dự kiến đổi proto/descriptor).

## Checkpoint và tương thích

Viết source/test/technical của cả nhóm rồi incremental build Debug một lần cho
targets bị ảnh hưởng, chạy unit projection/Backend/startup helper cùng process
startup/supervisor/updater/actual catalog. Review và sửa lỗi cần rebuild subset;
không lặp full matrix sau mỗi file. Native full Debug/Release/ARM/QEMU và sanitizer
để mốc CP2 tích hợp target; không nhận C4B1 guest cũ là source mới guest pass.

Cases: raw hash/whitespace, wrong label/version/type/duplicate/missing/extra source,
generation/store formats, context/CAS/reset/restart/expiry/cancel/clock discontinuity,
old ledger/missing/corrupt/temp/unknown root không cleanup, startup receipt gắn PID
và clear restart, legacy missing receipt không tạo proof, original deadline không
renew, updater identity/quyền tách các service vẫn giữ. Config giữ file, không thêm
thread/context/listener riêng hoặc thay RAM256MiB/two NIC/cap4 retention. Không
commit/push/CI/board/tunnel, không host block device hoặc giả actual A/B đã có.

## Gate còn mở sau nhóm source

Protected update-platform và actual ABI/boot/layout, signed installed current và
fallback cùng conformance của binary/image, full required startup/storage policy,
stable updater lineage, retained reader floors/cap4/pins/maintenance/COW prepare,
signature+job binding và U3D inactive-slot install/boot trial/confirm/rollback.
Main startup receipts chỉ là nguồn thực đầu tiên, không là toàn startup inventory.

Chi tiết sau đọc FileConfigStore: catalog hiện chỉ có active generation/store
metadata và document schemas. `operations.json` có thể còn version1 dù writer
store3 ghi2; retained generation có thể khác active. Không suy exact control/
retained formats từ store version hoặc gọi verify_current vì nó có thể reconcile
reset temp. Projection đợt này chỉ xuất **exact facts đã có source** (generation/
store/documents, archive lineage, journal/backend/admission), ghi rõ chưa có toàn
control/retained inventory và luôn catalog_complete:false. C4C/prepare phải bổ sung
owner read-only inventory/floor của bindings/journal/reset/retained trước assessment
shared-storage hoàn chỉnh; không bỏ các contract còn thiếu để nhận compatible.

Collector cần dùng lại clock policy ngoài libs/update, không include private
clock_support.hpp hoặc tự copy phép kiểm. Bổ sung UpdateWindow::contains(ClockPair)
trong backend.hpp/.cpp, sample/live delegate cùng validation; giữ recheck stop
trước/sau callback và deadline absolute. Đây là additive API trong cùng nhóm,
kiểm bằng source-collector/window regression ở checkpoint chung.

Golden MODEL thêm hai backend/admission formats và hai updater startup declarations
(vẫn giữ update-platform design declaration), startup tổng6. tools/ota/test-native-
release-verifier.py chỉ cập nhật assertion đếm6 cho bundle MODEL mới khi script được
chạy ở checkpoint sau; không chạy lại signed16 ngay chỉ vì đổi fixture/đếm. Actual
signed C4A bundle cũ vẫn là raw bytes/schema declarations4 đã ký, không đổi/xóa.

CP1 r2 unit124 đạt; process6/8 đạt, hai lỗi được giữ logs: fixture mới dùng all()
trên services rỗng nên wait trả sớm/KeyError; collector dùng min child health sample
với cửa sổ metadata500ms trong khi service health phát1s, các sample không cần đồng
pha nên sai nguồn freshness. Sửa đúng phạm vi Supervisor/source/fixture trước rerun:
status thêm original `sampled_ms` tại publish của Supervisor registry; startup
inventory giữ timestamp này, không sửa/refresh timestamp child health. Registry
vẫn bind supervisor/PID/current ready; original worker health/time/cadence/timeout
giữ nguyên. Root sample thiếu/float/future/expired không thành proof. Thêm regression
tách hai loại timestamp, fixture wait đủ3 services. Build lại source target trực
tiếp và rerun failed/affected Supervisor/updater/gateway subset, dùng lại unit và
legacy process có relevant code/input không đổi; không full matrix hoặc nới500ms.

R3 source12 và Supervisor/updater4 process đạt, gateway chuyển từ startup error5
sang Manager error6. Đối chiếu server low-memory sessions_per_principal=1, idle
lease5s: oracle cũ vẫn mở một CatalogClient process trong lúc updater mở client
thứ hai cùng credential. Sửa integration ownership theo mục tiêu một client:
catalog_main.hpp/.cpp xuất read-only formatter dùng chung, file-backend mode thêm
manager-catalog command qua cùng ManagerCatalogClient của collector; gateway_catalog.py
có shared updater transport, không spawn process/socket thứ hai khi unified mode.
Giữ các standalone modes cũ. Backend restart chờ metadata reconnect qua healthy()
bounded8s giữa các capture riêng≤500ms để session cũ hết5s; không nâng cap1, không
renew request hoặc đọc cached success. Thêm unit ManagerCatalogReader chứng minh
client thứ hai bị chặn trên profile256, cùng client đọc tuần tự vẫn đạt. Error DTO
thêm manager_failure metadata để chẩn đoán đúng tầng. Scope bổ sung gồm hai helper
catalog_main, shared gateway client, unit/update/manager_catalog_test.cpp và docs;
IPC/schema/descriptor/limits/role không đổi. Gom incremental affected targets,
regression trực tiếp và gateway case; dùng lại R3 Supervisor results không đổi.

R4 session regression/source12 và legacy/updater4 process đạt, gateway vẫn báo
clock. File-only clock probe ngắn dướiUID21005 so unified/standalone không server
đều expired như dự kiến, chứng minh clock path không lỗi thường trực. Đối chiếu
deployment: catalog identity đã provision groups[21001] để traverse Manager IPC
0750, còn UpdateClient file-mode cũ hardcode groups[] vì trước đó không dùng IPC.
Transport catch-all quy startup exception thành clock_unavailable nên báo clock
không chứng minh clock discontinuity. Sửa đúng test-launch ownership: UpdateClient
nhận optional normalized identity từ provisioner khi unified mode, giữ UID21005/
cap rỗng/NNP và private ACL; default file-only vẫn groups[]. Assert Groups trong
process status. Không sửa clock guard hoặc cho process tự nâng quyền. Probe endpoint
group-restricted trước/sau để kiểm nguyên nhân nhanh; rerun gateway-only, reuse
mọi compiled binary/unit vì lần này chỉ Python fixture identity thay đổi.

## CP1 đã chốt và nhóm kế tiếp

Ngày01/12/2026, [verification](../../build/evidence/ota-c4b2-source-catalog/verification.json)
chốt559 inputs SHA`e66fced809316b0303fb185235b2eaedf77c0c52f66ebd1c2ed2ae0f17ddc288`.
126 unit và tám process/gateway cases liên quan đạt, dùng lại kết quả theo relevant
inputs/binaries còn khớp; không nhận là full current-tree CTest. Native gateway
104,249s kiểm source ở enrolled/process_resumed, shared one-client, actual raw
hash/PID/identity và lost ACK receipt không dispatch lần hai. Default file-only
chạy lại chín Python cases đạt sau thay fixture launch. Các jobs/collector terminal,
freeze nhả; không commit/push/CI hoặc sanitizer/ARM/guest mới.

Tiếp tục gom thành nhóm trước checkpoint: read-only actual FileConfigStore control/
retained inventory và đường handoff tới protected target/installed current-fallback.
Phải khảo sát và lập phạm vi source cụ thể trước sửa, không gọi verify_current có
reconcile làm read-only proof, không suy operations/retained format từ active store.
Gom tối ưu parse startup/context lặp của updater cùng đợt; CP1 incremental Debug
targets/test trực tiếp, CP2 mới sanitizer/full/ARM/QEMU theo boundary đã đổi.
Required source policy, startup persisted inventory, pins/maintenance/prepare và
U3D real inactive install/trial/rollback vẫn còn mở; CP1 này không đóng P0/OTA.
