# Horus R1 eMMC 256 MB với rollback A/B

Build lab `horus-r1-compact-ab-02` dùng kernel và module Linux 6.1.118 R1,
hai boot FIT zboot và hai rootfs SquashFS XZ. Bootloader gốc của Forlinx
đọc env CRC 32 KiB ở offset 12 MiB. Bản build đưa boot script vào env,
đọc FIT theo slot và lấy PARTUUID của rootfs từ GPT khi boot. Mỗi FIT
cũng chứa tham chiếu ROOT đã kiểm của layout.

## Layout

| Vùng GPT | LBA đầu (hex) | Dung lượng |
| --- | ---: | ---: |
| `uboot` | `0x04000` | 4 MiB |
| `env` | `0x06000` | 4 MiB |
| `misc` | `0x08000` | 4 MiB |
| `boot` | `0x0A000` | 24 MiB |
| `rootfs` | `0x16000` | 32 MiB |
| `boot_b` | `0x26000` | 24 MiB |
| `rootfs_b` | `0x32000` | 32 MiB |
| `userdata` | `0x42000` | 48 MiB |
| `ota_stage` | `0x5A000` | 56 MiB |

Layout cần **247.480.832 byte** tính cả khoảng loader đầu, các phân vùng
và GPT dự phòng. Còn **8.519.168 byte** ở trần 256.000.000 byte. Gói khởi
tạo hai rootfs giống nội dung, hai FIT khác thông tin slot, userdata
ext4 và staging ext4. File `update.img` là **201.914.954 byte**.
Cứu board qua USB Loader/Maskrom.
[Layout nguồn](../../../packaging/buildroot/board/horus-r1-compact-ab/parameter.txt).

## Checkpoint tích hợp OTA ký số và B8 trên VMware

Ngày 14/12/2026, chạy kiểm trên ảnh bench `full-gpt-r2` sau khi UART2 và
UART9 đạt chuỗi đọc, ngắt và phục hồi. Adapter Linux eMMC đọc bốn sector
boot state trong `misc`, dùng cùng CRC và bố cục record với U-Boot Horus.
Nó kiểm root SquashFS chỉ đọc, `sbk.slot`, `sbk.trial`, CID eMMC, số thiết
bị và phạm vi LBA của `misc` và hai cặp FIT/rootfs. Snapshot ràng buộc với
boot ID, deadline 500 ms và SHA-256 của bốn sector. Manager development
nhận policy startup `horus-emmc-misc-v1` với `misc` và hai slot theo thứ
tự A, B. Mỗi slot có ID logic, `fit` và `rootfs`. Mỗi phân vùng khai báo
`number`, `start_sector` và `sectors` theo sector 512 byte. Các cấu hình
NOR hiện hành tiếp tục đi qua parser NOR.

VMware đã chạy 16/16 test boot source native và 4/4 test recipe A/B.
SDK Buildroot GCC 12.4.0 biên dịch adapter và policy Manager cho ARM64.
Chương trình ARM64 chạy bằng QEMU user-mode đọc đúng hai record seed A
generation 1 từ `misc.img` trong RKFW. Mô hình tiêu thụ ticket về 0 và
trở lại A. Kiểm thiết bị eMMC và thời điểm mất điện cần chạy trên Horus.
[Log native](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-b8-vmware-20261214/evidence/native-boot-source.log) ·
[Log ARM64](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-b8-vmware-20261214/evidence/arm-misc-readback.log).

RAUC 1.15.2 ký ba bundle verity mẫu bằng khóa LAB tạm, mỗi bundle chứa
một FIT và một rootfs lấy từ ảnh bench. RAUC xác minh và giải nén lại
ba cặp đúng SHA-256, từ chối CA khác và từ chối byte payload bị sửa.
Ba bundle tách riêng đại diện cho archive đang chạy, archive fallback
và ứng viên đang stage. Mỗi bundle đo được 39.556.957 byte. Tổng
118.670.871 byte vượt 9.618.967 byte so với toàn bộ dung lượng danh
nghĩa của `userdata` và `ota_stage`. Theo metadata ext4 hiện tại, phần
trống sau reserved blocks là 93.773.824 byte, thiếu 24.897.047 byte ngay
trước khi chừa quota cho dữ liệu và journal B8. Đây là phép đo trên
payload bench hiện tại, gồm cả hai FIT theo slot.
[Phép đo RAUC và ext4](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-b8-vmware-20261214/evidence/signed-capacity.log).

Chưa qua điều kiện đóng ảnh OTA+B8. Cần chốt ngân sách lưu bằng chứng
release có xác thực cho cặp đang cài và ứng viên, rồi kiểm phần Root
ghi inactive FIT/rootfs, tiêu thụ ticket, xác nhận sức khỏe và B8
old-reader, quota, fallback, replay trên cùng target. Ảnh bench hiện tại
chạy boot-health LAB với quyền xác nhận slot. Ảnh tích hợp cần để Root
OTA sở hữu việc arm và confirm, theo bằng chứng job đã xác thực. Lượt
này xuất log và manifest checkpoint. Chưa có ảnh mới để nạp hoặc kết
quả tích hợp OTA+B8 trên board/HIL.
[Manifest checkpoint](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-b8-vmware-20261214/checkpoint.json) ·
[Điều kiện B8](../../development/b8-ota-branch-abandonment-cp3-plan.md).

### Profile `horus-r1-ota-compact`

Layout compact giữ p1–p7 và dùng p8 `userdata` 36 MiB, p9 `ota_stage`
64 MiB, p10 `ota_archive` 10 MiB. Recipe kiểm cả RKFW và mô hình GPT với
trần 256.000.000 byte. Root dùng startup Manager v1/v2 và installed trust
v3 để chọn luồng compact. Layout hash trong platform và bundle được tính
từ parameter compact. Luồng legacy tiếp tục nhận installed trust v1/v2.

Supervisor nhập một bundle tối đa 50 MiB dưới khóa job. Root kiểm hash,
nhận cùng inode vào staging rồi kiểm RAUC verity trước khi báo staged.
Nếu đã ghi bền vững tệp nhập nhưng chưa công bố job, Supervisor chỉ dùng
lại tệp root:root `0600` khi toàn bộ byte khớp với bundle được gửi lại.
P10 giữ CMS inline và release manifest của từng slot cùng identity và
reference. Reader kiểm lại chain CA, thời hạn và manifest khi mở kho.
Root vẫn kiểm FIT/rootfs trực tiếp, metadata, reader note và lineage
trước các thao tác OTA/B8. Manager dùng chung bộ đọc bằng chứng. Lease
đọc p10 được chia sẻ giữa Root và Manager, writer giữ lease độc quyền.
Root và Manager ghim policy platform sau khi reader hoàn tất CMS. Root
đo byte trên cặp slot trước khi cấp bằng chứng ngắn hạn cho Manager.
Root chuẩn bị kết nối đọc source hold trước khi xin lease ghi nhánh.
Khi cài và công bố, Root truy vấn hai bằng chứng Manager trong cùng
ngân sách 2 giây và kiểm cả hai còn hiệu lực ở thời điểm sử dụng.
Đọc catalog cho phép thử lại trong ba giây để chờ Connector công bố
archive. Mỗi lần đo vẫn giữ giới hạn độ mới của catalog hiện hành.

Installer kiểm trước cả hai ảnh ký số rồi giữ một `memfd` có seal mỗi
lượt, giải phóng FIT trước khi giữ rootfs. Root đối chiếu đối tượng `intent`
trong biên nhận với record intent bền vững trước khi công bố reference
hoặc arm. Boot journal, hai lượt trial,
health confirm, last-good và fence B8 đi qua các owner hiện hành. Chuyển
từ bench mở rộng dùng ảnh factory và tạo lại userdata/staging/archive.
[Layout, ngân sách và ma trận kiểm](ota-compact-256-plan.md).

Cohort `horus-r1-ota-compact-256-20261215-r14` đạt rollback B1 và
replay B8 hai lần sau boot lạnh với A2 đã hủy trước ghi. Lần close đầu
được xác nhận bằng fence đã commit trên p10, registry tăng một revision
và hash các slot cùng `misc` khớp mốc sau confirm B1. `update.img` đo
238.225.994 byte, layout kể cả GPT dự phòng 253.772.288 byte. Guest QEMU
ARM64 trong VMware chạy 256 MiB, còn tối thiểu 94.036 KiB khả dụng,
swap 0 và không có OOM. Cần nghiệm thu U-Boot, eMMC, rollback và B8 trên
board thật. [Kết quả và bộ nạp](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r14/checkpoint.json).

#### Tắt camera và cảm ứng trên bản bench r15

Recipe [`prepare_compact_camera_touch.py`](../../../tools/boards/sbk-edge-horus/prepare_compact_camera_touch.py)
ghim SHA-256 của RKFW r14. Nó áp dụng [overlay camera và cảm ứng](../../../packaging/buildroot/board/horus-r1-ota-compact/horus-camera-touch-off.dts)
cho cả DTB chính và `rk-kernel.dtb` trong Rockchip resource của FIT A/B.
DTB chính r14 còn bật OV13850 ở I²C `0x10`. DTB resource r14 còn bật
Goodix GT928, EDT FT5x06 và các đường thu CSI/CIF/ISP. Recipe kiểm từng
trạng thái sau khi áp overlay và so lại toàn bộ cây sau khi phục hồi các
trạng thái được phép đổi. Nó giữ mọi thuộc tính khác, gồm bootargs,
PARTUUID và các node dùng chung. Hai FIT giữ nguyên kernel nén. Khi DTB
resource cần thêm block, recipe cập nhật offset của các entry phía sau
và kiểm lại hash từng entry. Payload logo được giữ nguyên.

Chạy `prepare_compact_camera_touch.py --vendor <sdk> --parent <r14/update.img>
--output <thư-mục-mới>` trên Linux có công cụ Forlinx. Dùng hai FIT đầu
ra cho `horus_ota_deployment.py bundle-content` và `package --compact`.
Tạo rootfs factory, B1 và A2 với CA của cùng đợt ký, seed archive factory
A/B bằng `horus_ota_factory.py seed --compact` và kiểm cặp FIT/rootfs
qua reader. Hai slot factory giữ CA ở `root:root` mode `0600`. Dùng
ảnh factory r15 cùng B1 và A2 đi kèm vì ảnh r15 ghim CA r15. GPT,
kiểu dữ liệu, ABI boot journal và giới hạn dung lượng dùng profile compact.

VMware chạy disk model tháo ra từ RKFW bằng kernel QEMU ARM64 riêng và
boot selector đọc `misc`. Bài kiểm bao gồm A → B trial hai lượt → A ổn
định khi mất NTP, và nhánh B confirm → stage/prepare A2 → hủy trước ghi
→ replay sau boot lạnh. FIT/DTB được đọc lại bằng công cụ đóng gói.
Nghiệm thu U-Boot, camera/cảm ứng thực tế và eMMC vẫn cần Horus thật.

R15 đạt rollback B1 và replay B8 hai lần sau boot lạnh. Bài rollback
nhả source hold trên bản sao đĩa sau hai lượt trial, sau khi lượt đầu
đã boot A nhưng gặp lỗi đọc catalog khi chuẩn bị nhả hold. B8 hủy A2
trước ghi, commit fence và tăng registry từ revision 8 lên 9. Kiểm trực
tiếp trên đĩa xác nhận hai cặp FIT/rootfs và `misc` khớp với mốc sau
confirm B1. `update.img` đo 238.225.994 byte. Layout tính cả GPT dự
phòng đo 253.772.288 byte. Guest 256 MiB còn tối thiểu 96.404 KiB
khả dụng, swap 0 và không có OOM. Log chạy lại và log lỗi catalog
được lưu cùng bộ nạp. [Checkpoint r15](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r15/checkpoint.json).

#### Vòng đời khóa khi boot trial

Trên Horus r15, Root bắt đầu `after-boot` trước khi Manager báo
`listening`. Root giữ khóa độc quyền của `install-context` trong lúc
chờ health. Manager cần cùng khóa để đọc context đã commit trong bước
khởi động và thoát với `manager_branch_install_context` khi khóa đang
bị giữ. Log board ghi fail này ngay cả sau khi NTP đạt sai số dưới
ngưỡng. [Journal boot trial](../../../build/evidence/horus-r15-board-b8-20261215/journal-bfb1f26b-479e-4bbf-b0fe-4d8884a2a76a.log).

