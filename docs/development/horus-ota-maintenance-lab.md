# Horus r27 · Bảo trì OTA trên eMMC mô phỏng

Fixture ARM64 chạy trong Ubuntu VMware, với bộ factory r27, A2 r27 và
B1 r27/r28 đã ký. Chương trình bảo trì chạy bằng Root trong guest và kiểm
model QEMU, CID eMMC thử, dung lượng 256 MB và đúng mount p8/p9/p10.
Firmware trong hai slot dùng nguyên các binary đã ký. Phạm vi này dành
cho môi trường VMware. Việc đưa cơ chế bảo trì lên Horus thật cần một
entrypoint recovery đã xác thực cho thiết bị đích.

## Thu hồi staging A2 đã hủy

`sbk-horus-ota-maintenance-lab.py clear-cancelled OPERATION JOB SHA256`
giữ khóa dùng chung với Web upload và khóa staging. Owner kiểm cả digest
plan trên p9 và digest canonical trong biên nhận B8 trên p10. Biên nhận
phải terminal, trùng job, operation, reset epoch và reservation; registry
phải hết giữ nguồn. Candidate phải trùng digest, số byte và marker
`cancelled`. Một yêu cầu sai digest bị từ chối trước ghi.

Owner ghi biên nhận cleanup trên p9 trước khi đổi tên `ready` thành
`discarded`. Nếu bị ngắt, lần gọi lại kiểm đúng biên nhận, kiểm identity
và phần payload còn lại rồi tiếp tục dọn. Marker của job bị bỏ sau khi
staging đã trống. B8 tombstone, archive, installed reference và registry
vẫn được giữ để tiếp tục từ chối phát lại việc đã hủy.

Phase `staging-clean` chạy riêng trên clone B1 r27 ổn định. Fixture kiểm
digest sai bị từ chối, sau đó xác nhận dọn đúng job A2 r27 và gọi lại an
toàn. Phase đối chiếu hash của index B8, install-context, selection và
registry, rồi dừng để runner kiểm hai cặp FIT/rootfs.

## Web OTA A2 r28 từ B1 r27

`check_r28_a2_vmware.py` dùng model 256.000.000 byte đã tắt máy sau B8,
với B1 r27 ổn định generation 2. Runner dùng trực tiếp A2 r28 đã ký và
pin SHA-256 của cả bundle, FIT A và rootfs A. Tùy chọn
`--clear-cancelled` chạy phase dọn p9 trước Web khi candidate của A2 r27
vẫn còn. P8 giữ dữ liệu. P10 tiếp tục giữ các archive A0, B0, B1 và B8.

Runner gửi gói qua HTTPS LAN bằng tài khoản fixture, rồi tách một clone
từ cùng job đã arm. Clone confirm kiểm Web trả `confirmed` và A r28 ổn
định generation 3. Clone rollback tắt NTP theo fixture ở cả hai lượt
trial, kiểm Web `rolled_back` và B1 r27 ổn định generation 2. Cả hai clone
phải đọc lại đúng hash FIT/rootfs A r28 và B1 r27. Clone A confirm chuyển
sang phép kiểm WAN riêng. Đây là runner kiểm thử VMware.

### Chẩn đoán `archive_ready=false` trước Web A2

`horus_iec104_quota_fixture.cpp` dùng `EvnArchiveStore` để kiểm ngưỡng
255 → 256 và thêm mẫu giả vào bản sao SQLite. `diagnose_a2_archive_quota.py`
đọc path, station và quota từ SquashFS r27, giữ owner cùng mode file DB và
đối chiếu hash các mẫu cũ khi chép DB vào userdata của clone. Hậu kiểm
đọc SQLite từ đĩa đã tắt, kiểm cursor và các mẫu cũ theo sequence.
Replay và kiểm journal ext4 trên bản sao phân vùng userdata trước khi
seed. Journal còn chờ replay có thể phục hồi inode cũ khi boot, khiến
guest đọc DB trước khi seed. Đối với SQLite WAL còn lại, dùng SQLite
backup trên bản sao để giữ các transaction đã commit trước khi thêm mẫu.

Đối chứng dùng `check_r28_a2_vmware.py --confirm-only`. Ca sát quota có
thể chạy pha `web-install` chuẩn, chuyển journal ra serial bằng tùy chọn
khởi động QEMU rồi gửi yêu cầu cài qua HTTPS sau publication
`archive_ready=false`. Hậu kiểm lấy SQLite từ clone đã tắt. Phương án này
dùng các unit, thời hạn và health gate trong firmware đã ký. Pha tự động
`--expect-archive-quota-refusal` hiện cần module `_sqlite3` để lấy số liệu
tại thời điểm đổi health. Ảnh r27 không cung cấp module này.

