# OTA U2.2: confirmation owner và UpdateBackend

Ngày30/11/2026, tiếp tục tự động theo mục tiêu active và ủy quyền của người dùng. U1 health gate và U2.1 journal đã có evidence. Mục tiêu kế tiếp là nối chúng thành đường confirmation có recovery và thử bằng Backend cách ly; sau đó nối health service thật và QEMU256MiB/hai Ethernet WAN/LAN. Không nhận test backend là boot A/B thật; tunnel/board tiếp tục hoãn.

## A. Owner và contract Backend

- Tạo `libs/update/include/sbk_edge/update/backend.hpp`, `confirmation_owner.hpp`, `src/confirmation_owner.cpp` và unit/fault tests. Trusted UpdateBackend inspect trả current boot/trial/slot/release/hardware/config/data context và receipt; confirm nhận expected binding, operation ID và monotonic deadline, phải kiểm lại context/deadline ngay trước effect. Đây không là input authority từ Web hoặc bool do remote gửi.
- Confirmation owner một serial install owner, clock/ID/backend adapter injected. Journal open missing/corrupt không tự bootstrap job đang pending; bootstrap chỉ qua fresh admitted trial tường minh. Tạo gate mới với origin từ journal; không lưu lại eligibility. Observe/tick không rewrite journal mỗi heartbeat.
- Khi eligible, inspect context, persist confirm_intent, rồi evaluate lại clock/proof sau I/O trước Backend confirm. U1 assessment thêm valid-until bound từ report age/gap/job deadline để Backend không dùng permit hết hạn. Không gọi Backend nếu intent commit indeterminate, binding đổi, health hết hạn hoặc suspend.
- Sau confirm/lost ACK/crash, query exact context và receipt; chỉ ghi confirmed khi Backend chứng minh effect. Retry idempotent theo job+boot+operation; không replay mù side effect từ intent. Rollback có intent riêng và chỉ ghi rolled_back khi đã đối chiếu fallback boot cùng data/profile pairing; accepted/requested chưa là reboot/rollback hoàn tất.
- Phân biệt process restart (giữ origin/deadline) với boot trial attempt mới do Backend/bootloader admit. Journal U2.1 cố ý chặn thay binding/boot của job active; nếu triển khai retry boot cùng job, cần API explicit nhận context đã admit, attempt tăng hữu hạn và boot ID mới, giữ release/hardware/data pairing. Không dùng begin thông thường hoặc initialize để xóa intent cũ/đổi deadline. Lost ACK qua reboot cần Backend receipt/context đáng tin, không suy boot hiện tại là bằng chứng confirm boot trước.
- CMake/technical/SESSION đi cùng. CP0 unit gate→journal→backend, exact-once/reconcile, no-space/rename/sync fault, clock advances during I/O, wrong boot/release/data and stale health; ASan/UBSan subset. TSan khi có worker/shared state mới. Không thay schema journal chỉ để ghi heartbeat.

## B. Health service boundary và QEMU

Tạo development harness/adapter lấy health từ supervisor thật, kiểm original sampled age và scope Manager/Runtime/Connector, giữ generation/PID/time binding. Poll trùng snapshot không tạo sequence/progress mới. Binding hardware/config/data phải từ trusted prepare/Backend context; nếu reporter chưa đủ field thì bổ sung typed scope và regression, không hash chuỗi diagnostic tùy ý hoặc mặc định true. Phase này phải có component→service evidence, không chỉ typed proof giả.

Test Backend chỉ ghi file thường/disk image trong root thử riêng, có explicit lab admission; chưa gọi RAUC hoặc ghi partition host. Kiểm healthy probation, invalid time/fallback/stall thu hồi eligibility, service/owner restart, intent lost-ACK, reboot và context mismatch. Root/provisioning quyền riêng và budget RAM giữ theo composition; ghi riêng mock/file-backend kết quả với real A/B.

