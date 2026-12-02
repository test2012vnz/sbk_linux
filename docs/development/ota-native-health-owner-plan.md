# C2B2B — actual Root health owner và gateway composition

Ngày02/12/2026, tự duyệt theo ủy quyền P0 trước thay đổi source. C2B1 channel và
C2B2A scoped writer đã có native evidence, chưa có actual main→RAUC grant.

Chọn launcher C++ Root: engine tạo socketpair, spawn actual updater với UID/GID
không đặc quyền và tự gửi response; SO_PEERCRED/SCM_CREDENTIALS giữ đúng Root
creator PID. Python coordinator chỉ giám sát stdout và quản lý scenario, không
giả credential của engine hoặc tạo thêm updater chạy song song.

1. Engine chỉ chạy trong explicit QEMU LAB. Preflight signed-install receipt,
   full A/B device hashes, paired kernel/app files, native boot, actual process
   files/birth/credentials và protected Supervisor/startup/hardware context.
   Hash chậm trước admission/window; giữ một owner lease và pin nguồn. Root gate
   dùng ServiceHealthAdapter/TrialHealthGate riêng, recapture native sources sát
   scoped writer grant. Inspect/receipt phải từ actual native/readback state.
2. Prewarm RAUC trước spawn main. Inherited endpoint, health FIFO và actual
   main PID/pidfd/executable được kiểm; không truyền lease/secret vào main.
   Persist boot admission và v4 receipt, giữ Core journal trong RAM qua process
   restart cùng boot; reboot có fresh job. Giới hạn/retire terminal metadata,
   giữ pending và record còn được NOR marker tham chiếu. Không replay control.
3. Composition kiểm catalog/persistent pair, dừng file-mode updater, kết thúc
   installer/activation owner rồi chạy engine+main channel. Initial A activation
   trước scoped confirm giữ B A/B1. B/cold/fallback không bare-probation confirm.
   Negative dùng service health thật; đọc actual four ELF/UID và memory sau handoff.
4. Package/runner/verifier opt-in, default cũ giữ. Native focused unit/host-denial
   contract, grouped ARM build; QEMU256MiB/hai NIC WAN/LAN actual confirm/fallback,
   cold boot và independent raw journal/config/image audit. Reuse kết quả không
   đổi; không full matrix mỗi edit. Repeated boots/v4 crash/cancel/powercut và full
   main InstalledCatalog/install admission/data-reader rollback còn C2B3/C3.

Files: new tests/lab owner/support, tests/CMake + contract/unit; gateway image
coordinator/helper; trial activation-only path; runner/image package/verifier;
technical/checkpoint/README/SESSION. Không dependency mới, không đổi config/IEC104
schema hoặc channel1/wire guard3. New Root metadata reader phải version rõ; không
coi legacy reader tự hiểu v4, không tự production deploy/board/tunnel/commit/push.

Acceptance của đợt: actual unprivileged main qua channel tới Root owner, đủ hai
health gates mới có actual RAUC Mark-good và raw readback receipt đúng job/boot/
operation/window. Native mock/compiled engine không thay evidence này; nếu chưa
đạt QEMU phải giữ scope pending và tiếp tục, không đóng C2B2 từ source build.

R2 bổ sung diagnostic đã chứng minh Root nhận EOF (0 bytes, không credential),
main chưa ready; chưa chứng minh lỗi credential. Bước điều tra tiếp gồm diagnostic
trong đúng mode boot-confirmation của apps/update-agent/lab_main.cpp: exception
khởi tạo, inspect admission và initial Core phase/reason/journal outcome; Root ghi
request đầu và exit status. Không đổi wire/schema, quyền hoặc deadline. Chạy lại
confirmation-channel process contract trên native cùng owner contract, incremental
ARM/package và QEMU; các lỗi bootstrap vẫn fail closed với exit code cũ.

R3 xác định request inspect đầu đã được Root xác thực/trả lời; main thoát 2 với
update_lab_root. DurableFiles mở mọi ancestor bằng O_RDONLY|O_DIRECTORY, trong
khi launcher tạo hai ancestor Root 0711 không cho UID updater đọc directory.
Sửa layout launcher thành 0755 cho đúng contract hiện có, không sửa platform I/O
hoặc auth. Root identity/error files giữ 0600, Core journal updater-owned 0700.
Đây là /run LAB ephemeral; boot mới tạo lại, không migration persistent schema.
Thêm regression process tái hiện 0711 bị từ chối, rồi 0755 bootstrap được ở UID
không đặc quyền và không dispatch effect. Test channel trực tiếp và owner contract,
ARM incremental, QEMU mới; không full matrix cho thay đổi layout này.