### Kiểm bản sửa quota trên B1 r27 nguồn

`package_b1_quota_vmware.py` xác minh hai bundle LAB đầu vào và lấy
Connector ARM64 từ A2 r29 đã ký, đối chiếu hash ELF với manifest của nó.
Recipe thay Connector trong rootfs B1 r27, cập nhật inventory và build ID,
rồi ký lại và đọc lại bằng CA LAB. FIT B, release ID/version, schema,
quota và policy của B1 được bảo toàn. Bundle này phục vụ bài kiểm VMware.

Dựng nguồn từ factory A bằng luồng B1 chuẩn qua Root để Root phát hành
installed reference cho đúng B1 mới. Sau khi B ổn định, chạy B8, dọn staging
terminal, replay journal ext4 trên bản sao userdata và seed đủ 255 mẫu.
Chạy `check_r28_a2_vmware.py --observe-archive-flush` với A2 r28 gốc.
Runner đối chiếu health Connector nguồn qua ít nhất một chu kỳ flush rồi
gửi lệnh cài qua HTTPS. Nhánh confirm cũng quan sát A2 r28 sau chu kỳ flush
để thấy hành vi Connector cũ khi quota đầy. Nhánh rollback dùng hai vé
trial thiếu NTP rồi quay lại B. Hậu kiểm SQLite trên cả hai đĩa đã tắt.

Lượt kiểm từ B1 LAB đạt Web `confirmed` trên A và `rolled_back` về B cùng
job, với hash đủ 255 mẫu pending giữ nguyên. A2 r28 gốc vẫn công bố
`archive_ready=false` sau confirm khi Connector cũ flush gần quota.
[Hồ sơ source và hai nhánh](../../build/evidence/horus-r27-source-quota-a2-r28-vmware/report.md).

### Kiểm B1 LAB với A2 r29 đã sửa quota

Dùng lại hai bundle đã ký và đối chiếu CA, release ID nguồn/fallback và
SHA-256 Connector. `probe_connector_quota_vmware.py` chạy đúng ELF chung
ở chế độ fixture ARM64, trên một DB riêng có 255 mẫu. Tiêu chí là
`quota_observed=true`, `record_limit_reached=true`, `faults=0` và hash
các mẫu giữ nguyên. Luồng Web dùng nguyên Supervisor và Connector của
firmware ký. Chế độ stock công bố `archive_ready` qua health trường hợp
này, còn bộ đếm quota lấy từ phép kiểm ELF riêng.

Sau B8 và dọn staging, seed 255 mẫu vào clone đã replay journal ext4.
Chạy `check_r28_a2_vmware.py --require-archive-quota-health` với bundle và
các hash của A2 r29. Runner theo dõi ít nhất 155 giây tính từ publication
khỏe đầu tiên ở B trước cài, A sau confirm và B sau rollback. Hai đĩa đã
tắt được đối chiếu bằng `diagnose_a2_archive_quota.py` và
`audit_b1_quota_vmware.py` để kiểm IEC104, COW, B8 và fallback.

Ca B1 r27 LAB → A2 r29 đã đạt `confirmed` và `rolled_back` cùng job, giữ
`archive_ready=true` trong ba cửa sổ quan sát và giữ đúng 255 mẫu pending
trên cả hai fork. [Hồ sơ VMware](../../build/evidence/horus-r29-fixed-source-target-vmware/report.md).

## Thu hồi riêng B0 trong fixture

Lệnh `retire-b0` yêu cầu B1 r27 đang chạy ổn định ở B generation 2,
OTA owner đã dọn staging A2 và không có upload hoặc recovery A đang chạy.
Các unit Root tự confirm và retry ở chế độ chờ trong pha bảo trì. Lệnh
thực hiện trong guest thử có một owner bảo trì duy nhất.
Owner giữ khóa staging, archive B, installed reference và leaf B0. Owner
đối chiếu đúng reference và payload B0 của factory r27, đo lại cặp
FIT/rootfs A0/B1 bằng archive đã xác minh chữ ký và kiểm last-good đang
trỏ B1. Inventory có giới hạn đọc install-context, selection, registry,
metadata job, journal Root, B8 và control staging. Một tham chiếu khớp
định danh B0 hoặc lineage B generation 0 sẽ chặn thao tác. A0 và B0 có
cùng manifest. Kiểm tra phân biệt theo slot và định danh archive.