Khi nối service thì CP2 full Debug một lần, sanitizer boundary subset và ARM64/package/QEMU2boot; không full matrix ở mỗi vòng A. Sau U2.2, thực hiện signed bundle/compatible admission và RAUC adapter/boot pipeline theo RL08/RL01/RL02, rồi migration/rollback pairing RL09; không mở production install khi các gate đó chưa đạt.

## Đầu ra và tương thích

Owner/backend contract, technical, fault evidence và SESSION; U1 chỉ thêm expiry metadata, journal v1 giữ meaning/cursor. Các thay đổi stdout health typed scope ở B phải cập nhật supervisor/parser/fixture cùng đợt, giữ consumer chưa opt-in. Không đổi raw Modbus/IEC104/control mapping. Không có release signing private key trên gateway, không tự commit/push source mới.

## Chi tiết A trước triển khai

Backend observation có original sampled monotonic timestamp, current boot ID, admitted binding/policy/origin/max-attempts, phase trial/confirm_pending/confirmed/rollback_pending/rolled_back và operation receipt. Default unavailable/unadmitted; observation phải được lấy trong deadline inspect hiện tại. Receipt giữ original trial binding; Backend chịu trách nhiệm chứng minh image/data/profile đang chạy, kể cả sau reboot. Rolled-back receipt cần boot mới; accepted/requested không tự thành rolled_back. Interface inspect/confirm/request_rollback/ID source nhận UpdateWindow có clock/cancel/deadline/BOOTTIME guard.

Owner dùng retry backoff và giới hạn dispatch mỗi phiên, giữ operation ID qua retry. Journal thiếu không tự bootstrap khi resume; enroll mới tường minh chỉ sau Backend admitted trial. next_attempt là API riêng ở journal/owner, chỉ trial/confirm_intent, cùng job/release/slot/hardware/config/data, attempt đúng+1 và boot ID khác; policy/origin mới chỉ được owner admit qua Backend, không dùng begin để reset job. Rejected health/deadline có thể yêu cầu rollback khi Backend xác nhận fallback policy; pending confirm phải chờ resolve, không ghi đè bằng rollback mù.

Triển khai A theo unit/fault trước, sau đó B service adapter và CP2/QEMU. Hoàn tất A không được ghi toàn U2.2 hoặc actual supervisor/RAUC đã pass.

## Checkpoint A (01/12/2026)

Owner/backend interface hoàn tất CP0/CP1: Debug63/63 (50 OTA,13 DurableFiles), ASan/UBSan50/50 halt-on-error, ARM64 Release update_state build đạt. Hai regression trước sửa tái hiện pending bị đổi thành waiting_health và rollback đến trong backoff bị rơi; source cuối đã sửa. Evidence `build/evidence/ota-u22-confirmation-owner/`. Chưa có actual-service adapter, QEMU OTA hoặc RAUC/real A/B; phần B còn mở.

## B1 trước triển khai (01/12/2026)

Mục tiêu nối nguồn health thật tới typed TrialHealthProof, trước executable/file Backend ở B2. Phạm vi: reporter Manager/Runtime/Connector, supervisor snapshot/parser, `libs/update` development adapter và regression, technical/SESSION. Manager bổ sung hardware SHA256 và site config epoch/generation/revision; Runtime bổ sung hardware SHA256; Connector bổ sung archive schema/station identity/common address/profile từ owner đã mở DB. Supervisor xuất producer sequence và instance identity mỗi lần khởi động; thêm field tùy chọn, không đổi wire IPC/config store/archive layout.

Adapter nhận snapshot supervisor qua kênh local tin cậy trong composition lab, giới hạn bytes/depth/keys/type, không coi JSON người gọi là quyền admit OTA. Binding hardware/config/data expected do Backend đã prepare cung cấp. Config digest v1 là SHA256 của typed site+polling version tuple; data digest v1 của schema+station identity/common address+profile. Đây chỉ phủ các owner hiện có trong lab, chưa là migration catalog production. Đối chiếu hardware Manager/Runtime, config Manager/Runtime/Connector và time Manager/Connector. Graph gồm instance/PID/typed scope, không tách/hash diagnostic generation string.