Ở bản sửa, Root chờ publication của Supervisor trên đúng boot ID
trước khi lấy các khóa ghi archive. Root đọc binding của job từ context,
release ký số và receipt, sau đó nhả khóa metadata trong thời gian
theo dõi health. Khi đủ probation, Root mở lại job, đối chiếu slot và
binding, rồi kiểm lại bằng chứng health trước khi ghi trạng thái stable.
Nếu Manager đang thực hiện lại handoff và giữ khóa, Root thử lại trong
cùng deadline. Nếu job hoặc binding đã đổi, Root từ chối confirm.
Định dạng context, boot journal, GPT, trust và chính sách rollback giữ
nguyên. CA LAB của bộ factory mới dùng cùng signer cho B1 và A2.

Trong `check_compact_vmware.py`, các pha B trial sử dụng unit Root
nguyên bản khi boot. Guest kiểm Root khởi động trước `listening` của
Manager và thu kết quả `after-boot` từ journal. Nhánh confirm dùng
nguồn NTP đã lưu từ pha cài. Nhánh rollback giữ nguồn NTP trống và
kiểm hai lần Root từ chối confirm. Boot selector của fixture thực thi
thứ tự ticket theo `misc`. Initramfs của fixture tắt trigger reboot
của unit retry để lưu log trước mỗi lần để selector chọn slot.
Replay B8 kiểm hash hai slot, `misc` và registry sau reboot.

**Kết quả VMware r16 ngày 15/12/2026.** Root được build lại bằng SDK
Horus, giữ loader và hai FIT đã xác minh của r15. Cả 9 pha đạt trên
guest QEMU ARM64 chạy trong VMware. B1 confirm ở lượt B đầu và boot
tiếp vào B ổn định generation 2. Khi thiếu NTP, hai lượt B trả phase 0,
tiêu hết hai vé rồi về A generation 1. A2 bị hủy trước khi ghi. Fence
B8 tăng registry từ 8 lên 9 đúng một lần. Hai replay lạnh giữ nguyên
hash p3–p7 và registry, đồng thời từ chối reserve và prepare lại A2.

Các lượt đầu có lỗi thời hạn IPC hoặc thiếu bằng chứng Supervisor khi
cài B1. Fixture lưu log và thử lại cùng job. Nếu Root đã đọc receipt
và dừng ở bước công bố, fixture dùng `publish-installed` để kiểm lại
chữ ký, receipt, slot và bằng chứng Manager trước khi công bố.
`update.img` r16 đo 238.225.994 byte, layout kèm GPT dự phòng đo
253.772.288 byte. Guest 256 MiB còn ít nhất 96.276 KiB khả dụng,
swap 0 và không có OOM. B1, A2 và archive factory thuộc cùng đợt ký
LAB. Nghiệm thu U-Boot và eMMC trên Horus thật còn chờ.
[Checkpoint r16](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r16/checkpoint.json).

**Board Horus r16, 15/12/2026.** B1 cài vào B và đọc lại đúng hash
khi cả hai Ethernet lên. Ở lượt B thứ hai, Manager báo `listening`
sau khi unit Root bắt đầu. Health đủ ở giây 42,68 và Root trả
`window_closed` ở giây 48,315. Chrony ghi lỗi quyền khi lưu
`drift.tmp` vào thư mục `0700 root:root`. Board tiêu hết hai vé
và về A ổn định. A2 chưa được stage. Kết quả confirm và replay B8
trên board còn mở.
[Journal B1](../../../build/evidence/horus-r16-board-20261215/journal-5098c7f8-adbc-4297-81d5-aaaf830f82d6.log) ·
[Health B1](../../../build/evidence/horus-r16-board-20261215/health-5098c7f8-adbc-4297-81d5-aaaf830f82d6.jsonl).

#### Drift Chrony và thời gian xác nhận B1

Từ r17, bước chuẩn bị userdata tạo `/data/os/chrony-state` quyền
`0700` cho tài khoản `chrony` lấy từ mẫu tài khoản của ảnh. Thư mục
`/data/os/chrony` quyền `0700 root:root` tiếp tục giữ `sources.conf`.
Chrony ghi drift vào `/data/os/chrony-state/drift` trên p8. Khi boot
với userdata cũ, thư mục mới được tạo nếu thiếu. Tệp drift ở đường dẫn
cũ được giữ trên đĩa và Chrony tự học lại drift ở đường dẫn mới.

Lệnh Root `after-boot` có 60 giây tính bằng đồng hồ monotonic để
chờ health, thực hiện probation và đọc lại FIT/rootfs trước khi ghi
confirm. Unit systemd có timeout 65 giây. Các lệnh OTA khác giữ
30 giây. Vẫn cần chữ ký, đúng binding của boot và đúng ảnh đã cài
cùng health còn hiệu lực. Nếu hết hạn hoặc health chưa đủ, hai vé
trial tiếp tục quyết định rollback theo boot journal hiện có.

Fixture VMware kiểm quyền thư mục nguồn của root và kiểm daemon
Chrony thực sự lưu drift khi stop. Sau cold boot B1, fixture kiểm
tệp drift còn tồn tại và trì hoãn khởi động Chrony 35 giây. Pha
confirm chỉ đạt khi journal ghi Root bắt đầu trước Manager
`listening`, xác nhận thành công sau mốc 30 giây. Nhánh thiếu
nguồn NTP tiếp tục kiểm đủ hai vé rồi về A. Hai nhánh cùng dùng
ảnh factory 256 MB và guest 256 MiB.

**Kết quả r17 ngày 15/12/2026.** Hai ca Chrony kiểm drift đúng
quyền và giữ SHA-256 qua cold boot. B1 confirm sau 43,42 giây
khi Chrony bị trì hoãn 35 giây, rồi boot vào B ổn định generation 2.
Nhánh rollback dùng bản sao đĩa ngay sau arm và làm trống nguồn
NTP trên bản sao p8. Hai lượt B hết hạn rồi về A generation 1.
A2 bị hủy trước khi ghi. Hai replay lạnh giữ SHA-256 của registry,
hai slot và `misc`, đồng thời từ chối đặt chỗ lại A2.

Ảnh factory và B1/A2 dùng cùng CA LAB. Gói nạp 238.225.994 byte
và layout kèm GPT dự phòng 253.772.288 byte. Guest 256 MiB còn
tối thiểu 98.524 KiB khả dụng, swap 0 và không có OOM. Hồ sơ
giữ log các lượt thử lại IPC và dấu mốc kiểm từ bản sao đã arm.
[Checkpoint r17](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r17/checkpoint.json).

**Horus thật r17 ngày 15/12/2026.** B1 confirm ở lượt B đầu sau
19,46 giây tính từ lúc Root bắt đầu. Lần boot kế vào B ổn định
generation 2. Drift giữ nguyên SHA-256 từ A sang B trial, rồi
Chrony đọc được tệp tại các boot B ổn định. Đã stage và hủy A2
trước ghi, sau đó đóng fence B8 tăng registry 8 → 9. Replay cùng
boot và sau reboot trả cùng operation, hash hai slot, `misc`
và registry giữ nguyên. B8 từ chối reserve và prepare lại A2.

Khi SD được dò trước eMMC, p10 đổi từ `179:10` sang `179:42`
với cùng PARTUUID và inode. Root từ chối metadata reservation.
Lượt kiểm nhả source hold và replay sau reboot hoàn tất khi p10
trở lại `179:10`. Tính ổn định khi thứ tự dò MMC đổi và lượt
rollback r17 riêng trên board còn mở.
[Journal confirm](../../../build/evidence/horus-r17-board-20261215/journal-9a88cc4f-8e0f-4059-af4b-7d1f7470cf02.log.final) ·
[B8 sau reboot](../../../build/evidence/horus-r17-board-20261215/b8-cold-replay.json).

#### Danh tính p10 qua reboot trên r18

Root xác định eMMC từ phân vùng SquashFS đang boot và kiểm loại MMC,
CID, số phân vùng và phạm vi LBA của p10. Recipe đặt
`volumes.ota_archive.partuuid` trong `media.json` của cả hai slot.
Root đối chiếu đường dẫn PARTUUID, UUID ext4 đọc từ superblock và
mount p10. Factory dùng chung một UUID cho GPT p10 và ext4 p10.
Danh tính lưu trong hồ sơ kết hợp inode với mã băm có miền riêng
của CID, UUID và phạm vi p10. Trong từng boot, Root vẫn kiểm mount
ID và số thiết bị thực, đường dẫn, quyền sở hữu, mode và owner lock.
Scope này áp dụng cho các kho metadata và B8 của Root trên p10.

Install intent và receipt v3 lưu thêm số phân vùng và phạm vi LBA
của FIT/rootfs đích. Qua boot mới, Root đối chiếu CID và phạm vi đã
đo lại trước khi đọc hash hoặc xác nhận. Trong boot cài đặt, Root
cũng kiểm số thiết bị đã ghi. Receipt v2 giữ cách đối chiếu cũ.
Để bench r18, nạp factory sạch với bộ B1/A2 cùng CA. Hồ sơ đặt chỗ
của r17 dùng số thiết bị cũ và cần tạo lại job trên r18.

Chạy `check_compact_vmware.py --probe-order` với kernel fixture
Horus hỗ trợ tham số `virtio_blk.horus_alt_probe`. Fixture trình bày
SD dưới dạng ổ dữ liệu chỉ đọc và đổi tên cùng minor của eMMC giữa
các boot. Guest kiểm mount p10 theo số thiết bị thực, từ chối một
owner bị thay bằng bind mount và so SHA-256 theo số phân vùng logic.
Trên Horus, giữ SD làm ổ dữ liệu và ghi lại CID, PARTUUID cùng
`MAJ:MIN` của p10 qua các lượt trial, rollback và replay lạnh.

**Kết quả r18 trên VMware ngày 15/12/2026.** Guest đổi p10 từ
`254:26` sang `254:32794`. B1 hết hai vé khi thiếu NTP rồi về A
generation 1. Nhánh có NTP xác nhận B1 với p10 ở số thiết bị mới
và boot vào B generation 2. Lượt xác nhận đầu trả `startup_mismatch`.
Lượt chạy lại từ bản sao đã arm đạt sau 47,98 giây với độ trễ
Chrony 35 giây. Root từ chối bind mount thay owner p10.
A2 bị hủy trước ghi, B8 tăng registry từ 8 lên 9 một lần.
Replay cùng boot và hai replay lạnh giữ nguyên hash của registry,
`misc` và hai slot. DurableFiles native đạt 60/60.

Ảnh factory 238.225.994 byte và layout gồm GPT dự phòng
253.772.288 byte. Guest 256 MiB còn tối thiểu 102.584 KiB khả dụng,
swap 0 và không có OOM.
[Checkpoint VMware và bộ ký r18](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r18/checkpoint.json).

**Rollback B1 trên Horus thật ngày 15/12/2026.** Với SD và USB
đang cắm, Root ghi và đọc lại B1 rồi arm hai vé. Lượt B đầu
thấy p10 ở `179:42`. Lượt B thứ hai và lượt quay về A thấy p10
ở `179:10`. Cả bốn mốc từ A đã arm đến A fallback giữ PARTUUID
`614e0000-0000-4b53-8000-1d28000054ae`. Hai lượt B khi nguồn NTP
tạm trống đều hết cửa sổ xác nhận và tự reboot. Lượt về A có
generation 1, 0 vé, hash FIT/rootfs khớp factory. Sau khi khôi
phục NTP, Root nhả hold và cả ba dịch vụ trở lại `healthy`.
Archive B giữ đủ hai bản sau lượt rollback, nên lượt B8 dùng
factory sạch riêng.
[Bảng đo p10 trên Horus](../../../build/evidence/horus-r18-board-20261215/p10-boots.csv).

**Xác nhận B1 và replay B8 trên Horus thật ngày 15/12/2026.**
B1 xác nhận ở lượt B đầu sau 13,563 giây tính từ lúc unit Root
bắt đầu. Lần reboot kế vào B ổn định generation 2 với p10 ở
`179:42`. Root đọc lại receipt và nhả source hold thành công.
A2 được hủy trước ghi và B8 chỉ tăng registry từ 8 lên 9 một lần.
Replay trong cùng boot và replay sau U-Boot đều trả `outcome:0`
cho cùng operation. Lượt replay sau reboot đo p10 ở `179:10`.
PARTUUID giữ nguyên, SHA-256 của hai slot, `misc` và registry khớp
mốc vừa đóng B8. Reserve và prepare lại A2 đều bị từ chối.
Horus kết thúc ở B ổn định, 0 vé, NTP `Normal`, ba dịch vụ
`healthy` và 0 unit failed.
[Checkpoint B8 trên Horus](../../../build/evidence/horus-r18-board-b8-20261215/checkpoint-b8.json) ·
[Bảng đo p10 nhánh B8](../../../build/evidence/horus-r18-board-b8-20261215/p10-boots.csv).