Owner lưu intent ở p9 rồi chuyển leaf và reference B0 ra khỏi danh mục
live, vào vùng lưu giữ trên cùng p10. Lần gọi lại kiểm intent, payload và
trạng thái hai đường dẫn trước khi tiếp tục. Biên nhận `complete` xác nhận
cả hai đã rời danh mục live. B0 giữ dạng có thể phục hồi trên clone và
vẫn dùng dung lượng p10. A0, B1 r27 và giới hạn hai archive live mỗi slot
dùng nguyên contract OTA hiện tại.

## Chuyển về A và kiểm Web OTA

### Root ARM64 trong fixture VMware

Pha recovery cần `--recovery-root`, `--recovery-uboot`,
`--recovery-mkimage` và `--recovery-keys`. Runner dùng U-Boot cho QEMU
`virt` và control DTB có khóa công khai bắt buộc cho cấu hình FIT. FIT
ký gồm kernel, DTB và initramfs. Runner tạo DTB và boot bằng cùng cấu
hình QEMU `virt` với U-Boot và `acpi=off` để mô tả đúng thiết bị GPIO.
Initramfs cấp ELF và manifest recovery
cho unit after-boot qua `/run/horus-recovery`. SD của fixture chứa dữ liệu
thử. Rootfs, FIT và file dùng xác thực A0/B1 vẫn nằm nguyên ở hai slot r27.

Build Root recovery ghim SHA-256 của khóa công khai qua
`SBK_EDGE_HORUS_RECOVERY_KEY_SHA256`. Khi không cấu hình pin, các lệnh
recovery từ chối. Root dùng OpenSSL xác minh manifest, đối chiếu hash
của ELF từ `/proc/self/exe`, CID, generation và cặp A0/B1. Root ghi hash
manifest vào intent/receipt và yêu cầu cùng manifest qua lần boot trial.
Recovery xác thực tiến trình Root theo manifest này, đồng thời dùng
chứng cứ live của Manager, Runtime và Connector theo release A0.
Luồng OTA thường tiếp tục dùng định danh updater của release đang chạy.

Runner yêu cầu thấy U-Boot từ chối cả FIT thiếu chữ ký và FIT ký sai khóa
trước khi boot recovery. Guest kiểm thêm ELF sai và manifest ký hợp lệ
nhưng sai profile, với hash `misc` giữ nguyên trước khi arm. Khóa LAB
được tạo trong thư mục thử riêng. U-Boot `virt` và control DTB của fixture
không phải artifact boot cho Horus thật.

Sau khi dọn staging A2 và đưa B0 ra khỏi danh mục live, guest dừng
Supervisor thường để Root lấy khóa registry cho `recovery-a-check` và
`recovery-a-arm`. Root lưu intent và receipt của lần arm. Lần gọi lại xác
minh cùng receipt. Trong boot A trial, unit after-boot chạy Root mới cùng
các dịch vụ thường. Root đợi Manager lên rồi đọc lại boot, journal và
định danh phân vùng trước khi mở owner. Sau khi đọc archive, Root làm mới
ảnh chụp boot lần nữa và đối chiếu cùng danh tính trước khi kiểm thiết bị
của hai reader đã xác thực. Trong confirm, Root làm mới health trong lúc
đọc lại hai cặp FIT/rootfs, trước khi lưu intent và ngay trước khi ghi vé.
Thời hạn và probation giữ theo policy đã ký. Runner kiểm receipt confirm và boot A ổn định qua
lượt kế tiếp. Fork hết vé tắt NTP ở cả hai boot A, giữ unit retry mặc
định và yêu cầu bằng chứng Root từ chối trước khi tự reboot. Fork cuối
phải quay về B r27 ổn định với dữ liệu và archive đã giữ nguyên vẹn.

Pha Web dùng các unit và binary của ảnh đã ký. `--confirm-only` chỉ chạy
đến Web `confirmed` của B1 r28 từ clone A ổn định. Pha rollback OTA r28
vẫn có thể chạy theo chế độ mặc định.

Ca recovery ký riêng đã confirm A generation 3, kiểm fork hết hai vé về B
r27 generation 2 và xác nhận B1 r28 qua Web trên clone A. Các checkpoint
giữ A0, archive B1 r27 và trần hai archive live mỗi slot.
[Hồ sơ VMware](../../build/evidence/horus-r27-signed-entry-vmware/report.md).

Lượt fixture trước ghim SHA-256 của ELF vào initramfs và chạy ELF từ SD.
Lượt đó xác minh arm và fallback về B, còn A confirm dừng ở đối chiếu ELF
updater. [Hồ sơ lượt trước](../../build/evidence/horus-r28-root-recovery-cp0-vmware/report.md).