Giữ timestamp min từ ba producer và sequence riêng của từng producer. Poll trùng không tạo tiến triển; thiếu/stale/invalid/maintenance/degraded phải thu hồi probation; process/scope đổi phải probation lại. Replay sequence trong cùng producer không được làm mới age. CP0 parser/TTL/duplicate/scope/restart regression, CP1 service health process + sanitizer parser subset. B1 pass chưa là toàn B/QEMU OTA pass. B2 tiếp nối lab executable/file Backend, native fault và package/QEMU256MiB hai Ethernet, sau đó CP2 full Debug một lần.

## B2 dự kiến sau B1

Tạo executable `sbk-edge-update-lab` chỉ development và yêu cầu lựa chọn file Backend tường minh. Journal root và Backend root riêng, file thường0700/0600 qua DurableFiles/lock/fsync; Backend receipt độc lập journal, không suy confirm từ intent. Lab admission được trusted fixture prepare trước job, giữ expected job/release/hardware/config/data/boot/policy/origin; inspect/action phải đối chiếu lease và context hiện tại. Không gọi RAUC/bootloader, không block device; backend file là mô hình effect có receipt, không là real mark-good.

Luồng health qua anonymous pipe từ composition/harness tin cậy, payload bounded, timer tick deadline/backoff, không mở updater Web/socket mới hoặc cấp quyền đọc Manager/Connector secret. Kiểm updater chạy UID riêng/cap rỗng nếu dùng root fixture; không thêm tài khoản host. Không lấy một status file bất kỳ do user upload để admit production. Command health chỉ mang snapshot, không thay binding/origin.

CP0 process kiểm healthy probation, negative/replay/time/fallback chặn action, lost ACK + owner restart giữ intent/operation/no repeat, missing/corrupt journal fail closed, effect receipt trước confirmed; rollback chỉ requested và receipt sau boot khác. CP2 đóng gói development binary và fixture riêng, chạy QEMU256MiB/hai Ethernet hai boot với cùng data disk; bootID khác và receipt/revision/idempotence được đối chiếu, giữ phép đo RAM/không swap/OOM và WAN deny/LAN permit. Bài lab không reset config đang pending để làm vừa expected binding. Config apply/reset/restart trong harness cần trial mới/admission tương ứng hoặc phải bị chặn. Chốt full Debug một lần ở integration, sanitizer boundary subset, compile/package ARM64; không chạy lại full matrix mỗi vòng B2 nhỏ. Technical/evidence/SESSION cùng checkpoint, chưa tự commit/push.

## Checkpoint B1 CP0/CP1 (01/12/2026)

Đã có typed reporter/supervisor projection và C++ adapter, [technical](ota-service-health.md). Debug12 unit+1 contract **13/13**, ASan/UBSan unit **12/12** halt-on-error. Actual-service gateway process source cuối đạt **1/1,82,24 giây** với UID riêng, typed digests đối chiếu độc lập, time expiry/invalid, SIGSTOP Manager/Runtime, config fallback, process restart và hai reset. Review regression trước sửa tái hiện **2/2** lỗi bỏ qua check false mới và nhận scope chưa hỗ trợ; sau sửa tất cả đạt. ARM64 Release adapter+Manager/Runtime/Connector compile đạt. Evidence `build/evidence/ota-u22-service-health/`; CP1 không lặp full Debug/matrix. Chưa QEMU/package/owner-file Backend integration, chưa CI mới. B2 tiếp tục tự động, không chốt toàn U2.2.

## B2 chi tiết triển khai

Backend file development có ledger/checksum riêng (`backend.json`/`backend.next`), không tái dùng owner journal như bằng chứng effect. Admission typed/fingerprint bất biến từ fixture tin cậy; record phase trial/confirmed/rollback_pending/rolled_back, operation và receipt boot. Check lease + fresh platform-context callback ngay trước rename marker (effect mô hình), sync directory rồi mới công bố receipt; lỗi publication fence tới reconcile. Missing/corrupt/foreign/replay trong phiên không tự bootstrap. Confirm idempotent full binding+operation, rollback chỉ requested; complete-rollback cần boot mới và fallback context đã admit. Chưa có boot-attempt retry trong Backend file, max_attempts khai báo bằng attempt hiện tại; owner contract retry boot đã unit test ở A.