#### Chốt nghiệm thu bench Horus r18

Đã chốt OTA ký số và B8 trong phạm vi bench cho bộ
`horus-r1-ota-compact-256-20261215-r18` ký bằng CA LAB. Kết quả
áp dụng cho đúng ảnh factory, B1, A2 và manifest trong danh mục
SHA-256. VMware đã qua 8 pha OTA với guest 256 MiB RAM. Hai lượt
factory trên Horus thật đã xác nhận đường cài B1, rollback sau hai
vé, hủy A2 trước ghi và replay B8 cùng boot và sau reboot. B8 đóng
ở `179:42` và replay ở `179:10` với cùng PARTUUID p10. Registry
tăng đúng một revision khi đóng, rồi giữ nguyên cùng hash hai
slot và `misc` trong các lượt replay.
[Danh mục SHA-256 của bộ r18](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-256-20261215-r18/SHA256SUMS).

Nghiệm thu mở rộng còn các ca sau. Phạm vi và kết quả bench được
giữ theo các checkpoint đã lưu.

- Phục hồi khi gián đoạn ghi slot, công bố reference hoặc commit B8.
  Kiểm mất nguồn và watchdog trên eMMC thật để xác nhận slot ổn định
  vẫn boot được và fence B8 giữ hiệu lực.
- Dùng một job OTA hợp lệ sau khi đóng B8, rồi kiểm dấu hủy qua trial,
  rollback và reboot trên cùng trạng thái. Kiểm các guard và quota
  còn thiếu bằng chứng theo ma trận compact.
- Lặp xác nhận khi NTP đến muộn và p10 đổi số thiết bị ngay ở lượt
  trial trên Horus. Đo lại dưới trần 256 MiB nếu board thật phải chạy
  profile đó. Lượt board đã lưu báo 1.012 MiB DRAM, còn bằng chứng
  trần RAM 256 MiB đến từ VMware.