### Đối chứng bảo trì qua bootctl

Owner đối chiếu manifest bằng reader RAUC của firmware, đo FIT/rootfs cả
hai slot với digest đã xác minh và ràng buộc selection với registry COW.
Từ B ổn định, owner ghi intent trên p9 rồi dùng bootctl để đặt vé thử A.
Trong boot A trial đầu, owner kiểm lại cặp đã giữ và health tươi của
Manager, Runtime, Connector cùng version của nhánh A trước khi dùng
bootctl confirm. Bootctl giữ bản ghi B khi ghi generation mới. Fork bỏ
qua confirm để bộ chọn tiêu hết hai vé và quay về B. Boot selector của
fixture mô phỏng phần chọn slot của U-Boot. Trong các pha recovery riêng,
initramfs fixture giữ các unit Root auto-confirm và retry ở chế độ chờ
để owner bảo trì là bên duy nhất điều khiển boot state. Các pha Web OTA
dùng lại những unit mặc định của image. Một entrypoint trên Horus cần
đi qua Root admission với chứng cứ recovery tương ứng.

`check_maintenance_ota_vmware.py --phase recovery` dùng bản sao B1 r27
đã xác nhận và đã close/replay B8. Pha recovery kiểm ca từ chối khi còn
tham chiếu B0, thu hồi B0 và gọi lại trước khi arm A. `--phase web` dùng clone A ổn định từ
pha trước và chạy Web OTA B1 r28 qua HTTPS. Runner chia snapshot ngay sau
khi arm r28. Một nhánh để Root confirm B, nhánh còn lại giữ điều kiện
thiếu NTP qua hai lượt trial để xác minh Web trả `rolled_back` và trở về
A. Cả hai nhánh dùng cùng job và signed bytes. Runner so hash FIT/rootfs
A/B từ file model sau khi guest dừng.