Source dự kiến: `libs/update/{include/sbk_edge/update/development/file_backend.hpp,src/file_backend.cpp}`, tests/unit/update/file_backend_test.cpp, development app `apps/update-agent/{CMakeLists.txt,lab_main.cpp}` và helper integration/QEMU runner/package. Không đổi journal v1/IPC/protocol/control. Codec admission development riêng bounded/closed/duplicate-key guard; private file do fixture tạo, không nhận qua Web. Updater dùng clock/bootID thật read-only, bounded stdin health pipe/timer, entropy ID và bounded stdout. Exit-after-effect fault chỉ có ở executable lab tường minh để tái hiện ACK mất; không dùng trong production.

Test thực hiện tuần tự Backend CP0 → process native có UID riêng/health thật → sanitizer boundary → package ARM64/QEMU2boot → full Debug CP2 một lần. Kiểm exact-once marker/revision, lease hết trong file I/O, no-space/fsync/rename/foreign record, health negative/replay/context changed, EOF/process restart, lost ACK và receipt qua reboot. Không ghi/format partition, không đổi clock/mạng host, không tự commit/push.

CI cùng scope: thêm build updater và gateway-update-process vào root integration gate time service ở `.github/workflows/native.yml`/README; unit/process synthetic vào CTest mặc định. Check syntax local, không nhận hosted pass khi chưa push. Full Debug CP2 tái dùng14 ca Backend/process synthetic và1 actual gateway vừa pass source cuối, chạy remainder bằng exclude tên chính xác rồi hợp nhất registration/results; không lặp100 giây actual gateway chỉ để đổi nhãn checkpoint.

Review QEMU r1: boot đầu đạt, boot2 tới lan_restored rồi verify quyền đọc `/proc/None/status`. Callback WAN/LAN đã chủ động finish net-agent, LAN gate dừng Connector trong khoảng updater restart/receipt check. Kế hoạch sửa sau khi job source freeze kết thúc: chỉ nhánh OTA reboot trong gateway_boot_test.py khôi phục net-agent/LAN bằng callback network_ready có sẵn, chờ applied/Connector ready+candidate rồi chạy updater; đóng network owner ở teardown cho cả hai boot OTA. Giữ nguyên callback/gates của mode cũ và không bỏ verify PID/quyền. Không đổi C++; dùng native full Debug baseline đã chạy, QEMU r2 kiểm nhánh fixture mới thay vì lặp full matrix.

## Checkpoint B2 CP2 (01/12/2026)

Đã verify confirmation development theo [technical/evidence](ota-file-backend.md#chốt-cp2-confirmation-development): native1018 pass/1 optional VPN skip trên1019, Backend13+process7 scenario Debug/ASan, ARM64 package/ABI và QEMU r3 **2boot19pha**. r2 hủy để thêm wait Connector stopped trước network restart, r3 dùng fixture cuối và pass. Same operation/Backend2/journal3 qua reboot, owner resume zero confirm dispatch. Min sampled MemAvailable101748KiB/max updaterPSS1984KiB;263 input rows+87 dependency package rows và2 tarball khớp; scratch cleanup ghi riêng. Full Debug baseline trước Python-only QEMU fixture correction, C++ giữ nguyên; process7 scenario cuối được thay vào aggregation.

Scope confirmation/file model chốt, không có RAUC/install/actual A/B hoặc positive QEMU rollback; rollback request/same-boot rejection/restart có process, new-boot fallback chỉ unit context model. Tất cả gate production còn mở ở [U3 plan](ota-release-admission-plan.md), không định nghĩa file marker là đích cuối. Chưa commit/push/CI mới. Mục tiêu P0 tiếp tục active, tự động triển khai U3 sau checkpoint này.
