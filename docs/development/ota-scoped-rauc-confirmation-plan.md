# C2B2: Root RAUC owner nhận original confirmation scope

Ngày02/12/2026, tự duyệt theo ủy quyền P0, trước thay đổi source. C2B1 đã có
main/backend channel và native evidence; actual Root owner/RAUC còn phải nối.

## Nhóm triển khai hiện hành

1. Bỏ việc renew window ở đường writer mới: prewarm Instance rồi truyền nguyên
   issued/deadline/suspend/binding/operation từ main. V4 intent/receipt gắn full
   canonical confirm request, native admission digest và health proof scope.
   Readback/reconcile giữ đúng scope; ACK không là receipt. Version2/3 không đổi.
2. Scoped Mark-good hỗ trợ A/B, reset đúng counter của slot đang chạy và giữ
   BOOT_ORDER hiện hành. Không để Mark-good A vô tình hủy activation B. Callback
   Root native source/health được kiểm lại sau journal fsync, sát grant cho guard;
   requester pidfd là updater gốc, không thay bằng helper RAUC khi ghi.
3. Root engine riêng trong LAB kiểm raw current/fallback image, paired kernel/
   process files, native boot và protected Supervisor/config-data context. Nó
   nhận request qua Root launcher relay, giữ một owner lease, prewarm RAUC, rồi
   gọi scoped path. Relay phải pin actual main PID/credentials/session; Root
   engine độc lập kiểm main image/birth/ns/pidfd và nguồn health tại grant.
   Root relay không là install authority thứ hai hoặc tự ghi NOR.
4. Nối composition thay main file model bằng channel sau handoff owner tuần tự;
   giữ kiểm live catalog/persistent pair trước handoff. Không chạy hai updater
   như bằng chứng four-service. Initial A activation đi trước health confirmation;
   B/cold/fallback không dùng bare probation helper để xác nhận nữa. Root journal
   và main journal có giới hạn retention; pending effect không được GC như success.

Files dự kiến: tests/lab boot_effect_record/support/recovery và rauc_effect_instance;
new Root engine/support, coordinator relay; tests/CMake, unit/process fixtures,
QEMU runner/package/verifier khi composition sẵn; technical/checkpoint/SESSION.
Không dependency mới, không thay config/IEC104 schema, file mode hoặc wire v1.
Protected native main InstalledCatalog/install admission và reciprocal/data-reader
rollback vẫn C2/C3; tunnel/board/host block writes/commit/push không thuộc scope.

## Checkpoint và giới hạn bằng chứng

Gom writer/record changes rồi native focused unit/contract build; ARM compile một
nhóm, ASan/UBSan subset khi có boundary cần kiểm. Nhóm Root engine và composition
chạy QEMU256MiB/hai NIC, health negative/lost reply/repeated cold boots, raw audit.
Không full matrix từng edit, không báo compiled writer là actual NOR pass.

Các checkpoint có thể chốt từng nhóm nhưng không thay tiêu chí toàn C2B2/3.
Wire guard v3 hiện theo requester pidfd và original window; cancellation sau khi
grant đã gửi còn cần chứng minh/khóa sát first erase trong C3, không coi callback
trước grant là đã giải quyết toàn bộ cancel/powercut race. Không nới window500ms
thành5s, không dùng caller JSON như native admission hoặc shared-data compatibility.

## Trạng thái sau C2B2A và cách nối engine tiếp theo

Writer/record/requester checks đã có [checkpoint](ota-scoped-rauc-confirmation-checkpoint.md)
native/ARM và ASan subset; nhóm3/4 chưa triển khai, actual dispatch/grant vẫn false.

Root engine LAB sẽ preflight full A/B device hash, paired kernel/actual service
files, native boot, hardware profile và protected startup/publication trước khi
phát admission. Việc hash chậm xảy ra trước original confirmation window; giữ
lease/pin đúng nguồn và recapture native boot/file/context/liveness tại grant,
không renew timestamp trên proof cũ. Check actual main executable riêng với
manifest updater: system.self của Root engine không phải executable updater,
không dùng convenience match_current để nhận nhầm hai process.

Kênh C2B1 pin Root creator PID và từng sender. Nếu Python coordinator tạo
socketpair, nó phải làm relay Root gửi response; C++ worker không được gửi trực
tiếp từ PID khác trên endpoint rồi bỏ check credentials cho qua. Relay chỉ
chuyển bounded request/response, native worker giữ một effect lease và kiểm
actual main PID/birth/pidfd/UID/GID/cap/NNP/executable/namespaces độc lập. Có thể
thay bằng launcher C++ tạo pair và spawn main; không trộn hai mô hình identity.

Handoff ban đầu tuần tự: kiểm catalog/persistent pair với file-mode updater,
đóng updater đó, hoàn tất install/activation owner cũ rồi mới khởi động Root
confirmation owner và main mode mới. Ba service còn sống; không thêm updater
thứ hai để giữ nhãn four-service. Initial A có thể confirm sau activation B
vì scoped state giữ BOOT_ORDER B A/B counter1. B/cold/fallback đi qua health
engine, không gọi helper bare-probation để xác nhận trước main health gate.

Root admission/receipt phải durable, cùng binding qua restart trong boot; reboot
tạo fresh job cho boot mới. Bounded retention không được GC pending effect hoặc
record còn được NOR marker tham chiếu. C2B3 dùng fault service thực và nhiều boot
hơn counter, raw readback/journal/config audit. Mixed-version rollback cần reader
cho v4 ở cả current/fallback, không suy khả năng đó từ reader v2/v3.