[Ma trận nghiệm thu Horus compact](ota-compact-256-plan.md#phạm-vi-và-điều-kiện-nghiệm-thu-vmware).

### Profile bench `horus-r1-ota-bench` mở rộng

Profile bench giữ p1–p8, PARTUUID rootfs và ABI boot journal. `ota_stage`
p9 giữ LBA `0x5A000` và tăng lên 144 MiB. `ota_archive` p10 mới có 256 MiB
tại LBA `0xA2000`. Layout cần ít nhất **608.190.976 byte** tính cả backup GPT.
Artifact compact 256 MB tiếp tục dùng bảng phân vùng riêng.
[Parameter của bench](../../../packaging/buildroot/board/horus-r1-ota-bench/parameter.txt).

Recipe tạo ext4 journal 8 MiB và kiểm `e2fsck`, nhãn, UUID và dung lượng
trống trên file. VMware đo 142.028.800 byte trống ở p9 và 259.469.312 byte
ở p10. Ngân sách thử dùng tối đa 56 MiB mỗi bundle, chỗ cho hai file
staging và hai archive của mỗi slot, cộng tối thiểu 8 MiB riêng mỗi vùng.
Kiểm trên file 1 GiB đọc lại GPT, tên, LBA, GUID và SHA-256 toàn payload.
Thử đóng và mở RKFW trong VMware giữ mục `ENV` viết hoa của Programmer R1.
[Recipe và cách tạo hai payload](../../../tools/boards/sbk-edge-horus/horus_ota_bench_layout.py) ·
[Manifest storage](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-b8-expanded-20261214/evidence/storage-manifest.json).

Bundle bench dùng `compatible=sbk.edge.horus-r1.ota-bench`, format RAUC
verity, `target-bootname=A|B` và đúng hai mục `image.horus-boot` và
`image.rootfs`, chứa `boot.img` và `rootfs.img`. Reader v3 trả SHA-256 và
số byte của từng ảnh sau khi xác minh chữ ký và toàn bộ payload. Verifier
C++ giữ kết quả trong `SignatureVerifiedRelease` cùng manifest sản phẩm.
Giao thức v2 tiếp tục phục vụ các compatible hiện có. Các ca VMware
kiểm chữ ký cho A và B, CA sai, sửa payload, thiếu hoặc sai bootname và
tương thích v2. Verifier C++ đọc đúng bảng payload của cả hai bundle
sau khi import vào staging có owner lock.
[Bằng chứng RAUC và C++](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-b8-expanded-20261214/evidence/signed-cpp-build.log).

Cổng writer B8 trên eMMC đối chiếu bootname ứng viên với slot dự kiến,
bootname của từng archive với slot đã đo và capability của cả hai Manager
trước khi cấp quyền. Hai reader phải ở gốc mount SquashFS chỉ đọc. Mã lập
chuyển tiếp `misc` tạo ticket chỉ từ stable có thể xác nhận và giữ sector
stable cũ khi ghi xác nhận sang sector còn lại. Root còn cần ghép bước
ghi và đọc lại cặp inactive FIT/rootfs, journal effect, health confirm và
nguồn bằng chứng cho thu hồi B8. Phải qua các ca old reader, quota, fallback
và replay trên cùng firmware trước khi xuất ảnh OTA+B8 để nạp board.
[Cổng Root](../../../apps/update-agent/root_job_broker.cpp) ·
[Boot journal Horus](../../../platform/linux/src/emmc_boot_state.cpp).

### Root owner cho install, arm và confirm

Root nhận release đã xác minh chữ ký, compatibility target do thành
phần tin cậy cấp, và hai descriptor payload chỉ đọc. Adapter kiểm kích
thước và SHA-256 từ bundle, rồi giữ bản sao bất biến bằng sealed memfd.
Hai phân vùng đích cùng eMMC đang chạy được mở độc quyền. Slot đang chạy,
boot ID, CID, journal `misc`, số thiết bị và kích thước đều được đối
chiếu. Job phải ghi intent vào record đã reserve trước khi ghi FIT và
rootfs. Adapter điền 0 phần cuối mỗi phân vùng, `fsync`, đọc lại bằng
direct I/O, so SHA-256 payload và đo hash toàn phân vùng trước receipt.
[Adapter media eMMC](../../../platform/linux/src/emmc_inactive_install.cpp).

Root dùng sáu record dành sẵn cho intent và receipt của `install`,
`arm` và `confirm`, tối thiểu 4096 byte mỗi record. Arm cần selection
đã commit và đối chiếu lại hai phân vùng với receipt install. Sau khi
intent arm bền vững, Root ghi hai ticket, flush và đọc lại từng sector.
Confirm cần đúng boot ID mới, job, release, slot, số lần thử, journal arm
trước khi U-Boot trừ ticket và health gate đủ điều kiện. Confirm thay
sector stable luân phiên và giữ sector stable trước đó. Sau mất ACK,
Root có thể hoàn tất receipt từ stable boot sau reboot khi postimage
`misc` và hash hai phân vùng khớp intent. Lượt đối chiếu này chỉ đọc.
[Luồng job Root](../../../apps/update-agent/horus_root_install.cpp).

Intent eMMC đã ghi làm reservation thôi thỏa điều kiện B8 thu hồi
trước effect. Một job chưa ghi intent có thể được thu hồi khi nguồn
bằng chứng và mọi reservation đủ điều kiện. Dấu hủy tiếp tục chặn tạo
lại record Root, reserve metadata và prepare Manager sau khi mở lại
store. Mô hình kiểm VMware dùng ảnh file cho luồng ghi/đọc lại, hai
lượt trial rồi stable fallback và xác nhận thành stable. Ca B8 dùng
fixture ext4 cho Root và Manager. Bằng chứng này ở mức component.
[Manifest và log VMware](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-root-install-vmware-20261214/checkpoint.json).

### Staging, archive và Supervisor health

Recipe bench tạo `candidate` và `control` trên p9. Trên p10, archive và
installed reference dùng `slot-a`, `slot-b`, `references`. Metadata và
record dùng `install-context`, `selection`, `metadata-jobs`, `root-records`
và `abandonment`. Các thư mục thuộc root, mode 0700 và lock 0600. Overlay
tạo hai mount systemd theo PARTUUID, dùng `nosuid,nodev,noexec`, và sinh
`/etc/sbk-edge/horus-ota/media.json` từ cùng bảng phân vùng.
Hai mount SquashFS chỉ đọc `/run/horus/ota/slot-a` và
`/run/horus/ota/slot-b` cung cấp cây file đầy đủ cho bằng chứng reader.
Luồng cài đặt cần tháo mount của slot inactive trước lúc mở block device
độc quyền. Luồng thu hồi B8 mở lại cả hai mount để đối chiếu signed reader.
Root đối chiếu số phân vùng, LBA, dung lượng và mount ext4 với eMMC
đang chạy. Hai vùng được tạo trên ảnh file để kiểm quyền và ngân sách.
[Recipe](../../../tools/boards/sbk-edge-horus/horus_ota_bench_layout.py).

Pipeline Root mở staging ở chế độ inspect với owner lock, xác minh
bundle verity, đối chiếu đúng slot và scope rồi giữ bản ký số trong
archive theo generation trước install. Bộ trích chỉ đọc `boot.img`
và `rootfs.img` qua sandbox đã ghim, giới hạn theo signed size, kiểm
SHA-256 và chuyển tiếp qua descriptor sealed. Arm mở lại archive
theo job đã commit. Confirm kiểm archive đúng slot, trạng thái
Supervisor, startup file, PID, executable đã ký và các digest
hardware/config/data trước khi dùng health proof. Sau receipt
confirm, Root ghi last-good dùng record đã reserve. Đường phục
hồi chỉ đối chiếu misc và slot đã ổn định sau reboot.
[Pipeline Root](../../../apps/update-agent/horus_root_pipeline.cpp).

Kiểm native VMware dùng payload A/B lấy từ RKFW bench, chữ ký LAB và
thư mục ext4 thử. QEMU 8.2.2 trong VM cung cấp `virt`, SD và SDHCI PCI.
Môi trường này thiếu machine RK3562 và thiết bị eMMC phù hợp với bộ
nhận diện phần cứng của Root Horus. Chưa có kết quả boot, rollback và
replay B8 xuyên cùng `update.img`. Chưa bàn giao ảnh nạp.
[Manifest và log VMware](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-root-staging-vmware-20261214/checkpoint.json).

### Thành phần chạy trên Horus bench

Build development với `-DSBK_EDGE_ENABLE_HORUS_OTA_BENCH=ON` tạo target
`sbk-edge-horus-root`. Component CMake `HorusOtaBench` cài Root, sandbox
xác minh, script Supervisor và các unit. Drop-in của profile bench vô
hiệu hóa auto-confirm cũ khi `media.json` đã được cài. Supervisor dùng
cấu hình được bảo vệ
`/etc/sbk-edge/horus-ota/supervisor.json`, khởi động Manager từ profile
boot Horus và công bố bằng chứng process tại
`/run/horus/ota/supervisor/status.json`. Unit không phụ thuộc stdin.
Root dùng ba cấu hình startup cố định dưới
`/etc/sbk-edge/horus-ota/startup` và installed trust phiên bản 2.

`sbk-edge-horus-root status` đo eMMC và hai mount. `arm` mở đúng
reservation đã commit và archive ký số của slot inactive. `after-boot`
đối chiếu trial với receipt arm, CID, boot ID, boot generation và số lượt
thử. Intent và receipt install phiên bản 2 giữ digest hardware/config/data
của compatibility target để health gate dùng đúng bộ digest đã khóa lúc
install. Root từ chối dùng record thử nghiệm phiên bản 1 để xác nhận.
Sau một lần confirm đã ghi, Root có thể phục hồi receipt và last-good ở
stable boot phù hợp. Khi service xác nhận thất bại, unit retry chỉ yêu
cầu reboot nếu Root đo lại đúng eMMC và boot hiện tại vẫn là trial.
U-Boot giữ quyền tiêu ticket và chọn lại slot stable.

`sbk-edge-horus-root b8-close` nhận hai file root-owned trên p9
`control/b8-plan.json` và `control/b8-request.json`. Request chứa format
`sbk.edge.horus.b8-close.v1`, `candidate` theo cú pháp installed catalog,
`metadata_id`, `record_id`, `installation_operation` và `generation`.
Root giữ lease của stage cancellation, archive và journal `misc` trong
giao dịch. Root đọc trực tiếp FIT và rootfs ở hai slot, đối chiếu cả phần
đã ký lẫn phần đệm 0. Hai bản Manager phải có note đọc registry-v3 và B8.
Record last-good của slot đang chạy phải khớp receipt confirm, CID,
stable generation và hash các phân vùng. Nguồn B8 cần một lần confirm
thành công để tạo last-good. Worker Manager cần quyền sở hữu registry
trong lúc thu hồi. Replay kiểm cùng định danh đã lưu trong fence.
[Root](../../../apps/update-agent/horus_root_main.cpp) ·
[Nguồn B8 eMMC](../../../apps/update-agent/horus_branch_abandonment.cpp).

### Recovery A factory qua Root

`sbk-edge-horus-root recovery-a-check` kiểm chỉ đọc từ B ổn định. A phải
có reference factory generation 0. B phải có last-good khớp receipt confirm
và eMMC hiện tại. Registry phải hết maintenance sau B8. Root đối chiếu
nhánh COW, chữ ký archive và SHA-256 của FIT/rootfs mỗi slot, gồm phần đệm.

`recovery-a-arm` giữ khóa dùng chung với Web upload khi staging trống.
Root ghi intent lên p9, đối chiếu lại trạng thái và ghi hai vé A dưới
khóa journal `misc`, rồi flush, đọc lại và ghi receipt. Intent giữ boot ID,
generation, CID, hash journal, cặp ảnh, install-context, selection, registry
và last-good B. Lặp trong cùng boot chỉ trả kết quả đã arm khi cả hai vé
và receipt còn khớp. Các file thuộc Root nằm trong `/run/horus/ota/stage/control`.

Trên A trial, `after-boot` nhận recovery nếu arm receipt khớp generation.
`recovery-a-confirm` dùng cùng đường kiểm. Root xác minh boot ID mới, vé
đã tiêu, receipt arm, cặp slot, nhánh A cùng health tươi từ ba dịch vụ
đã ký. Manager giữ khóa ghi registry. Root ghim inode và digest của
registry, rồi kiểm lại trước khi ghi. Root lưu confirm intent, ghi và đọc
lại đúng sector stable của A.
Generation ổn định tăng một và record B vẫn còn. Nếu không đủ health thì
retry dùng các vé còn lại. Sau hai lượt, selector chọn B r27. Recovery
không ghi FIT, rootfs, COW registry hoặc receipt install của hai slot.

Hai rootfs r27 phát hành chưa có các lệnh trên. Chạy mới cần một đường
triển khai Root bảo trì đã được xác thực cho cả B ổn định và A trial.
Trên VMware, ELF Root mới đã ghi và đọc lại hai vé A. A boot trial rồi
dừng tại `recovery_health_deadline`. Kiểm tra sức khỏe yêu cầu ELF của
updater khớp component `update-agent` trong release đang chạy. Bản r27
đã ký chứa ELF cũ; checksum của ELF mới chạy từ `/run` chỉ ghi nhận đầu
vào fixture. Chưa có lượt Root confirm A thành công.

Trong ca không confirm, clone dùng hết hai vé A rồi tự trở về B r27
ổn định generation 2. Hậu kiểm giữ SHA-256 của hai cặp FIT/rootfs,
archive A0 và B1 r27, B8, registry, selection, install-context và mẫu dữ
liệu p8. B0 đã chuyển khỏi quota live trên clone. Guest 256 MiB còn ít
nhất 121.548 KiB MemAvailable, không ghi nhận swap hoặc OOM trong ca này.
[Bằng chứng VMware](../../../build/evidence/horus-r28-root-recovery-cp0-vmware/report.md).

#### Điều kiện cho đường bảo trì trên Horus đang chạy r27

Boot script đang dùng chọn FIT và rootfs A/B từ eMMC. Cần xác minh một
điểm vào bảo trì đã được boot chain hoặc thành phần đã xác thực của r27
tin cậy, dùng được từ B ổn định và sau reboot vào A trial. Tính năng OTA
ký số của r27 xác thực cặp FIT/rootfs trong job; cần bằng chứng riêng cho
việc xác thực và chạy ELF bảo trì mà vẫn giữ nguyên hai cặp đã cài.

Đã đối chiếu SHA-256 của `update.img`, B1 và A2 r27 với bảng checksum
cùng đợt. B1 và A2 dùng chế độ `system_ab`, khai báo
`compatible_fallback` và ghim cùng hash của component `update-agent`.
`installed-trust` v3 khai báo verifier cho gói OTA và trust theo từng
slot. `match_current` đối chiếu executable updater đang chạy với file
đã ghim của release hiện tại, cùng với ba service. Một chữ ký hợp lệ
của gói bảo trì riêng cần có thành phần trong boot chain hoặc trong r27
thực sự nhận và xác minh chữ ký đó trước khi thực thi.

Readback bộ r27 cho thấy `bootcmd` là `run sbk_select`, layout chỉ có
hai FIT A/B trên eMMC và DTB điều khiển đóng trong U-Boot không công bố
khóa FIT cho recovery riêng. Unit `after-boot` của A0 và B1 vẫn gọi
Root r27 từ SquashFS. Cả hai ELF khớp hash updater trong bằng chứng của
release. RAUC reader đóng sẵn trong r27 đã xác thực chữ ký archive A0 và
bundle B1 trên Ubuntu VMware ở chế độ ARM64 user-mode.
[Readback RKFW và RAUC](../../../build/evidence/horus-r27-signed-recovery-readback-vmware/readback.json).

Chưa xác nhận được điểm vào có thể xác thực và chạy recovery
mới trên cả hai lượt boot. USB Loader/Maskrom được ghi nhận cho thao tác
cứu hộ nạp ảnh. Phép đọc artifact này chưa xác minh cấu hình phần cứng
của Boot ROM, fuse hay khả năng boot recovery ký riêng qua USB.
[Hướng dẫn Loader/Maskrom của Forlinx, mục 5.1.2](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_Forlinx_Desktop22_04_User_Manual.html).

Nếu có điểm vào phù hợp, môi trường bảo trì phải xác thực manifest và
ghim đúng ELF Root trước khi chạy. Manifest cần ràng buộc mục đích recovery,
profile Horus, hai release và cặp phân vùng đang giữ. Lúc confirm vẫn
kiểm ba tiến trình Manager, Runtime và Connector theo release A0, boot
ID mới, journal ticket, receipt arm, trạng thái COW và độ tươi của health.
SD giữ vai trò lưu dữ liệu. Phạm vi này cần duyệt riêng trước khi triển
khai môi trường bảo trì và chain xác thực.

Trước khi đụng board, VMware cần từ chối manifest hoặc ELF sai, chạy A
confirm rồi reboot A ổn định, và trên một clone khác tiêu hết hai vé về
B r27. Hậu kiểm đối chiếu FIT/rootfs, A0, B1 r27, dữ liệu và replay B8.
Chạy tiếp Web B1 r28 từ A đã confirm, đo flash, RAM và kiểm OOM/swap.
Sau khi các bước này đạt bằng đường bảo trì dùng được trên Horus mới sao
lưu board, thực hiện recovery và kiểm rollback WAN qua HTTPS LAN.

### Cài gói B đã ký từ A2 r29 đã confirm

Luồng VMware dùng job OTA mới để cài lại slot B sau khi A2 r29 đã confirm.
`package_b1_quota_vmware.py --from-confirmed-r29` lấy FIT và rootfs B1 r27,
thay Connector bằng đúng ELF từ A2 r29, cấp release LAB riêng và đặt A2
r29 làm source và fallback. Tool yêu cầu platform, hardware, các contract
dữ liệu, mức bảo mật và hash Manager, Runtime, updater tương thích giữa
hai đầu vào đã được ghim. Release LAB dùng version kế tiếp để qua quy tắc
version hiện có của Root, giữ nguyên mức bảo mật, ABI và schema IEC104.

Web xác thực và tạo job mới. Root đã ký trong firmware giữ quyền ghi slot
đích, tạo installed reference và cấp hai vé trial. Root chạy `after-boot`
trên B để confirm theo health và nhánh COW. Nếu hết vé, boot selector trả
về A r29 đã confirm. API status compact chiếu job hiện tại, nên receipt
Web cũ cần lưu trước khi upload job mới. Installed reference và lịch sử
Root của A r29 tiếp tục là bằng chứng xác thực source.

Trên VMware, `retire-b0-after-r29` của helper OTA maintenance kiểm A r29
stable generation 3, job A2 terminal, bản ghi nhả lease Manager, đúng hai
cặp ảnh ký, hai last-good và inventory B0. Helper từ chối khi còn tham
chiếu B0, đồng thời giữ khóa staging, archive, reference và registry khi
di chuyển đúng archive B0 ra khỏi quota live. Helper chỉ nhận fixture
QEMU. A0, A2 r29, B1 r27 gốc và B8 được giữ lại. Gói B mới chiếm vị trí
archive vừa giải phóng sau khi Root chấp nhận cài.

`check_r29_signed_rollback_vmware.py` kiểm từ cùng bản sao đã arm B, gồm
nhánh B xác nhận và nhánh hết hai vé về A. Nó đọc lại FIT/rootfs, audit
SQLite với 256 mẫu pending và đối chiếu B8, các reference được giữ cùng
giới hạn archive. Cửa sổ health 190 giây dùng thời gian boot của guest.
Runner in job, cổng NTP fixture và SHA-256 của ảnh đã arm trước khi chạy
hai fork để có thể giữ checkpoint qua lượt QEMU.

Nếu sandbox chạy QEMU thiếu `debugfs` hoặc `unsquashfs`, chạy với
`--defer-audit`. Khi cả hai guest tắt, chạy trên host Ubuntu VMware với
`--disk` trỏ ảnh A nguồn, `--output` trỏ thư mục hai fork và
`--audit-existing-job` trỏ job vừa chạy. Chỉ chốt sau khi cả boot lẫn audit
đều đạt. [Kết quả 256 mẫu trên VMware](../../../build/evidence/horus-r29-signed-root-rollback/report.md).

Root ghim danh tính journal vào CID, PARTUUID và vị trí p10. Bản sao
eMMC từ Horus sang VMware dùng để đọc kiểm dữ liệu và ảnh. Để kiểm OTA
tích hợp, dựng journal trên fixture bằng B1 r27/B8 và A2 r29 đã ký, sau
đó nạp 256 hàng vào SQLite của fixture khi guest đã tắt. Giữ nguyên
lineage của fixture và kiểm hash các hàng pending cùng cursor/expired.

Đây là luồng cài gói B đã ký qua Root hiện có. Điểm vào
`rollback` cho ảnh đã confirm và đường thu hồi B0 trên Horus thật là các
phạm vi kiểm riêng.

Proof Manager có thể hết hạn giữa ghi slot và công bố installed
reference. Trong lượt dựng fixture, khi Root đã phát receipt ghi slot,
runner khởi động lại Supervisor để Manager phát proof mới rồi gọi
`publish-installed` cho đúng job. Root kiểm lại receipt, slot và proof
trước khi công bố. Cửa sổ theo dõi quota ở boot ổn định dùng thời gian
monotonic của guest để đếm 210 giây, vì thời gian chạy mỗi lần đọc health
thay đổi theo tải QEMU. Hai nhánh chỉ chốt sau khi có kết quả đọc lại
SQLite, receipt B8 và hash FIT/rootfs của cả hai đĩa đã tắt.

#### Phương án thu hồi riêng B0 trên A2 r29

Fixture VMware có chế độ bootstrap riêng cho quy trình này. U-Boot của
fixture yêu cầu chữ ký cấu hình FIT bao phủ kernel, DTB và initramfs.
Initramfs mang đúng chương trình OTA maintenance và yêu cầu `retire-b0`.
Yêu cầu ghim profile, PARTUUID p10, A2 r29, B1 r27, tên archive B0 và SHA-256
của chương trình. Chế độ này không thay updater trong FIT/rootfs đang cài
và giữ guard từ chối thiết bị vật lý.

Owner đối chiếu boot A ổn định, dừng Supervisor và giữ các khóa staging,
registry, slot và reference trong lúc kiểm inventory và đổi tên B0.
P10 cần ít nhất 512 KiB và 8 inode trống dưới các khóa này. Intent trên p9
ràng buộc SHA-256 của yêu cầu. Khi bị ngắt sau khi tách thư mục archive,
boot FIT kế tiếp cùng yêu cầu đối chiếu lại intent và hoàn tất chuyển
reference. B0 cùng reference còn ở vùng cách ly để đọc lại. A0, A2 r29 và
B1 r27 gốc vẫn nằm trong danh mục live.

`check_r29_signed_rollback_vmware.py` nhận `--retirement-owner` cùng
`--recovery-uboot`, `--recovery-mkimage`, `--recovery-keys` và
`--recovery-untrusted-keys`. Runner dùng khóa LAB tạm và kiểm FIT thiếu chữ
ký, sai khóa, yêu cầu sai profile, staging lock đang bận và B0 còn tham
chiếu. Sau hai lần boot FIT cho ca ngắt và phục hồi, runner dùng Web để
arm đúng bundle B. Hai fork từ cùng ảnh đã arm kiểm confirm B và hết hai
vé về A. Dùng `--audit-existing-job` cùng `--audit-signed-bootstrap` để
đối chiếu B0 cách ly, archive, B8 và mẫu IEC104 trên hai ảnh đã tắt.
Kết quả VMware không cấp quyền dùng khóa LAB hoặc chạy helper trên Horus.

CP1–CP3 đã đạt trên Ubuntu VMware. Từ cùng checkpoint đã arm, Web ghi
`confirmed` cho B ổn định generation 4 và `rolled_back` cho A ổn định
generation 3 sau khi hết hai vé. Hai nhánh giữ đủ 256 mẫu IEC104 gốc,
B8 và hai archive live mỗi slot.
[Kết quả và log](../../../build/evidence/horus-r29-b0-owner-cp0/report.md#cp3--web-ota-b-confirm-và-hết-vé).

Horus đang ở A2 r29 ổn định generation 3. Archive B trên p10 giữ B0 và
B1 r27 gốc, đã chạm trần hai mục. VMware đã kiểm job OTA B mới sau khi
fixture thu hồi B0 ở lượt trước.
[Bằng chứng VMware và COM9](../../../build/evidence/horus-r29-signed-root-rollback/report.md#cp3--kiểm-lại-từ-ảnh-đã-lưu-ngoài-ram).

CP0 đã kiểm trên Ubuntu VMware và đọc chéo bản lưu eMMC của Horus. Root
A2 r29 từ chối lệnh thu hồi, còn U-Boot/FIT và ba biến chọn boot A/B
khớp đường đã audit của r27. Chưa có điểm vào bảo trì r29 được xác minh
cho tác vụ này trên Horus. Các bước dưới đây là điều kiện triển khai
riêng cho thiết bị.
[Bằng chứng và phương án bootstrap](../../../build/evidence/horus-r29-b0-owner-cp0/report.md).

Đối chiếu tiếp trên Ubuntu VMware xác nhận `u-boot/uboot.img` của SDK
Forlinx Linux 6.1.118 R1 khớp toàn bộ vùng U-Boot 4 MiB của bản lưu r29.
FIT chứa U-Boot, ATF và control DTB khai báo thuật toán ký cấu hình
RSA/SHA-256 nhưng không chứa giá trị chữ ký trong nút đó. Điểm vào
recovery còn cần policy khóa trong bootloader được chuỗi khởi động của board
chấp nhận. Cần xác định verifier và quyền ký bản U-Boot thay thế, cùng
đường phục hồi qua bản đã xác thực nếu ghi bị gián đoạn. Tài liệu OTG
của Forlinx chứng minh cơ chế nạp từng phân vùng trong Loader, phạm vi
chữ ký và policy chấp nhận của Horus vẫn cần bằng chứng riêng.
[Đối chiếu đường cập nhật U-Boot](../../../build/evidence/horus-r29-b0-owner-cp0/report.md#xác-minh-đường-cập-nhật-u-boot-có-xác-thực).

1. **CP0 · Điểm vào.** Đối chiếu các điểm vào được tin cậy từ chính
   FIT, rootfs và policy A2 r29 đang cài, đồng thời rà điểm vào bảo trì
   trên BSP. Lệnh Root hiện chưa có tác vụ thu hồi B0 và helper hiện tại
   chủ động giới hạn ở fixture. Nếu không tìm thấy đường thực thi bảo
   trì có xác thực dùng được khi quota B đã đầy, dừng trước khi ghi và
   trình phương án khởi động bảo trì ký riêng để duyệt bổ sung. Giữ guard
   của fixture và mức xác minh của Root.
2. **CP1 · Giao dịch owner.** Sau khi xác minh đường vào, bổ sung bước
   preview và thu hồi riêng B0 trong Root/installed archive. Phạm vi dự
   kiến gồm `apps/update-agent/horus_root_main.cpp`, lớp installed archive,
   fixture `sbk-horus-ota-maintenance-lab.py` và runner
   `check_r29_signed_rollback_vmware.py`. Ghim CID, PARTUUID p10, A r29
   stable, không trial/job đang chạy, danh tính và SHA-256 của leaf và
   reference B0. Phân biệt A0 với B0 theo slot, generation và archive job
   vì hai bản factory có thể cùng manifest. Dừng nhận job và giữ khóa
   staging, registry, archive và reference theo trật tự owner. Soát
   selection, install-context, last-good, metadata, Root journal, B8 và
   staging. Chỉ khi hết tham chiếu mới lưu intent bền vững và chuyển
   đúng leaf/reference B0 ra khỏi danh mục live. Readback và `fsync` trước
   khi ghi receipt. Cùng operation gọi lại phải hoàn tất hoặc báo đã xong
   an toàn. Bản cách ly trên p10 còn chiếm chỗ vật lý, nên phải đo đủ byte
   và inode cho archive B mới, receipt và phần dự trữ ext4. Nếu thiếu thì
   dừng để chọn phương án sao lưu và reclaim riêng.
3. **CP2 · Ubuntu VMware.** Dùng fixture A2 r29 đã confirm, journal do
   model tự tạo, đủ hai archive B và 256 mẫu đối chứng. Dùng cùng entry
   và giao dịch dự kiến cho Horus. Kiểm từ chối với tham chiếu B0, sai
   hash hoặc định danh p10, job tranh khóa và thiếu chỗ. Cắt lượt giữa
   intent, hai lần chuyển và receipt, kiểm resume sau boot và bảo vệ kho
   trước job mới. Hậu kiểm trước OTA giữ nguyên FIT/rootfs hai slot,
   boot state, A0, A2 r29, B1 r27 gốc, B8 và 256 mẫu theo hash. Sau đó
   chạy Web với đúng gói B đã đạt. Tách hai nhánh từ một lần arm, kiểm
   B `confirmed` và hết hai vé về A `rolled_back`, cùng health IEC104
   tối thiểu 190 giây và hash, cursor, expired, receipt B8 sau tắt guest.
   Giữ 256.000.000 byte flash và guest 256 MiB, ghi MemAvailable, swap
   và OOM. Layout, schema dữ liệu, CA và gói B đang giữ được dùng lại.
4. **CP3 · Horus.** Chỉ áp dụng sau khi CP2 đạt. Kiểm COM9, HTTPS,
   NTP/health, danh tính eMMC và số mẫu. Sao lưu nhất quán các vùng liên
   quan và SQLite ra ngoài board, đối chiếu SHA-256 và đường phục hồi.
   Preview rồi thu hồi riêng B0. Đối chiếu receipt, còn đúng B1 r27 gốc
   trong danh mục B và còn đủ chỗ. Khi đó mới upload gói B ký qua Web,
   theo dõi Root arm và xác nhận B, sau đó audit 256 mẫu, B8, SD và
   journal eMMC. Bàn giao riêng kết quả VMware và Horus.

### Khởi tạo kho ký số A/B

`horus_ota_factory.py trust` ghi CA công khai LAB, platform policy và
installed trust v2 vào rootfs trước khi đóng SquashFS. Trust ghim SHA-256
của reader, sandbox, `unsquashfs` và CA. Signing key thuộc máy ký.
`seed` nhận p10 ext4 mới từ recipe layout, registry revision 1 do Manager
khởi tạo, cùng bộ RAUC verity v3, FIT và SquashFS cho từng bootname A/B.
Recipe đối chiếu chữ ký, bootname, kích thước và SHA-256 của FIT/rootfs,
policy và bốn ELF ARM64 bên trong rootfs. Hai reference v2 có generation
0 và cùng ràng buộc lineage gốc từ registry Manager. `install-context.json`
và `selection.json` dẫn tới hai manifest đã đọc lại.

Recipe chỉ thao tác trên ảnh ext4 dạng file. Nó tạo bản sao p10,
chạy `e2fsck -fn`, đọc lại UID/GID, mode và SHA-256 của từng record và
bundle trước khi thay file đích. Cần giữ chỗ cho hai thế hệ bundle tiếp
theo và dự trữ ext4. Hãy tạo layout mới khi dựng lại factory; seed chặn
ghi đè kho đã khởi tạo. FIT/rootfs trong ảnh nạp cần có phần đuôi phân
vùng bằng 0 để qua kiểm tra readback toàn vùng.
[Recipe factory](../../../tools/boards/sbk-edge-horus/horus_ota_factory.py).

### Staging qua Manager và công bố installed reference

Root đọc `control/incoming.raucb`, `control/install-request.json` và
`control/install-plan.json` trên p9. Request có format
`sbk.edge.horus.install-request.v1`, catalog identity của bundle,
`metadata_id`, `record_id`, `installation_operation` và `generation`.
`stage-candidate` nạp bundle vào staging owner và xác minh release.
`reserve-install` đối chiếu hai slot đang giữ và dành chỗ cho metadata,
intent và receipt. Supervisor `--horus-prepare-manager` chạy qua hai
phiên Manager độc quyền, nhận scope từ `manager-hold.json` và
`manager-prepare.json`. Bộ đọc startup dùng chung của Root cho pha
prepare và `b8-close` chấp nhận schema Manager v1 và v2. Cả hai phiên bản
đi qua cùng kiểm tra file đã pin, UID/GID Manager, đường dẫn registry,
nhánh, install-context, selection và abandonment theo metadata đang mở.
Root lưu phạm vi dữ liệu fork của B8 qua kênh
prepare hiện có trước khi Supervisor ghi marker `admitted`.

Supervisor `--horus-install-services` mở Manager với scope chỉ truy vấn
trong `manager-install.json`, đồng thời đo Manager, Runtime và Connector
đang chạy. Mọi phiên Manager bench dùng cùng khóa owner. Root dùng ba
client CURVE `prepared`, `source` và `catalog` từ `manager-update.json`
để kiểm bản prepare, source hold và catalog thật. Root kiểm manifest,
các phiên bản config đích và trạng thái startup, rồi tháo mount chỉ đọc
của slot inactive để ghi FIT/rootfs. Supervisor giữ khóa stage và marker
`installing` khi chạy `--horus-install-prepared`.

Sau khi mount lại slot đích, Root giữ khóa `misc` và đọc lại cả cặp
FIT/rootfs theo install receipt. Root kiểm ELF đã ký, note reader
registry-v3/B8, thiết bị eMMC của mount và bằng chứng Manager trước khi
công bố reference bất biến và commit install context/selection. Lệnh
`publish-installed` tiếp tục công bố từ receipt trên stable boot cùng
media. Lệnh `arm` yêu cầu metadata đã commit trước khi lập trial.

Profile bench cần startup của ba dịch vụ, registry trên `/data`, profile
hardware LAB Horus, cấu hình catalog và IPC theo từng thiết bị. Firmware
dùng Python 3.11.8 rút gọn và SquashFS XZ với block 1 MiB để vừa slot.
QEMU user-mode kiểm payload ARM64 và VMware kiểm ext4, GPT/RKFW cùng
các mô hình Root/Manager. Đường boot, rollback và replay B8 đi qua
eMMC của Horus cần được chạy trên board sau khi hoàn tất provisioning.

### Provisioning và vòng đời job trên Horus R1

Recipe `horus_ota_deployment.py` tạo cấu hình startup và p8 cho profile
Horus LAB. Registry revision 1 do helper Manager chạy dưới UID 1101 tạo.
P8 giữ store và registry gốc. Cùng registry đó xác định hai dòng `selection`
gốc trên p10. Startup, hardware và phiên bản time policy ban đầu được đóng
vào cả hai SquashFS. Mỗi lần flash đầy đủ thay p8, p9 và p10. Lưu dữ liệu
bench cần giữ trước khi dùng Programmer. Đợt OTA qua inactive slot dùng
lại p8 trên board.

Khi p8 mount, service provision tạo CURVE riêng theo thiết bị và publish
cả cây credential qua một lần rename. Lần boot sau kiểm quyền và dùng lại
các khóa đã có. Manager, Runtime, Connector và ba client Root chỉ nhận
private key của đúng endpoint. Recipe factory tạo CA công khai `ca.pem`
với mode `0600` để đáp ứng hợp đồng file keyring của verifier. Bước seed
kiểm keyring trong SquashFS từng slot và bước đóng RKFW kiểm lại file
thường, quyền `0600` và UID/GID `0:0` trên cả hai rootfs đã unpack.
Peer Modbus TCP FC04 và listener IEC104 chỉ bind loopback. Peer phục vụ một điểm đo
LAB để kiểm liveness của đường dịch vụ. Runtime bỏ qua UART tùy chọn
khi polling không dùng cổng đó. Time Manager dùng nguồn Linux thực.

Lượt R3 thay R2 sau khi boot board phát hiện lúc unpack SquashFS dưới
umask `077` đã bỏ quyền group/other ngoài phạm vi. Khi dựng lại rootfs
bằng `unsquashfs` không đặc quyền, R3 chỉ dùng umask `000` trong subshell
trích rootfs dưới scratch riêng. Khi tạo khóa hoặc ký, dùng umask `077`.
Đối chiếu mode và UID/GID bằng `unsquashfs -lln` trên hai SquashFS đọc lại
từ RKFW. Trong 4.462 mục mỗi rootfs, quyền `ca.pem` là thay đổi duy nhất.

VMware đọc lại 10 phân vùng RKFW. Guest ARM64 dùng từng rootfs làm
initramfs và đọc p10 từ mô hình GPT chỉ đọc. Verifier C++ kiểm factory A/B
trên p10, sandbox xác minh factory A/B, B1 và A2 trên mỗi rootfs. Cả hai
rootfs qua provisioning mạng, kiểm cấu hình NetworkManager/sshd và đọc
FC04 từ meter chạy dưới UID 1102. Dùng `update.img`, bundle và SHA-256
manifest cùng bộ R3 khi kiểm tiếp trên board.
[Biên bản bàn giao R3](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-bench-permissions-r3-20261214/checkpoint.json).

Để thử với bộ `update.img`, bundle và manifest cùng đợt, đọc trạng thái
Root trước. Tên `H` và `S` dưới đây rút gọn đường dẫn trên console root
bench. Dùng bundle đã xác minh SHA-256 từ USB mount chỉ đọc. Mỗi bundle
khoảng 51,1 MB, lớn hơn toàn bộ p8 userdata 48 MiB. Đặt biến `USB`
theo điểm mount thực tế. Supervisor sao bundle vào p9 khi tạo job.
`B1` nhắm B khi đang chạy A. `A2` nhắm A sau khi B1 đã xác nhận và boot
ổn định. Sau mỗi lần nạp factory, khôi phục cấu hình NTP bench đã xác
minh vào `/data/os/chrony/sources.conf`. Đối chiếu `chronyc tracking`
và trạng thái Supervisor trước khi bắt đầu install.

```sh
H=/usr/libexec/sbk-edge/sbk-edge-horus-root
S=/usr/libexec/sbk-edge/sbk-edge-supervisor.py
C=/etc/sbk-edge/horus-ota/supervisor.json
P=/usr/bin/python3
USB=/run/horus-usb
"$H" status
"$P" -I -B "$S" --horus-job-inputs "$USB/B1.raucb" '<SHA-256 manifest B1>' B
"$H" stage-candidate
"$H" reserve-install
systemctl stop sbk-horus-ota-supervisor.service
"$P" -I -B "$S" --horus-prepare-manager
install -d -m 0750 -o root -g root /run/horus/ota/supervisor
```

Chạy `"$P" -I -B "$S" --horus-install-services "$C"` trên một phiên
console root để giữ Supervisor install chạy. Khi status xác nhận đủ ba
tiến trình, chạy `"$P" -I -B "$S" --horus-install-prepared` trên phiên
root thứ hai. Root công bố
`horus_ota_installed` sau khi commit reference. Nếu chỉ mất bước công bố
sau khi đã ghi receipt, dùng `"$H" publish-installed` với cùng job và
Supervisor install còn chạy. Dừng phiên install sau đó. `"$H" arm` đặt
lịch hai lượt trial. Reboot để kiểm mỗi kịch bản đã chọn, rồi lấy `status`
và journal của `sbk-horus-ota-root.service` theo boot ID.

Với bài rollback qua timeout health, rút các đường mạng tới NTP sau khi
arm và trước reboot. Profile dùng giờ Linux được xác minh và không dùng
RTC để thay điều kiện đồng bộ. Theo dõi console serial qua hai lượt B
và lượt A ổn định, rồi nối mạng lại. Với bài confirm/B8, giữ đường NTP
hoạt động ngay từ lúc boot để Supervisor có nguồn giờ hợp lệ.

Sau khi B đã confirm, reboot thêm một lần để vào B ổn định. Nếu cả hai
lượt trial của B hết, U-Boot chọn A ổn định. Từ slot ổn định, trong khi
Supervisor thường đang chạy, tạo scope nhả hold bằng
`"$P" -I -B "$S" --horus-release-inputs`. Dừng Supervisor thường và chạy
`"$P" -I -B "$S" --horus-release-source`, sau đó khởi động lại Supervisor.
Root giữ khóa `misc`, đo hai slot và đối chiếu receipt đúng job. Nhánh
confirm cần last-good đã đọc lại. Nhánh fallback cần bằng chứng hai
ticket đã tiêu, đúng CID và đúng generation. Khi Manager đã lưu release,
Root lưu receipt rồi dọn staging. Lần chạy lại tiếp tục dọn từ receipt.
`--horus-job-inputs` cho job mới sau khi marker cũ đã được dọn.

Để kiểm B8, trước hết xác nhận được một lượt B1 và nhả hold. Chuẩn bị A2
đến hết `--horus-prepare-manager`. Chạy `"$P" -I -B "$S" --horus-cancel-prepared`
để lưu input replay và marker hủy. Khi Supervisor thường đã dừng, chạy
`"$H" b8-close` hai lần với đúng input. Lưu kết quả lần đầu và replay,
đối chiếu slot đang chạy, số ticket và generation trước/sau. Giữ marker
hủy trong lúc đo replay và kiểm `"$H" reserve-install` từ chối job đã hủy.
Dùng ảnh factory sạch cho lượt B1 xác nhận sau bài rollback để giữ chỗ
archive cho lượt tiếp theo và tách log của hai bài kiểm.

## Chọn và xác nhận slot

- Bộ chọn giữ hai bản ghi slot ổn định có CRC trong `misc`. Firmware
  khởi tạo A ổn định và hai lượt trial trống. Lệnh lab của root
  `horus-bootctl arm B` đặt hai lượt thử cho B khi hệ thống đang chạy A
  ổn định. Cơ chế tương tự để thử A từ B. Lệnh chỉ đặt lịch thử slot.
- Trước khi nhảy vào FIT trial, U-Boot xóa một lượt thử rồi đọc lại
  sector đã xóa. Nếu đọc/ghi lượt thử thất bại, bộ chọn dùng slot ổn định.
  Nếu FIT trial trả lỗi, bộ chọn thử slot ổn định ngay. Nếu hai lần boot
  thử bị reset hoặc không xác nhận, lượt sau chọn slot ổn định.
- Service xác nhận kiểm rootfs chỉ đọc, đúng thiết bị của slot chạy,
  `/data`, `sbk-data.service` và NetworkManager. Hai bản ghi ổn định và
  hai lượt thử nằm ở các offset khác nhau, cách 64 KiB. Xác nhận ghi và
  đồng bộ một bản ghi mới rồi đọc lại. Nếu một bản ghi lỗi CRC, dùng
  bản còn hợp lệ. Hành vi khi cắt nguồn trên eMMC thật cần kiểm trên board.
- Kernel dùng thời hạn panic và root delay hữu hạn. Pre-init reboot
  khi phát hiện lỗi trong trial. PID 1 cấu hình watchdog nếu driver và
  phần cứng đáp ứng. Cần thử treo trước PID 1 trên board để biết watchdog
  bắt đầu bảo vệ từ thời điểm nào.
- Stage được provision ext4 và dành cho updater tương lai. Bản này
  triển khai rollback lab giữa hai hệ điều hành cài sẵn, phần nhận gói
  OTA có chữ ký và ghi inactive slot chưa tích hợp.

## Chạy build

Windows giữ recipe và layout. Ubuntu VM dùng BSP đã chuẩn bị, baseline
`linux61-r1-base-04`, headless `horus-r1-headless-05` và host toolchain
từ lượt headless. Runner so hash đầu vào, biên dịch boot-state tool
ARM64, build FIT, đóng RKFW và mở lại để so payload. Dùng tên output mới.

```bash
repo=/mnt/hgfs/sbk_ok3562_repo
out=/mnt/hgfs/sbk_horus_artifacts
python3 -B "$repo/tools/boards/sbk-edge-horus/build_linux61_ab.py" \
  --prepared-work "$SBK_PREPARED_WORK" --toolchain "$SBK_HEADLESS_HOST" \
  --baseline "$out/linux61-r1-base-04" --headless "$out/horus-r1-headless-05" \
  --repo-commit "$SBK_REPO_COMMIT" --output "$out/horus-r1-compact-ab-new"
```

Đã kiểm GPT chính và dự phòng trên file đĩa 256.000.000 byte, so từng
payload khi đọc lại từ GPT, đọc lại FIT và giải nén kernel để đối chiếu
hash, kiểm filesystem và ARM64 userspace qua QEMU. Bộ kiểm recipe
51/51 gồm mẫu lỗi ghi lượt thử, thử hai lần rồi chọn A trong mô hình
shell, và bản ghi C bị lỗi CRC trên file test. Chưa chạy U-Boot này
trên board, chưa kiểm boot A/B, reset, watchdog hoặc mất nguồn thật.
Windows đã đọc lại firmware và so SHA-256 cùng snapshot recipe. HEAD
Windows `3a1c988`, build từ working tree, chưa commit/CI. Lượt 02 lấy
UUID phân vùng trực tiếp ở U-Boot và kiểm thiết bị root thực tế trước
khi xác nhận boot. Giữ log và manifest lượt 01 để truy vết.

## Nạp và kiểm bench

Lần nạp layout mới ghi lại GPT và userdata. Sao lưu dữ liệu ra ngoài
board trước. Đưa OK3562-C vào **LOADER** và chọn **Upgrade Firmware →
Firmware → update.img → Upgrade** trong RKDevTool v3.37. Dùng COM9 để
xác nhận log `SBK_STABLE slot=A`, sau đó kiểm `/proc/cmdline` có
`sbk.slot=A`, `sbk.trial=0`, và `/data` mount từ userdata mới.

Từ phiên root trên bench, `horus-bootctl status` đọc trạng thái.
Để thử fallback, tạo marker root-owned
`/data/os/horus-lab-reject-trial`, chạy `horus-bootctl arm B` rồi reboot.
Kỳ vọng COM9 báo hai lượt thử B rồi quay về A, dữ liệu dưới `/data` vẫn
đọc được. Bỏ marker khi kiểm xác nhận thành công. Phiên `sbk-maint` chỉ
dùng để đọc tình trạng. Các thao tác trial cần phiên root được cấp trên
console lab.

[Firmware](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/SHA256SUMS) ·
[Log build](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-02/build.log)

## Kế hoạch DTS riêng cho Horus

Đã duyệt và thực hiện CP0–CP2 trên Ubuntu VMware. Mốc so sánh là
`horus-r1-compact-ab-02`. Manifest cho thấy hai slot dùng cùng kernel, và
mỗi DTB có `bootargs` trỏ đúng PARTUUID của slot tương ứng. Cần giữ mốc
này để có thể đối chiếu một thay đổi DTS riêng. Phần tối ưu bắt đầu từ
`OK3562-C-linux.dtb` của BSP R1 đã pin và DTS tương ứng.

| Mốc | Việc làm và điều kiện qua |
| --- | --- |
| **CP0 · Chốt node và phụ thuộc** | Ghi rõ revision carrier. Lập bảng node giữ/tắt, kiểm `compatible`, console `ttyFIQ0`, eMMC, hai GMAC/PHY, UART2/UART9, RTC, watchdog, USB recovery và clock/regulator/pinctrl dùng chung. Đối chiếu switch và mapping RS485 từ đúng revision trước khi ghi `hardware.json`. Với chức năng chưa rõ dùng chung như GPIO, CAN và SD, giữ theo kết quả rà phần cứng. |
| **CP1 · Biên dịch DTB ứng viên** | Đặt patch DTS riêng dưới `packaging/buildroot/board/horus-r1-compact-ab/`. Dự kiến cập nhật `build_linux61_ab.py`, phần `boot_fit` dùng chung và unit recipe liên quan. Compile bằng toolchain BSP R1 trong cây riêng. Kiểm chênh lệch node bằng `dtc`/`fdtget`; payload kernel, rootfs, loader và layout giữ theo baseline. Kiểm patch/DTB sai nguồn, sai model hoặc thiếu node bắt buộc bị từ chối. |
| **CP2 · Đóng gói và kiểm trên VM** | Đóng cùng DTS ứng viên vào hai FIT, giữ `bootargs`/PARTUUID theo từng slot. Mở lại RKFW/GPT/FIT, kiểm cả hai payload và tính trần 256.000.000 byte cho file và toàn layout. Chạy các ca recipe A/B bị ảnh hưởng. Xuất `update.img` với build ID mới và kèm manifest, log, SHA-256. |

Giữ tương thích layout và schema dữ liệu. Gate board gồm boot A, `/data`,
hai Ethernet, RS485, RTC, watchdog, thử B và fallback A, rồi đường cứu
USB Loader/Maskrom. Dùng log COM9 của bản `compact-ab-02` làm mốc khi có.
## Kết quả DTS tối giản trên Ubuntu VMware

Build LAB `horus-r1-compact-ab-dts-01` áp overlay
[`horus-ok3562-c-minimal.dts`](../../../packaging/buildroot/board/horus-r1-compact-ab/horus-ok3562-c-minimal.dts)
lên DTB đã xác minh của từng slot. Overlay đặt `status = "disabled"` ở
31 node đang khả dụng của cụm hiển thị, hai chip cảm ứng, các đầu camera
và đường CSI/CIF/ISP, card RK809 audio và cổng SAI của nó. Giữ controller
I²C chung với RTC RX8010 và bộ mở rộng GPIO PCAL6524. Console `ttyFIQ0`,
eMMC, hai GMAC/PHY, UART2/8/9, USB, watchdog, CAN, các node pinctrl,
regulator và clock được giữ theo cây gốc.

`build_linux61_ab.py --dts-parent <thư-mục-compact-ab-02>` yêu cầu
manifest và firmware gốc đã pin bằng SHA-256. Recipe biên dịch overlay
bằng `dtc` của BSP rồi áp bằng `fdtoverlay`. Phép so toàn bộ cây
sau chuẩn hóa xác nhận chỉ các thuộc tính `status` đã duyệt đổi.
Hai cây kết quả chỉ khác bootargs theo slot. Mỗi FIT tiếp tục dùng kernel
LZ4, resource, template Rockchip zboot, PARTUUID và bootargs của slot gốc.
Không có migration schema hay đổi layout. Build ID mới nằm trong manifest
ngoài. Metadata trong SquashFS vẫn thuộc `horus-r1-compact-ab-02`
vì rootfs được giữ byte-for-byte.

| Mốc | Kết quả |
| --- | --- |
| **CP0** | Đối chiếu đúng model/compatible của BSP Forlinx OK3562-C R1, alias UART/eMMC/GMAC và phụ thuộc của ngoại vi. Revision carrier, switch và mapping RS485 vật lý chờ kiểm bench. |
| **CP1** | 6/6 ca native đạt. Trên hai FIT gốc, kiểm đủ 31 thay đổi status và giữ 18 node trọng yếu. CP1 compile cùng DTC BSP R1 1.6.1 `g0a3a9d34`. |
| **CP2** | 57/57 ca recipe đạt. Mở lại RKFW và hai FIT, xác minh checksum từng payload, cả hai kernel đã giải nén và hai rootfs khớp byte so với mốc. Kiểm GPT chính/dự phòng, SquashFS, ext4 và smoke ARM64 user-mode trên rootfs. Hai tệp phân vùng thay đổi là `boot.img` và `boot_b.img`. |

Ảnh **201.914.954 byte**, layout gồm GPT dự phòng **247.480.832 byte**.
SHA-256 ảnh `ae98abdb5741b2a921bf71a42826c1d69d67a18fbfb94996b02a5fbb639e2328`.
CP2 chạy trên VM, chưa có kết quả boot U-Boot/SoC, rollback, watchdog và
RS485 trên board. Boot bench dùng danh sách phía trên và đối chiếu DTB
đang chạy trước khi kết luận từng đường phần cứng. Bản này là ảnh LAB,
chưa tích hợp installer OTA ký.

[Firmware DTS](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/build-manifest.json) ·
[SHA-256](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/SHA256SUMS) ·
[Log build](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/build.log) ·
[Bằng chứng đọc lại](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-compact-ab-dts-01/evidence/cp2-final-readback.log)

## Horus R1 · UUID rootfs trong resource FIT

Sau khi khôi phục GPT và môi trường U-Boot của ảnh `compact-ab-dts-01`,
board boot qua `SBK_STABLE slot=A` và mount `userdata` tại `/data`.
Qua COM9, `part uuid mmc 0:5` và `0:7` trả UUID đầy đủ. Biến U-Boot
`bootargs` trước khi gọi `boot_fit` cũng có UUID đầy đủ. Linux lại nhận
`root=PARTUUID=614e0000-0000`, tiền tố chung của A và B. Mở resource của
FIT đã ghi cho thấy `/chosen/bootargs` trong `rk-kernel.dtb` vendor chứa
chính tham số đó. [Log COM9 trước bản sửa](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-dts-pl10-bench-20261211-r1/readback-support/com9-slot-a-after-env.log).

Recipe DTS bỏ đúng một token `root=PARTUUID=614e0000-0000` ở DTB vendor
trong resource của mỗi FIT. Recipe kiểm cấu trúc RSCE, giới hạn vùng dữ
liệu và checksum các mục trước khi sửa. Recipe giữ vị trí mục, cập nhật
độ dài DTB và checksum SHA-1 của mục này rồi tạo lại SHA-256 cho thành
phần resource của FIT. DTB Linux vẫn mang PARTUUID đầy đủ theo slot.
So manifest trước/sau xác nhận hai payload thay đổi là `boot.img` và
`boot_b.img`, dùng cùng vùng GPT và UUID rootfs.

Ngày 11/12/2026, Ubuntu VMware chạy 60/60 ca native. Hai FIT đã được
mở lại bằng công cụ BSP để đối chiếu DTB, checksum từng lớp, vị trí
sector, hai logo và kernel. Repack cũng kiểm GPT/SquashFS/ext4 trên file
đĩa và smoke QEMU ARM64 user-mode trên rootfs. Gate boot và rollback
của bản sửa chờ bench Horus. [Manifest bàn giao](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/handoff.json) ·
[Log kiểm FIT](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/evidence/fit-readback.log).

Ảnh RKFW đầy đủ đóng lại từ đúng hai FIT đã nghiệm thu và các payload
của ảnh `compact-ab-dts-01`. Gói có loader, tham số GPT, `env`, `misc`,
hai cặp boot/rootfs, `userdata` khởi tạo và `ota_stage`. Lượt mở lại
trên Ubuntu VMware đối chiếu SHA-256 toàn bộ payload và kiểm mô hình
GPT. [Ảnh update.img](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-r1/update.img) ·
[Manifest full](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-r1/build-manifest.json).

Gói full trước có mục `env` trong package-file. Lượt Upgrade trên Windows
báo `Gpt=0` và readback eMMC cho thấy sector protective MBR bị xóa trống.
Gói `full-gpt-r2` dùng tên mục `ENV` để công cụ chọn đường tạo GPT.
Afptool ánh xạ payload `env.img` vào LBA `0x6000` và GPT giữ nhãn
`env` từ parameter. Kiểm offline bằng công cụ BSP cho `gpt=1`, PMBR
`55 AA`, CRC GPT chính hợp lệ, đầy đủ PARTUUID hai rootfs và đúng SHA
cả chín payload khi đọc theo LBA. Nghiệm thu trên Windows cần xác nhận
`Gpt=1` và đọc lại cả GPT chính, GPT dự phòng sau Upgrade. [Gói full-gpt-r2](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/update.img) ·
[Manifest](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/build-manifest.json).

Lượt Upgrade `full-gpt-r2` trên Horus ngày 11/12/2026 báo `Gpt=1`
và thành công. COM9 xác nhận kernel đọc p1–p9, chọn A ổn định với
PARTUUID đầy đủ, mount rootfs p5 chỉ đọc và userdata ext4 trên p8.
Readback trực tiếp trên Linux xác nhận `/data` ext4 `rw` đúng p8
ở A. Lượt boot FIT B trực tiếp xác nhận PARTUUID B đầy đủ, rootfs p7
và `/data` vẫn ext4 `rw` trên p8. Sau khi arm B từ A, hai lượt trial
đã boot B trên p7. Health check từ chối xác nhận trong ca có marker LAB.
Board tự reboot sau mỗi lượt rồi chọn A. Trạng thái cuối là
`running=A trial=0 stable=A generation=1 attempts_left=0` và `/data`
ext4 `rw` trên p8. Người chạy bench đã xác nhận dọn
`/data/os/horus-lab-reject-trial`. Bản ghi PMBR/GPT riêng sau nạp còn chờ kiểm.
[Log rollback](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-rollback-b-b-a.log) ·
[Log Upgrade](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/rkdevtool-full-gpt-r2-upgrade.log) ·
[Log COM9 A](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-full-gpt-r2-slot-a.log) ·
[Readback COM9 B](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-slot-b-direct-boot.txt).

### Ghi hai FIT và kiểm rootfs thật trên Horus

Trên Windows, giữ `RESET_AFTER_DOWNLOAD=FALSE` trong RKDevTool. Từ Linux
chạy `sync` rồi vào Maskrom bằng K5 và K6. Dùng **ExportImage** sao lưu
hai FIT hiện có theo bảng sau. So với `previous_sha256` trong manifest
bàn giao trước khi ghi. Đổi tên sau mỗi lần xuất để giữ đủ hai file.

| FIT | LBA ghi/đọc | Số sector đọc | Kích thước |
| --- | --- | --- | --- |
| `boot_b.img` | `0x00026000` | `0x0000A874` | 22.079.488 byte |
| `boot.img` | `0x0000A000` | `0x0000A874` | 22.079.488 byte |

Chọn **Download Image → Write by Address**, EMMC và duy nhất dòng
FIT cần ghi. Ghi B và đọc lại trước, sau đó ghi A và đọc lại cả hai
vùng. So SHA-256 của hai file với [SHA256SUMS](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-r1/SHA256SUMS)
trước khi nhấn K6 để boot. Thứ tự B trước bảo toàn bản A đang hoạt động
trong lần ghi đầu.

Sau reset, COM9 cần có `SBK_STABLE slot=A`, cmdline có `sbk.slot=A`,
`sbk.trial=0` và PARTUUID A kết thúc bằng `54a9`. Thiết bị root đang
mount phải là `mmcblk0p5`. Xác minh `/data` mount ext4 `rw` từ
`mmcblk0p8` có nhãn `userdata`, với `data.mount` và
`sbk-data.service` đều active.

Sau khi A đạt, kiểm B một lần từ dấu nhắc U-Boot trên COM9 bằng
`mmc dev 0`, `setenv sbk_booting 0`, `run sbk_boot_b`. Luồng này
đọc FIT B theo script và giữ lựa chọn A trong journal. Kiểm
`sbk.slot=B`, UUID đầy đủ kết thúc bằng `54aa`, root thực
`mmcblk0p7` và `/data` từ đúng `userdata`. Sau khi lưu log B,
`sync` và reset để trở về A ổn định. Chỉ bắt đầu thử rollback bằng
ticket B sau khi có đủ bằng chứng A và B.

## Bàn giao một lượt kiểm Horus

Có thể bắt đầu kiểm I/O trên A ổn định của `full-gpt-r2`. COM9 đã có
bằng chứng A/p5, B/p7 và rollback B → B → A với `/data` trên p8. Ca
trial B khỏe tự xác nhận, rồi boot lại với `stable=B trial=0`, vẫn chờ log
riêng theo mục 3 của checklist. Gói PL10 đã qua kiểm ABI với SquashFS có
cùng SHA-256 với hai rootfs `full-gpt-r2`. Lấy riêng archive ARM64 để
chạy bench trên board hiện tại. Firmware trong ZIP bàn giao cũ là
`compact-ab-dts-01`. [Gói PL10](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/horus-r1-pl10-arm64-20261211-r1.tar.gz) ·
[Checklist và lệnh staging](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-dts-pl10-bench-20261211-r1/BAT_DAU.md) ·
[Biên bản](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-dts-pl10-bench-20261211-r1/BIEN_BAN_HORUS.md).

### PL02 trên Horus đang chạy

Bật lưu log COM9 ở 115200 8N1, tắt flow control. Ghi revision carrier,
boot ID và đầu ra chỉ đọc bên dưới. Kiểm hai RJ45 bằng một peer Ethernet
đã biết, trước hết từng dây rồi cả hai. Cần một peer Modbus RTU với Unit
ID, baud/parity và giá trị thanh ghi chỉ đọc đã biết, cùng pin RTC và
đồng hồ UTC đối chứng.

```sh
horus-bootctl status
test ! -e /data/os/horus-lab-reject-trial && echo 'LAB reject marker absent'
awk '$2 == "/data" {print}' /proc/mounts
cat /proc/sys/kernel/random/boot_id
ip -br link
ip -br addr
ip route
ls -l /dev/ttyS2 /dev/ttyS9 /dev/rtc* /dev/watchdog*
```

Mốc COM9 sau khi dọn marker ghi A ổn định và `/data` đúng p8. `eth1`
(MAC `3e:0e:25:a2:94:92`) có carrier, DHCP `192.168.3.100/24` và route
mặc định qua `192.168.3.1`. `eth0` (MAC `3e:0e:25:a2:94:6e`) đã bật
interface và ở trạng thái `NO-CARRIER` tại mốc ban đầu. Đã thấy node
`ttyS2`, `ttyS9`, `rtc0` và `watchdog0`.
[Mốc COM9 PL02](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-inventory-after-marker-cleanup.txt).

Lượt Ethernet sau đó ghi `eth0` lên `1Gbps/Full` và ping gateway
`192.168.3.1` đạt 3/3 trên từng interface bằng `ping -I eth1` và
`ping -I eth0`. COM9 lúc boot A đã ghi `eth1` ở `100Mbps/Full`.
Mục truyền nhận Ethernet tới gateway đạt. Khi cả hai cổng có carrier,
DHCP cấp `192.168.3.103/24` cho `eth0` và `192.168.3.100/24` cho `eth1`.
Cả hai route mặc định qua `192.168.3.1`, với metric `100` ưu tiên `eth0`
so với metric `200` của `eth1` trên mạng bench. Khi rút một dây, `eth0`
chuyển `NO-CARRIER` và `eth1` giữ `LOWER_UP`. Khi cắm lại, `eth0` trở về
`LOWER_UP` và ping gateway đạt 3/3. Còn ghi tên hoặc vị trí jack đã thử
và chạy phép rút/cắm tương ứng trên `eth1` nếu cần đủ log cả hai jack.
[Ping hai interface](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-ethernet-gateway.txt) ·
[Tốc độ `eth1` lúc boot A](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-full-gpt-r2-slot-a.log).

| Ca | Thao tác và kết quả cần lưu |
| --- | --- |
| Hai RJ45 | Đọc `ip -br link`, `ip -br addr`, `ip route` và `ethtool eth0`, `ethtool eth1` khi rút/cắm từng jack. Kiểm liên lạc với peer, IP/route và phục hồi khi cắm lại. Lưu jack ↔ interface/MAC ↔ vai trò WAN/LAN theo profile bench. |
| RS485 | Đối chiếu switch/pinout theo revision và mapping đầu nối ↔ node TTY. Boot log có `ttyS2` và `ttyS9` để đối chiếu. Dùng một master trên mỗi bus, đọc giá trị đối chứng, ngắt peer để thấy timeout rồi nối lại để có mẫu mới đúng giá trị. Lưu kết quả từng bus. |
| RTC và `/data` | Log boot nhận RX8010 là `rtc0`. Đọc `date -u` và `cat /sys/class/rtc/rtc0/date /sys/class/rtc/rtc0/time` trước và sau khi tắt sạch rồi ngắt nguồn trong khoảng đã ghi. Giữ mạng đồng bộ giờ ngắt tới khi đọc RTC sau boot. Ghi sai lệch so với UTC đối chứng và SHA-256 trước/sau của một tệp thử riêng trong `/data`. Khôi phục đồng bộ giờ trước khi kiểm TLS. |
| Watchdog | Thực hiện cuối lượt, sau khi lưu PL10 ra máy bench. Đọc driver, owner và timeout hiệu lực qua sysfs/journal. Dùng phép thử ngừng nuôi có kiểm soát của owner đã xác định. Lưu mốc ngừng nuôi, serial tự reset, boot ID mới, trạng thái slot và hash tệp thử. Nếu chưa có phép thử phù hợp với owner, ghi `BLOCKED`. |

Trên carrier OK3562-C của Forlinx, UART2 và UART9 lần lượt tương ứng
`/dev/ttyS2` và `/dev/ttyS9`. UART9 dùng chung đường debug và RS485
qua DIP switch S4. Bắt đầu với UART2, kiểm revision và đầu nối trước khi
thao tác với S4. Có thể dùng `command -v fltest_uarttest` và
`command -v mbpoll` để xem ảnh đang chạy có sẵn công cụ nào.
`fltest_uarttest` kiểm truyền byte. Phép thử Modbus cần peer có thông số
và thanh ghi đối chứng. [Tài liệu carrier Forlinx](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_User_Hardware_Manual.html#rs485) ·
[Hướng dẫn UART Forlinx](https://docs.forlinx.net/rockchip/ok3562j-c/OK3562J-C_Forlinx_Desktop22_04_User_Manual.html#uart-test).

COM9 trên `full-gpt-r2` xác nhận PATH của console thiếu cả hai công cụ.
Gói bench `mbpoll` và `libmodbus` đã cross-build bằng SDK R1 trên Ubuntu
VMware. Native và gói ARM64 chạy với rootfs Horus qua QEMU user-mode đều
đạt đọc, timeout và phục hồi với peer mô phỏng. Phép thử thật bắt đầu
từ UART2, chạy gói tạm trong `/run`. [Log kiểm công cụ](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rs485-tool-check.txt) ·
[Gói và hướng dẫn kiểm UART2](pl02-uart2-bench.md).

Có thể lấy mốc giờ RTC bằng lệnh chỉ đọc trong khi chuẩn bị RS485.

```sh
date -u
cat /sys/class/rtc/rtc0/name /sys/class/rtc/rtc0/date /sys/class/rtc/rtc0/time
```

COM9 ngày 11/12/2026 đọc được RX8010 tại `rtc0`, lúc `09:19:00` UTC.
Lệnh `date -u` chạy trước trả `09:18:53` UTC. Hai lần đọc tuần tự nên
cần ghi mốc UTC đối chứng gần thời điểm đọc RTC trước và sau lần ngắt
nguồn thật. Giữ nguồn đồng bộ giờ ngắt cho tới khi thu được mốc sau boot,
rồi so thời gian RTC đã trôi với đồng hồ đối chứng. [Mốc RTC ban đầu](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rtc-initial.txt).

Mốc COM9 sau lượt bật lại ghi RTC `09:34:21` UTC, tăng 15 phút 21 giây
tính từ mốc ban đầu. Người chạy xác nhận đã đọc ngay sau khi cấp nguồn
lại và đăng nhập. Slot A ổn định và `/data` tiếp tục mount ext4 `rw` từ
p8. Kernel log của cùng lượt ghi RX8010 là `rtc0` và đặt giờ hệ thống
thành `09:33:52 UTC` ở giây thứ 5,5 sau boot. Mốc này sớm hơn lần đọc
RTC lúc đăng nhập 29 giây. Ca giữ giờ qua mất nguồn đạt theo lượt bench
này. Độ lệch tuyệt đối so với UTC chưa được đo bằng đồng hồ đối chứng.
[Mốc RTC sau bật lại](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-boot-resource-root-fix-full-gpt-r2/evidence/com9-pl02-rtc-after-power-cycle.txt).

Log phát hiện thiết bị giúp chọn phép thử. Nghiệm thu PL02 cần bằng chứng
truyền nhận Ethernet và RS485, RTC qua mất nguồn và reset do watchdog.

### PL10 trên cùng board

COM9 trên `full-gpt-r2` xác nhận hai interface Ethernet đang có carrier,
hai node UART có `dev_t` và parent driver phù hợp với inventory, và
`/run` mặc định chỉ 16 MiB. Gói thực thi cần một tmpfs riêng 64 MiB.
Client TLS ARM64 đã qua thử CA/hostname trên QEMU với rootfs Horus vì
ảnh compact không có curl trong PATH. [Preflight PL10](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/com9-board-preflight.txt).

Đã chép 301 khối qua COM9 và xác minh SHA-256 toàn archive trên Horus.
Hai dịch vụ bench chạy UID 1104. API v4 trả `401`, `403` và `200` theo
quyền, báo UART2 hiện diện và trạng thái Ethernet khớp kernel ở mốc cả
hai cổng có link. Dừng Runtime cho `503`, chạy lại cho `200` với epoch
mới và giữ PID Manager. `/web.html` trả `200` cùng byte từ gói. Kết quả
này đo qua loopback. Nghiệm thu còn ca mở Web từ máy tính qua IP LAN
của Horus và đối chiếu carrier khi rút/cắm từng RJ45. Horus chỉ chạy
server, trình duyệt chạy trên máy tính trong LAN.
[Kết quả API trên Horus](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/com9-board-integration.json).

1. Đối chiếu SHA-256 của archive sau khi chuyển bằng kênh bench đã cấp.
   Làm theo mục 5 của checklist để giải nén vào tmpfs `exec` 64 MiB dưới
   `/run/horus-pl10-exec`, chuẩn bị `/run/horus-pl10-private`, khóa CURVE,
   TLS cho `localhost` và hai tài khoản Web `viewer`, `restricted`.
   `/data` có thể chứa archive trước khi giải nén và đang mount `noexec`.
   Ảnh compact dùng `zcat | tar -xf -` vì BusyBox tar thiếu cờ `-z`.
2. Điền revision và mapping MAC/UART đo từ PL02 vào bản riêng của
   `hardware.json`. Mẫu có một RS485. Thêm mục nếu đã xác minh thêm cổng
   vật lý, với ID riêng, node thật và cấu hình chiều DE/RE đã đo.
   Giữ nguồn `production_uart`, trỏ config sang các đường dẫn `/run` thực
   tế. Trong bản chạy của `manager-web.json`, đặt
   `session_ttl_seconds` bằng `900` và giữ `session_idle_seconds` bằng
   `300`. Nếu dùng archive bench cũ còn TTL 1800, sửa bản config trước
   khi chạy. Sao chép `web.html` vào thư mục riêng `0700` thuộc UID bench,
   đặt file mode `0644` cùng owner và trỏ `web_file` tới bản sao này.
   Manager kiểm owner và mode của cả tệp HTML và thư mục cha. Giữ archive
   nguyên để đối chiếu hash. Chạy Runtime và Manager bằng UID thường với
   hai transient unit trong checklist.
3. Trên máy tính cùng mạng quản trị, mở
   `https://<IP-LAN-của-Horus>:8443/web.html#gw-ports-horus` khi HTTPS LAN
   đã được triển khai. Chứng chỉ phải có IP LAN trong SAN và CA được
   máy tính tin cậy. Dùng bản Manager hỗ trợ cấu hình `lan` và rule
   firewall dành cho LAN quản trị. Gói bench đã phát hành chỉ kiểm API
   cục bộ tại `127.0.0.1:8443`. Ví dụ smoke cục bộ với curl tương
   thích và `BENCH_CA` trỏ tới CA công khai của lượt bench.

   ```sh
   curl --noproxy '*' --max-time 10 --cacert "${BENCH_CA:?}" \
     --resolve localhost:8443:127.0.0.1 -sS -o /dev/null -w '%{http_code}\n' \
     https://localhost:8443/api/v4/hardware/capabilities
   ```

4. Kiểm `GET /api/v4/hardware/capabilities` lần lượt chưa đăng nhập `401`,
   `restricted` `403`, `viewer` `200` từ máy tính. Kiểm WAN không vào
   được Web, so ID/carrier từng RJ45 với kernel và metadata UART với
   `stat` và sysfs. Khi rút chính dây LAN đang phục vụ trình duyệt, xem
   trạng thái qua console, rồi xác nhận máy tính vào lại Web sau khi nối.
   Dừng Runtime để nhận `503` và thấy Web xóa dữ liệu cũ, rồi khởi động
   Runtime để nhận `200` với epoch mới và cùng ID cổng.
5. Lưu journal hai unit, kết quả HTTP đã bỏ cookie/token, mapping và ảnh
   Web ra ngoài board. Sau khi dừng hai unit và đóng kênh bench, dọn
   staging, khóa và cấu hình tạm do lượt này tạo. Giữ file thử `/data`
   đến khi hoàn tất watchdog và lưu SHA-256 đối chiếu.

[SHA-256 archive](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/horus-r1-pl10-arm64-20261211-r1.tar.gz.sha256) ·
[Hợp đồng HTTPS](../../development/pl10-manager-https.md) ·
[Cấu hình SSH mặc định](../../../packaging/buildroot/board/sbk-edge-horus/overlay/etc/ssh/sshd_config).