Trong ca đối chứng trước khi bật `retire-b0`, hai nhánh đổi slot phục hồi
đạt trên parent r27 đã confirm B1 và replay B8. B1 r28 được upload và
xác minh, sau đó dừng ở
`retain_signed_slot_archive` vì B đang giữ hai archive B0/B1. Hash hai
slot và lựa chọn COW giữ nguyên ở điểm dừng. Lượt này chưa chạy được
confirm hoặc rollback của r28 trong ca đối chứng. Dọn staging A2 trên p9
và thu hồi archive đã cài trên p10 là hai vòng đời do owner quản lý.
[Bằng chứng giới hạn archive](../../build/evidence/horus-r28-owner-maintenance-vmware/report.md#web-ota-b1-r28--chặn-ở-giới-hạn-archive-b).

Sau `retire-b0`, hai fork từ cùng lần arm B1 r28 đã cho Web `confirmed`
ở B generation 4 và `rolled_back` ở A generation 3. Hậu kiểm thấy
`maintenance.release` của đúng job ở cả hai fork. Registry giữ biên nhận
này để gọi lại an toàn. Archive B1 r27 và r28 là hai bản live ở slot B,
A0 giữ nguyên checksum. [Bằng chứng thu hồi B0 và Web OTA](../../build/evidence/horus-r28-b0-retire-vmware/report.md).

## Thử lại job Web dừng trước install-plan

Web ingress có thể nhận lại `install` cho cùng job ở `install_failed`
khi Web state còn ở dạng trước khi cài. Handler đối chiếu request gốc,
job ID, SHA-256, kích thước và identity của candidate `ready` trên p9.
Nếu đã có lineage cài đặt, marker sở hữu candidate, dữ liệu upload dở,
hoặc plan/request cho cùng job, handler từ chối thử lại. Plan terminal
của job cũ có thể vẫn tồn tại trong staging.

Lần gọi đầu chỉ đưa job về `verifying`. Root xác minh lại staging, chữ
ký, platform/layout và slot đích. Web chỉ trả về `verified` nếu đích và
SHA-256 manifest khớp lần trước. Một yêu cầu `install` riêng mới chạy
health preflight và luồng cài thông thường. Các ca Linux có thể chạy
bằng `python3 -I -B tests/integration/horus_web_ota_retry_test.py`.
Fixture kiểm ingress và giả lập kết quả Root. Boot thật cần ảnh ký có
sẵn handler mới và Connector mới.

## A2 r29 với bản sửa quota IEC104 và Web

`tools/boards/sbk-edge-horus/package_a2_quota_update.py` dùng đúng bundle
A2 r28 đã ghim SHA-256 cùng CA LAB đang được B1 r27 tin cậy. Recipe xác
minh chữ ký với mục đích code signing, dùng nguyên FIT slot A, thay
Connector ARM64, Web ingress và trang Web. Sau khi đo SquashFS, recipe
ký ứng viên A2, xác minh lại cả chữ ký lẫn metadata RAUC và so hash từng
payload đọc lại. `report.json` ghi SHA-256 của bundle, FIT, rootfs,
manifest và các file thay đổi. Bản này là bundle OTA cho slot A trên
layout compact hiện có. `allowed_sources` và `allowed_fallbacks` giữ
release ID của B1. Recipe nhận đường dẫn signer/key từ máy ký qua đối
số. Khóa không vào bundle, guest hoặc báo cáo.

Trang Web có nút **Xác minh lại gói** khi job dừng. Ingress kiểm quyền
thử lại và đối chiếu p9 trước khi gọi Root. Khi Web trả `verified`,
nút **Cài và khởi động lại** mới thực hiện bước cài.

Kiểm trên bản sao B1 r27 đã đóng B8 bằng runner `check_r28_a2_vmware.py`
với các SHA-256 từ `report.json`. Seed và audit 255 bản ghi bằng
`diagnose_a2_archive_quota.py`. So hash 255 bản ghi ban đầu, cursor,
registry, B8, archive B1 và hash FIT/rootfs B sau hai fork. Ubuntu VMware
chạy ARM64 với RAM 256 MiB. Ca nâng cấp chỉ có thể bắt đầu khi B1 r27
còn health thật đủ điều kiện và p9 sẵn sàng nhận công việc mới. Đối chứng
r27 đã báo `archive_ready=false` dừng trước install-plan, khi phần sửa
còn nằm trong slot đích. [Hồ sơ r29](../../build/evidence/horus-r29-a2-quota-vmware/report.md)
· [Đối chứng r27](../../build/evidence/horus-r28-a2-iec104-quota-vmware/report.md).

## Thu hồi job Web r28 dừng trước install-plan

Trong fixture VMware, `retire-failed-web-r28 JOB SHA256` dùng quyền bảo
trì của OTA owner. Tắt riêng Web và Web OTA trước khi giữ khóa staging
và artifact. Lệnh chỉ chấp nhận B1 r27 đang chạy ổn định, đúng job Web
`install_failed`, đúng A2 r28 đã xác minh và chưa có dấu vết bắt đầu cài.
Lệnh so identity, payload, request và Web state, đồng thời rà registry,
staging metadata và archive Root để từ chối job còn tham chiếu. FIT,
rootfs, selection và archive giữ lại được xác minh qua cặp release đã ký.

Transaction giữ state và request gốc cạnh receipt trên p9. Sau khi
ghi intent, owner chuyển tên đúng ba mục của job; bước giải phóng dung
lượng chỉ chạy khi state, request và payload đã rời đường dẫn đang
dùng. Receipt cho phép tiếp tục sau khi gián đoạn trong lúc thu hồi.
Gọi lại khi p9 còn rảnh trả `already_retired`. Nếu job có reservation,
plan, owner marker hoặc trạng thái ghi slot thì cần quy trình phục hồi
của job đó. Quy trình này chỉ dành cho lỗi trước install-plan.

`verify-b1-health` lấy version hiện hành của nhánh COW B1 từ Root
`plan-source`, rồi đối chiếu bằng chứng mới từ Manager, Runtime và
Connector với boot, version và hardware đang chạy. Nếu cần làm mới tiến trình Connector r27,
fixture restart Supervisor để lấy health mới từ kho thật. Không sửa DB
hay cấu hình quota. `web-archive-quota-recover-install` thực hiện ca
Web r28 lỗi trên VMware, kiểm sai digest, sai job và gọi lại thành
công, rồi kiểm B1 health. Bản sao phải giữ hash của 255 mẫu gốc và dữ
liệu giữ lại trước khi nhận một job r29 mới. CLI mặc định từ chối chạy
ngoài fixture QEMU đã xác minh.

Wrapper bảo trì trên Horus ghim đúng thiết bị, mount, boot state, job r28
và hash của helper. Vì Connector mở SQLite với khóa độc quyền, wrapper
đóng Supervisor để đọc DB ở chế độ chỉ đọc trước/sau thu hồi. Chỉ số
lượng và hash bản ghi được xuất ra console. Wrapper khởi động lại
Supervisor và Web, kiểm health B1 qua Root rồi mới chuyển sang job r29
qua HTTPS. [Kết quả VMware và Horus](../../build/evidence/horus-r27-web-r28-p9-recovery/report.md).
