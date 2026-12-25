# RL09 — chẩn đoán rollback và Root retention sau r25

Người dùng đã duyệt phạm vi chẩn đoán ngày 08/12/2026. R25 đã qua signed install, xác nhận
B1, source release và cold reopen kèm kiểm dữ liệu. Hai fork tiếp theo dừng
độc lập ở xác nhận sức khỏe sau khi rollback về A và ở Root retention trước
reservation của A2. [Cold reopen](../../build/evidence/rl09-vmware-release-proof-20261207/r25-cold-evidence.tar),
[rollback](../../build/evidence/rl09-vmware-release-proof-20261207/r25-fallback-evidence.tar),
[A2](../../build/evidence/rl09-vmware-release-proof-20261207/r25-a2-install-evidence.tar).

Đọc hai ảnh đã dừng trên bản sao để tách effect khỏi tiến trình. Fork rollback
có intent và plan của A, chưa có receipt. NOR khớp toàn sector preimage của
plan, hai slot giữ nguyên. Fork A2 giữ nguyên nội dung install context,
selection, Manager registry và rolling head so với B1 đã xác nhận. NOR chỉ
đổi counter B tự nhiên, chưa tạo workspace A2. Bằng chứng hiện tại xác nhận
hai điểm dừng trước effect và reserve. Nguyên nhân cụ thể của lỗi Root
retention vẫn cần đo trong thao tác đang chạy.
[Đối chiếu offline](../../build/evidence/rl09-vmware-release-proof-20261207/r25-terminal-offline-evidence.tar).

## Hai bước chẩn đoán

1. Sau rollback về A, log foreground có `boot_capture` hết hạn và prepared
   grant đến `grant_health_ready` ở khoảng 949 ms. Plan đã durable ở 903 ms.
   Log báo `window_closed` và −14 ms tại `boot_capture`; NOR offline vẫn
   khớp preimage. Trong
   `tests/lab/rauc_health_window_recovery.hpp` và phần chuẩn bị grant của
   `tests/lab/rauc_health_plan_journal.hpp`, báo pha cuối đi được, loại lỗi,
   thời hạn còn lại và tình trạng stop. So với B1 cold đã hoàn thành ở cùng
   thiết lập. Với mọi đầu vào fallback, xác nhận guard ở cuối dùng đúng boot,
   slot, requester, last-good, NOR preimage và dữ liệu đọc được dưới deadline
   gốc. Nếu cần đổi trình tự authorization hoặc cách ghi record thì trình
   phương án riêng sau khi có nguyên nhân.
2. A2 dừng trong lệnh `--inspect-config-retention` với thông báo gộp
   `COW retention evidence changed`. Trong `tests/lab/rauc_config_retention.hpp`,
   tách báo lỗi readback metadata/context/selection, policy pin, trust,
   signed pair và deadline/stop. Ghi mã lỗi, tên pha cố định và thời gian hữu
   hạn. Chạy thử chỉ đọc trên fork mới của B1 đã xác nhận. Điều kiện chuyển
   sang A2 install là Root inspect và catalog thực của cùng boot cùng đạt.

Hai bước chỉ bổ sung chẩn đoán LAB. Giữ API/format, owner lock, original
deadline, quy tắc boot, chữ ký, retry và quyền thực hiện NOR. Log tránh ghi
credential, dữ liệu policy hay record payload.

CP1 đã nối log lỗi vào các guard đang có. Root ghi pha recheck, mã lỗi
native/storage, thời gian đã dùng, hai trạng thái deadline và stop. Health
owner ghi thêm role và guard cuối đã qua, tối đa 16 lỗi foreground trong
một vòng đời actor. Journal chuẩn bị plan có pha lỗi riêng khi đang chạy
rolling. Native trên VMware đạt 117 ca component và 32 ca mutation/cut.
Đã build hai helper native, so SHA archive Windows và VMware, dọn build
scratch. [Bằng chứng CP1](../../build/evidence/rl09-vmware-release-proof-20261207/r26-diagnostics-native-cp1.tar).

R26 cài và xác nhận B1, giữ 4 hàng IEC104, polling/time revision 2, credential
và source release. Fork A2 dừng ở `signed_pair`, mã 5 (`window_closed`).
Lúc đó thao tác Root đã chạy 2.046 ms và còn 27.954 ms, cả đồng hồ guest và
steady còn mở, stop bằng 0. Recheck metadata, policy và trust đã đi qua.
Đường quan sát hiện lấy proof cặp slot ngắn hạn trước thu thập inventory,
trong khi proof có cửa sổ tối đa 500 ms kể từ lúc verify xong. Bằng chứng
xác định proof cặp slot hết hạn tại lần kiểm cuối của fork A2.
[Target r26](../../build/evidence/rl09-vmware-release-proof-20261207/r26-target-evidence.tar),
[A2 r26](../../build/evidence/rl09-vmware-release-proof-20261207/r26-a2-source-evidence.tar).

Đọc lại fork A2 sau khi dừng xác nhận context, selection, Manager registry,
rolling head, hai bank và ảnh slot khớp byte với B1 parent. NOR chỉ giảm
counter B từ 3 xuống 2. Reservation A2 chưa có. Đã dọn hai bản sao state.
[Bằng chứng offline A2](../../build/evidence/rl09-vmware-release-proof-20261207/r26-a2-offline-evidence.tar).

Cold reopen B1 r26 đạt, có receipt và readback 4 hàng IEC104 với sequence
288, credential được giữ. R26 dùng runner đã ghim trước bản sửa cờ tổng hợp
dữ liệu của host, nên cờ đó vẫn `false` trong file report. Kết luận dựa trên
readback đã xác minh và serial gốc.
[Cold reopen r26](../../build/evidence/rl09-vmware-release-proof-20261207/r26-cold-evidence.tar).

Fork rollback r26 dùng hết ba lượt B rồi boot A. Plan A đã durable ở
884,9 ms, kiểm requester qua ở 927,6 ms. Kiểm boot identity cuối đã qua,
kiểm `slot_device` trả `window_closed` với thời gian còn lại −1 ms và
`stop=0`. Lệnh confirm kết thúc sau 1.007,7 ms. Đối chiếu offline thấy head
revision 17, có intent và plan của A, chưa có receipt. NOR khớp toàn sector
preimage của plan, chỉ hai boot counter đổi so với cold parent. Hai ảnh slot
giữ nguyên. Đã đối chiếu SHA của hai archive và dọn bản sao replay.
[Terminal rollback](../../build/evidence/rl09-vmware-release-proof-20261207/r26-fallback-evidence.tar),
[đối chiếu offline](../../build/evidence/rl09-vmware-release-proof-20261207/r26-fallback-offline-evidence.tar).

## Kiểm thử theo checkpoint

- Native VMware kiểm từng mã lỗi phân tách đúng, deadline và stop vẫn chặn
  trước effect hoặc reserve. Giữ các ca positive, kiểm exact source/head,
  mutation, readback và zero dispatch trong regression liên quan thuộc
  `tests/unit/update/rauc_install_record_test.cpp`.
- Đối chiếu ARM64/source closure trước khi ký cohort helper mới. Chạy một
  guest mỗi lúc và giữ nhánh rollback độc lập với B1→A2. Báo phần cuối đã
  đạt cùng bằng chứng head, NOR, slot và quota. Dọn scratch sau khi xác minh
  archive. Phạm vi này không bao gồm tích hợp checkpoint v3 trước job 5.

## Kiểm tra cặp slot A2 đã duyệt

Đường inspect rolling chỉ đọc giữ inventory dưới các lock hiện có. Source
trong `tests/lab/rauc_config_retention.hpp` ghim reference và lấy lại proof
cặp slot từ cùng hai archive đã xác thực tại bước recheck cuối. Bằng chứng
mới phải khớp digest reference, digest manifest, inode reference, danh tính
và inode archive, slot và thiết bị major/minor đã đo. Recheck giữ metadata,
selection, policy, trust, registry, inventory, boot và NOR trong cùng deadline
Root. Input thay đổi hoặc hết hạn sẽ chặn kết quả. Đường ghi checkpoint,
reclaim và schema tiếp tục dùng contract hiện hành.

Đợt hiện tại chỉ chạy native trên Ubuntu VMware. Native kiểm proof đầu hết
hạn trong khi input giữ nguyên, rồi xác minh
proof mới đúng cùng snapshot. Ca âm đổi reference, release, slot device,
reset, NOR, stop hoặc original deadline phải fail closed và giữ head.
Khi tiếp tục kiểm tích hợp, đối chiếu ARM64 trước khi ký. Chạy read-only A2,
đọc catalog cùng boot, rồi mới thử A2 install từ fork có nguồn còn nguyên.

## Đo thời gian xác nhận sau rollback đã duyệt

Hai trace r25/r26 đã đi qua prepared plan và
kiểm health/requester. Lần kiểm foreground cuối hết hạn ở `boot_capture`
trên r25 và `slot_device` trên r26. Điều này xác định điểm hết thời gian
trên đường confirm A. Nó chưa chỉ ra bước tốn thời gian nhất.

Đối chiếu bốn trace terminal theo thời gian tính từ lúc vào confirm. Cột
gửi NOR lấy từ mốc `sent` trong serial. Các giá trị dưới đây tính bằng ms.

| Lượt | Intent durable | Plan durable | Kiểm health cuối đạt | Gửi NOR |
| --- | ---: | ---: | ---: | ---: |
| r25 cold B | 510,7 | 846,7 | 889,7 | 976,2 |
| r25 fallback A | 542,5 | 903,4 | 948,9 | Chưa gửi |
| r26 cold B | 517,2 | 848,3 | 892,8 | 977,9 |
| r26 fallback A | 523,9 | 884,9 | 927,6 | Chưa gửi |

Fallback đến mốc plan durable muộn hơn cold 36,6–56,7 ms. Riêng khoảng từ
intent durable tới plan durable dài thêm 24,9–29,9 ms. Cold gửi NOR khi còn
khoảng 22–24 ms trong budget. Ưu tiên đo phần chuẩn bị và ghi plan trước
khi chọn phép kiểm để tối ưu. Lỗi xuất hiện ở boot/device sau đó. Dữ liệu
chưa đủ để quy toàn bộ chênh lệch cho các phép kiểm boot/device hoặc suy ra
mức tiết kiệm từ một thay đổi. [R25 cold](../../build/evidence/rl09-vmware-release-proof-20261207/r25-cold-evidence.tar),
[r25 fallback](../../build/evidence/rl09-vmware-release-proof-20261207/r25-fallback-evidence.tar),
[r26 cold](../../build/evidence/rl09-vmware-release-proof-20261207/r26-cold-evidence.tar),
[r26 fallback](../../build/evidence/rl09-vmware-release-proof-20261207/r26-fallback-evidence.tar).

Chẩn đoán LAB trong `rauc_health_window_recovery.hpp` và
`rauc_health_window.hpp` đo chuẩn bị snapshot, ghi và đồng bộ plan, cùng
từng phép kiểm reader, metadata, activation, boot và device trước grant.
Chỉ đường xác nhận fallback ghi các mốc này. Mỗi scope giữ tối đa 64 mốc
monotonic. Khi scope đóng, stderr nhận các tên pha cố định, thời gian đến
mốc kế tiếp theo µs và cờ unwind. Bản ghi này không chứa dữ liệu nghiệp vụ
hoặc danh tính. Các phép kiểm trước dispatch và original 1.000 ms cùng
health freshness tiếp tục áp dụng. Số liệu theo pha trên lượt boot tích hợp
sẽ quyết định có cần tối ưu bước nào.

CP1 native cần có fallback dương cùng ca thay source, boot, device, reader, reset,
revoke, stop hoặc expiry sau chuẩn bị và ngay trước dispatch, kiểm zero
effect và NOR giữ preimage với mọi ca bị từ chối. Lượt tích hợp sau cần kiểm
lại B1 cold và rollback A với readback dữ liệu theo cùng witness.

### Kết quả R27 CP1

Ubuntu 22.04 VMware chạy toolchain native x86_64 trong rootfs Ubuntu 24.04
đã ghim. Build incremental đạt cả bốn target. Root reader, journal và các ca
fallback đạt 161/161. Release files đạt 55/55, gồm lấy lại proof cặp slot sau
khi proof cũ hết hạn và kiểm dừng theo original window. Hồi quy timing xác
nhận các mốc plan và grant có đúng thứ tự, chỉ in khi scope đóng và không có
mốc `grant_verified` khi dừng trước dispatch. Lượt đầu của suite release files
dừng ở fixture verifier vì quyền owner/mode của mirror. Lượt chạy đạt dùng
cùng bytes fixture xác minh SHA, đặt dưới thư mục thử nghiệm do Root sở hữu.

R27 chỉ chạy native. Việc A2 đọc được catalog sau boot, confirmation sau
rollback A, và chuỗi tích hợp đến signed job 5 vẫn cần bằng chứng riêng.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-release-proof-20261207/r27-a2-rollback-native-cp1.tar).

### Kiểm tra đúng biến thể đóng gói R27

Build native lại installer, trial Dispatch v2 và rolling health owner
cùng ba biến thể đối chiếu. Các suite kiểm activation, health owner và
installer đạt lần lượt 4/4, 4/4 và 1/1. Chúng đọc khai báo reader từ ELF
gốc và bản đã strip, xác nhận query chạy với UID không đặc quyền và thử
từ chối các lệnh có tác động ngoài LAB. Source overlay 7 tệp khớp SHA-256
Windows và Ubuntu VMware. [Bằng chứng native](../../build/evidence/rl09-vmware-release-proof-20261207/r27-native-entrypoint-cp1.tar).

Manifest ARM64 R26 cho thấy `rauc_health_window.hpp` là đầu vào của cả ba
helper đóng gói. Trial Dispatch v2 còn dùng `rauc_config_retention.hpp` và
rolling health owner dùng `rauc_health_window_recovery.hpp`. Ba header
đều đổi nội dung ở R27. Runner đưa helper vào rootfs trước khi đóng gói
và ký cho cả hai slot. Vì vậy, lượt tích hợp R27 cần build ARM64 ba helper
và tạo bộ ảnh ký mới từ cùng nguồn, với đủ A0/B0/B1/A2/B3/A4/B5. R26 chỉ
dùng đối chiếu lịch sử.

Sau khi quy khác biệt xuống LF, đối chiếu từng manifest R26 còn thấy cặp
`config_owner.cpp`/`config_owner.hpp` của trial Dispatch v2 và
`durable_files.cpp` của cả ba helper khác nội dung workspace. Bản
`durable_files.cpp` trên mirror VMware khớp SHA-256 của ARM64 R26. Khi
chuẩn bị lượt tích hợp, lấy closure đã ghim, đưa đúng ba header R27 vào và
so lại dependency thực tế cùng toolchain. Nếu cần đưa thay đổi ngoài
phạm vi R27 vào bộ ký, trình riêng trước.

Thứ tự CP2 là startup và B1 confirm/release, cold reopen, rồi hai fork độc
lập từ cùng snapshot đã dừng. Fork A2 phải trả catalog ở cùng boot trước
khi reserve, sau đó giữ nhánh đạt để đi B3/A4/B5. Fork rollback dùng để
thu timing, receipt hoặc lý do dừng, NOR và readback, rồi đối chiếu witness.
Lượt native này chưa tạo cohort mới hay khởi động guest.

### Đối chiếu đầu vào trước đóng gói

Trên VMware, chạy lại đúng thứ tự overlay của R26 ở chế độ chỉ đọc, thêm
ba header R27 từ archive CP1. Đã đối chiếu 1.783 đường dẫn duy nhất, gồm
nguồn, tệp sinh, toolchain và input linker của ba helper. Số đầu vào repo
lần lượt là 208 cho installer, 234 cho trial Dispatch v2 và 210 cho rolling
health owner. Tất cả khớp manifest đã ghim sau khi áp dụng ba delta R27.
Các phần giao với manifest native khớp 99/99, 109/109 và 100/100. Bước này
chưa biên dịch ARM64, chưa tạo ảnh và chưa xác minh depfile của build mới.

Sáu tệp harness hiện tại khớp byte với R26. Runner khác đúng một dòng đặt
cờ `pre_ota_persistent_stores_preservation_tested` khi đã có readback B1
cold. Thêm đúng dòng đó vào bản R26 cho cùng SHA-256 với runner Windows.
VM còn khoảng 9,1 GiB tại lúc đối chiếu. R26 dùng khoảng 3,8 GiB cho cohort
và 1,1 GiB cho cold parent. Trước khi tạo từng fork, kiểm tra lại dung
lượng thực và thu dọn scratch đã lưu bằng chứng. Giữ riêng các ảnh parent
còn được tham chiếu.

Reader v3 và signed B5 vẫn cần phần triển khai trong kế hoạch rollover.
Runner hiện chặn reserve/install job 5, và writer checkpoint hiện giới
hạn đường publish active ở định dạng trước v3. [Bằng chứng đối chiếu](../../build/evidence/rl09-vmware-release-proof-20261207/r27-packaging-preflight.tar).

### Build chéo và gói helper ARM64 R27

Ubuntu VMware chạy bộ biên dịch ARM64 trên x86_64. Đã build lại installer,
trial Dispatch v2 và rolling health owner. Depfile giữ đúng tập nguồn của
R26. Đối chiếu trước và sau build xác nhận nội dung chỉ khác ở ba header
R27 đã duyệt, với tập input linker khớp byte. Gói phụ trợ có 11 ELF ARM64,
gồm ba helper vừa build và tám helper giữ nguyên byte từ R26. Đã đọc tĩnh
ELF sau khi strip, đối chiếu note Root reader và install reader, xác minh
rolling health owner vẫn khai báo health window v1, health checkpoint v1
và lineage checkpoint v3. Khai báo reader v3 là một điều kiện tương thích.
Writer và kiểm rollover trước B5 vẫn thuộc kế hoạch riêng.

VM lưu `r27-arm64-helper-package.tar` tại thư mục `checkpoint-evidence`,
SHA-256 `a1106356a12ed871fd61edba58fb3ed2dbb03a9377ca995e6750cc45b8c3f3414`.
Đây là gói helper cho bước tạo ảnh ký. Chưa tạo bộ ảnh mới, chưa ký, chưa
chạy executable ARM64 hay QEMU. [Bằng chứng build](../../build/evidence/rl09-vmware-release-proof-20261207/r27-arm64-cross-build-evidence.tar).

### Kiểm tra đầu vào ký R27

Đã đọc và so SHA của 38 gói kernel/userspace/host từ manifest R26, firmware,
các công cụ RAUC/fw_env và gói helper R27. Kiểm tra package Gateway v2 đạt
4 ứng dụng, 29 mục closure và 669 tệp boot. Kiểm tra reader chữ ký cùng
25 thư viện. Archive có cấu hình dự kiến cho output riêng và gồm đủ bảy
release LAB, chưa tạo ảnh hay khoá ký. [Bằng chứng](../../build/evidence/rl09-vmware-release-proof-20261207/r27-signing-inputs-preflight.tar).

`--settings` gọi `prepare()` trong `tools/qemu/ota_uboot_lab.py`. Lệnh này
thực thi `qemu-system-aarch64 -version` trước khi runner bắt đầu ký. Vì
yêu cầu hiện tại cấm chạy QEMU, chưa gọi lệnh tạo ảnh. Chứng thư ký LAB của
runner có hiệu lực một ngày, nên cần ký gần lượt boot.

Nếu cần tách bước ký ngoại tuyến, phạm vi đề xuất là thêm tùy chọn
keyword-only vào `prepare()` để caller RL09 trì hoãn kiểm phiên bản, rồi
chuyển chính lệnh kiểm hiện có sang đầu startup probe của
`tools/qemu/run-rl09-cow-lab.py`. Mặc định của các caller khác tiếp tục kiểm
phiên bản ngay trong `prepare()`. Hồi quy ở
`tests/unit/update/rl09_cow_runner_test.py` sẽ kiểm đường `--settings` không
spawn QEMU, startup kiểm version trước guest và lỗi version dừng trước
boot. Dùng lại format, chính sách ký và thời hạn chứng thư hiện hành.
Việc sửa hai runner này cần duyệt riêng trước khi triển khai.

### R27 CP2 trên Ubuntu VMware

Người dùng duyệt chạy QEMU. Bộ ảnh LAB R27 được tạo mới với các helper đã
kiểm provenance. Xác minh chữ ký codesign và binding manifest/ảnh đạt 7/7
cho A0/B0/B1/A2/B3/A4/B5. Đã lưu bằng chứng và dọn khoá ký LAB tạm trước
khi chạy guest. [Bằng chứng ký](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-signing.tar).

Startup B→A→A đạt. B1 cài và activation đạt, xác nhận trên slot B có
receipt reason 12, một lệnh gửi NOR và source release `observed` với mã
lỗi 0. Cold reopen đánh giá đúng cờ bảo toàn dữ liệu. Báo cáo đọc lại 4
hàng IEC104, cursor 1, sequence 293, cấu hình chính revision 1, polling và
time revision 2, credential giữ nguyên. [B1 target](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-b1-target.tar) · [B1 cold](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-b1-cold.tar).

A2 read-only đạt trên fork riêng từ B1 đã xác nhận. Root retention và
catalog Manager cùng boot đạt và không báo blocker reservation. Đối
chiếu bản sao đã replay journal cho thấy context, selection, registry,
head và hai bank khớp byte. Hai slot không đổi, chưa reserve A2, NOR chỉ
giảm counter B từ 3 xuống 2 và giữ nguyên phần đuôi sector. Đã dọn fork
chỉ đọc sau khi lưu bằng chứng. [Báo cáo A2](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-a2-source.tar) · [Đối chiếu ngoại tuyến](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-a2-source-offline.tar).

A2 cài và activation đạt trên fork mới. Catalog Manager được xác minh
trong cùng boot trước reserve. Sau khi boot A, fixture dừng ở
`successor_target_plan()` với `explicit successor health request`. Runner
gửi bảy trường plan và trường `pre_ota_services` cho phép đọc chứng cứ
dịch vụ. Hàm kiểm plan yêu cầu đúng bảy trường. Đã tái hiện lỗi native
bằng chính request đã ghim, xác nhận không thiếu trường gốc và registry
revision hợp lệ. Đọc state ngoại tuyến xác nhận cặp A2/B1 khớp ảnh ký,
generation 2, `BOOT_ORDER=A B`, counter A đã dùng hết lượt trial và
rolling head của job 2 chưa tồn tại. Chưa có receipt hay readback dữ liệu
sau xác nhận A2. [Bằng chứng terminal và chẩn đoán A2](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-terminal-evidence.tar).

Kiểm ngoại tuyến tiếp theo dùng đúng startup event, request, plan đã cài,
metadata đã commit, reference và bytes NOR từ ảnh terminal R27. Hàm
`successor_target_boot()` gốc từ chối request có `pre_ota_services`. Khi
chỉ tách trường đó trong công cụ phân tích, hàm gốc đi hết kiểm plan,
boot Manager, context/selection, reference và marker trial NOR. Năm ca
âm về trường dư, trường thiếu, SHA plan sai, slot sai và trial operation
sai đều bị từ chối. Witness bốn hàng cũng qua kiểm commitment và ngưỡng
cursor/sequence. Công cụ đọc NOR từ ảnh và cung cấp lại cho phép kiểm
guest, chưa khởi chạy VM, chưa có health effect, credential readback hay
receipt. SHA ảnh state nguồn trước/sau khớp. [Bằng chứng handoff](../../build/evidence/rl09-vmware-release-proof-20261207/r27-a2-frozen-handoff.tar).

Đối chiếu riêng credential trên bản sao ảnh A2 sau khi replay journal đạt
đúng commitment từ witness trước OTA cho 27 tệp dịch vụ. Phép so bao gồm
đường dẫn tương đối, UID, GID, mode, inode, kích thước và nội dung. Identity
và credential nhà máy khớp báo cáo cài B1. Bằng chứng chỉ ghi kết quả và
số lượng. SHA ảnh gốc giữ nguyên. Kết quả xác minh trạng thái đã lưu của
A2 sau cài đặt. Xác nhận health và readback qua dịch vụ vẫn cần lượt boot
tích hợp sau khi sửa bộ kiểm thử. [Bằng chứng credential](../../build/evidence/rl09-vmware-release-proof-20261207/r27-a2-credential-audit.tar).

Đề xuất sửa phạm vi LAB trong `tests/integration/gateway_cow_rl09.py` và
`tests/unit/update/rl09_cow_runner_test.py`. Ở nhánh successor target,
chuyển bảy trường request plan sang kiểm boot và plan, giữ nguyên request
có `pre_ota_services` cho `confirm_target()` xác minh chứng cứ. Chỉ tách
trường `pre_ota_services` đã biết. Ca thiếu trường gốc, dư trường lạ hoặc
sai witness vẫn phải bị từ chối trước effect. Hồi quy native dùng input
có và không có witness, giữ binding boot/job/slot/plan. Sau khi được duyệt
và CP1 đạt, đối chiếu lại signed bytes và hash harness, rồi cài A2 trên
fork mới từ B1 đã dừng và chạy target health. Giữ nguyên ảnh đã ký nếu
thay đổi chỉ nằm ở payload LAB. Lượt R27 đã tiêu thụ counter A2.

Rollback R27 làm cạn ba lượt B rồi boot A. Lượt xác nhận dừng ở
`boot_capture`, mã `window_closed`, còn −1 ms và stop bằng 0. Trên bản
sao offline, rolling head revision 17 chứa một intent và một plan của
A, chưa có receipt. Toàn sector NOR khớp preimage của plan, và hai ảnh
slot vẫn khớp với cold parent. Chưa có service readback sau xác nhận A.
Fork lỗi đã được dọn sau khi so SHA của archive trên Windows và VMware.
[Terminal rollback](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-fallback.tar) · [Đối chiếu ngoại tuyến](../../build/evidence/rl09-vmware-release-proof-20261207/r27-cp2-fallback-offline.tar).

Trace R27 đo intent durable ở 532,4 ms, plan durable ở 893,5 ms, và
kiểm requester đạt ở 936,8 ms, tính từ lúc vào confirm. Trong lần chuẩn bị
plan, `plan_stage` mất 102,5 ms. Đọc và xác minh activation mất lần lượt
48,6 ms, 48,0 ms và 47,9 ms ở kiểm trước stage, trước exchange và trước
grant. Ở lần cuối, metadata thêm 8,3 ms và `boot_capture` mất 20,3 ms đến
khi trả lỗi. Khoảng thời gian `plan_stage` bao gồm công việc từ mốc vào
stage tới `bank_synced`. Các giá trị này chưa phân biệt chi phí I/O với
chi phí kiểm và cấp phát trong từng pha.

Trong cùng cohort R27, B1 cold tới intent/plan durable ở 513,1/843,2 ms
và gửi NOR ở 969,7 ms. Khoảng intent → plan mất 330,0 ms ở B1 cold và
361,1 ms ở fallback, chênh 31,0 ms. Fallback tới cuối kiểm requester muộn
hơn 46,2 ms. B1 cold chỉ còn 30,3 ms lúc gửi. Chênh lệch này đủ để giải
thích tại sao fallback chạm deadline nếu đoạn sau requester có chi phí
gần nhau. Một trace ở mỗi nhánh chỉ xác định vị trí đo tiếp theo.

Phạm vi đề xuất tiếp theo nếu xử lý rollback là tách phép đo `activation`
trong `rauc_journal_slot_adapter.hpp` và `rauc_health_window_recovery.hpp`
thành capture/extent, dựng và phân loại journal, rồi ưu tiên tái dùng kết
quả phân loại dưới cùng owner khi chứng minh exact inputs của một thao tác.
Nếu capture hoặc sync chiếm phần lớn thời gian thì số liệu sẽ xác định
bước cần sửa tiếp. Hồi quy native cần so đường cũ và đường tối ưu với đúng
nguồn, rồi chặn mutation của record, checkpoint, metadata, reset, reader,
boot/NOR, stop và expiry ở từng cut. Deadline 1.000 ms, full revalidation
trước exchange và grant, one-shot NOR và readback sau effect tiếp tục áp
dụng. Cần duyệt phần sửa hành vi trước khi triển khai.

CP2 R27 terminal và không còn tiến trình QEMU. Đã đối chiếu SHA Windows
và VMware, dọn khoá LAB, fork read-only A2, ảnh rollback lỗi, bundle A2
staging, bản sao replay và ba ảnh khởi tạo không còn tham chiếu. Giữ bộ
ký, B1 đã xác nhận và cold parent, ảnh terminal A2 cùng bằng chứng để
truy vết. RL09 còn mở ở xác nhận A2, rollback và các gate B3/A4/B5.

### R28 sửa hướng chuyển witness cho xác nhận successor

Người dùng duyệt sửa harness A2, chạy lại từ B1 bằng QEMU trên Ubuntu
VMware và tiếp tục B3 nếu A2 đạt. `successor_target_boot()` bóc đúng
trường tùy chọn `pre_ota_services` khi kiểm scope của plan. Request gốc
đi tiếp vào `confirm_target()` để kiểm job, profile, witness, archive và
credential theo contract cũ. Nếu trường tùy chọn có mặt, nó phải là
object. Trường lạ và trường thiếu vẫn bị từ chối trong schema plan. Không
đổi schema đĩa, API, deadline hay signed helper.

Ubuntu 22.04 VMware chạy bộ hồi quy trong sandbox Ubuntu 24.04. Tổng
49/49 ca đạt với Root thật trong namespace cách ly. Lượt user namespace
trước đó phát hiện hai ca cần chuyển chủ sở hữu sang UID dịch vụ ngoài
mapping. Native đủ ca sau khi dùng môi trường hỗ trợ các UID đó. Hồi quy
mới thử lời gọi với và không có witness trên generation 2–4, cùng các
request sai và kiểm boot/plan/NOR hiện có. Source archive khớp SHA
Windows/VMware. [Bằng chứng native](../../build/evidence/rl09-vmware-release-proof-20261207/r28-a2-witness-native.tar).

CP2 xác minh lại chữ ký codesign 7/7 cho bundle R27 và dùng đúng bộ ảnh
đã ký. R28 thay hai tệp Python trong overlay, trong đó tệp kiểm thử unit
chỉ dùng ở host. Retest cài A2 từ fork B1 đã xác nhận để U-Boot cấp lượt
trial theo đường bình thường. Fork A2 R27 đã tiêu thụ lượt boot được dọn
sau khi kiểm SHA bằng chứng terminal. Bộ ký, B1 và cold parent được giữ.

A2 R28 cài ảnh và activation đạt. Guest boot A, trả được event
`rl09_cow_target_boot` và chạy vào đường xác nhận. Lỗi schema request R27
không còn xuất hiện. Trace R28 tới intent durable ở 504,8 ms, plan durable
ở 860,5 ms, requester ready ở 905,7 ms tính từ lúc vào Root confirm. Root
nhận request khi đã dùng 24 ms trong cửa sổ 1.000 ms. Guard cuối lỗi ở
`boot_capture`, mã `window_closed`, còn −22 ms, stop bằng 0. Log không có
mốc gửi NOR. Đọc bản sao state sau khi QEMU dừng thấy rolling head R28
revision 4, một intent và một plan, zero receipt. Sector NOR khớp exact
preimage của plan. Slot A/B vẫn khớp ảnh A2/B1. Đây là lỗi deadline trước
effect, cùng vị trí guard với rollback R27. Chưa có readback dịch vụ sau
xác nhận hay source release của A2. Runner chưa mở B3 vì thiếu hai bằng
chứng đó.

Đã lưu và đối chiếu SHA archive terminal. Dọn fork A2 lỗi 1,4 GiB sau
đối chiếu, staging bundle và các bản sao replay. Bộ ký R27 và parent B1
được giữ. Còn 0 QEMU. Phạm vi sửa harness đã hoàn tất, bước kế tiếp để
tiến tới B3 là xử lý budget xác nhận dùng chung của A2 và rollback sau
khi được duyệt, giữ deadline gốc và full revalidation. [Bằng chứng terminal R28](../../build/evidence/rl09-vmware-release-proof-20261207/r28-cp2-terminal-evidence.tar).

### Tối ưu xác nhận A2 và rollback đã duyệt

R27 rollback và R28 A2 dừng ở cùng `boot_capture` sau khi kiểm activation
cuối. R28 có 70,3 ms còn lại lúc requester ready, tính từ deadline gốc và
thời điểm Root vào confirm. B1 cold R27 dùng 79,0 ms từ mốc tương ứng tới
lệnh gửi NOR. Hai mẫu có lineage khác nhau nên 79,0 ms chỉ dùng để chọn
đoạn ưu tiên, chưa dùng làm dự báo thời gian sau sửa.

Trong `tests/lab/rauc_journal_slot_adapter.hpp`, `logical_records()` luôn
capture reserved records, giải mã và dựng lại map trước khi so với
activation đã xác thực. Cache hiện có cho Profile3 chỉ tránh bước phân
loại khi không có ranh giới rolling health. Khi có ranh giới, code đọc
lại frontier thật rồi phân loại mọi lần. Phương án là thêm phép kiểm
activation riêng cho foreground rolling. Publisher tạo snapshot đã qua
đường xác minh đầy đủ khi nhận scope đang chạy. Snapshot thuộc đúng
Publisher, session và lease. Nó giữ trạng thái và toàn bộ bytes của các
row đã capture, map vật lý có kiểm owner và danh tính checkpoint cùng
frontier đã xác minh. Dùng lại kết quả giải mã và phân loại chỉ sau khi
capture mới cho đúng những đầu vào đó.

Tại mỗi cut, code giữ kiểm owner, root, lock, inode, extents, binding,
bytes, selected lineage head và rolling predecessor. `RetainedHead`
vẫn phải đọc lại head/bank đã chọn trước khi trả frontier. Lỗi đọc hoặc
khác bytes, identity, trạng thái row, checkpoint hay frontier làm mất
snapshot và dừng thao tác. Không cấp snapshot qua payload, không dùng
qua lần đổi generation hoặc reopen, không dùng từ nhánh ghi khác.
`tests/lab/rauc_health_window_recovery.hpp` gọi phép kiểm này cho phần
activation ở pre-stage, pre-exchange và pre-grant. Kiểm readers, metadata,
boot, thiết bị và NOR hiện có vẫn ở đúng vị trí. Scope này không cần
đổi `RootJobRecordSession`, wire, schema đĩa, deadline 1.000 ms hoặc logic
gửi và reconcile NOR. Các caller Profile3 cũ tiếp tục gọi đường hiện có.

Đo hữu hạn trong `rauc_health_window_recovery.hpp` và, nếu cần để tách
plan stage, `tests/lab/rauc_health_checkpoint_store.hpp` / `rauc_health_window.hpp`.
Ghi riêng fresh capture/extent, đọc frontier, so bytes, parse/classify
và verify/write/sync/readback bank. Đo cả target và fallback. Log sau
khi kết thúc scope, tránh đồng bộ console trong phần đo. Nếu chi phí
chủ yếu nằm ở I/O bắt buộc, giữ kết quả đo và trình phần thay đổi I/O
riêng. Không giảm guard để đạt một mốc latency.

CP1 native trong `tests/unit/update/rauc_install_record_test.cpp` cần
kiểm kết quả tương đương với và không có retained frontier, xác minh
đường nhanh vẫn đọc và kiểm extent, chặn thay bytes hoặc inode tại mỗi
cut và xử lý stop/expiry/revoke. Các ca head/bank/reader/reset/boot/NOR
hiện có phải giữ kết quả. Sau CP1, build lại helper ARM64 từ closure đã
ghim và ký ảnh LAB mới nếu helper đổi bytes. Chạy A2 và rollback theo hai
nhánh độc lập. A2 đạt khi có receipt, source release và readback dịch vụ.
Sau A2 đạt, nối B3 theo scope đã duyệt.

### R29 triển khai và CP1

`JournalSlotPublisher` giữ đầu vào activation của đường foreground trong
snapshot do chính publisher tạo. Mỗi cut đọc lại các record đã reserve,
kiểm byte và extent, đọc lại selected lineage và rolling frontier rồi so
với đầu vào của lần phân loại đầy đủ. Khác đầu vào hoặc mất quyền làm
snapshot mất hiệu lực. Đường settlement sau effect vẫn kiểm lại toàn bộ
logical records theo contract hiện có. Deadline xác nhận 1.000 ms và
các kiểm reader, lease, boot, cặp slot, policy và NOR trước dispatch được
giữ nguyên. Trace dùng bộ đệm 96 mẫu theo scope và ghi khi kết thúc scope,
bao gồm các pha stage plan và fallback. Wire và schema đĩa giữ nguyên.

CP1 trên Ubuntu VMware đạt 163/163 ca C++ và 5/5 ca gọi helper.
Regression đọc lại reserved extent ở đường foreground và kiểm chặn sai
publisher, stop/expiry, thay row, mất extent hoặc thay rolling predecessor.
ARM64 đối chiếu depfile, source closure và link inputs với baseline,
build lại 3 helper và dùng lại 8 helper khớp byte. Bộ ảnh LAB R29 được ký
mới, có payload ghim theo bản sửa witness R28. Bằng chứng CP1 và provenance
được đối chiếu SHA-256 giữa Windows và VM.
[Native CP1](../../build/evidence/rl09-vmware-release-proof-20261207/r29-native-cp1.tar)
[ARM64 provenance](../../build/evidence/rl09-vmware-release-proof-20261207/r29-arm64-build-evidence.tar).

### R29 CP2 cài và xác nhận sức khỏe A2

QEMU kiểm chữ ký bảy release, boot khởi động, cài B1, xác nhận và nhả
giữ slot nguồn thành công. Lần cold reopen B1 đầu tiên hết hạn tại
`activation` với `remaining_ms=-2` trước dispatch. Đọc state ngoại tuyến
thấy intent và plan của boot cold, chưa có receipt mới và toàn sector NOR
khớp preimage trong plan. Bản sao B1 đã xác nhận dùng cho nhánh A2 vẫn
giữ nguyên.

A2 cài và kích hoạt ảnh ký thành công, boot slot A, đọc lại dữ liệu dịch
vụ và có Main receipt reason 12. Trace Root ghi `sent` ở 946,757 ms và
`nor_readback` ở 963,801 ms tính từ mốc của trace. Kiểm ngoại tuyến xác
nhận cặp signed A2/B1, rolling head 6, receipt đúng operation và toàn
sector NOR khớp effect đã định trong plan.

Source release của A2 bị chặn ở `authorize` trong
`SourceMaintenanceClient::dispatch`. Trace ghi `submitted=0`,
`root_state=not_sent`, `error=5` và `broker_error=0`, trong lúc Root,
lease và boot/pair vẫn còn thời gian theo các mẫu ngoài kiểm tra. Hai
phép kiểm journal đã đi đến `recheck_rolling_source`. Mã `expired` tại
điểm này là kết quả chung của `check_branch_write` trả false. Trace chưa
xác định guard con nào làm kết quả false. Đọc registry v2 ngoại tuyến ở
revision 8 thấy source hold còn và chưa có release record. B3 bị chặn
theo điều kiện predecessor của runner.
[CP2 terminal](../../build/evidence/rl09-vmware-release-proof-20261207/r29-cp2-terminal-evidence.tar)
[Registry A2 ngoại tuyến](../../build/evidence/rl09-vmware-release-proof-20261207/r29-a2-release-offline.tar).

Lần cold reopen thứ hai dùng bản sao mới từ B1 đã xác nhận, đối chiếu
SHA-256 của toàn bộ ảnh gốc trước khi boot. Trace đi qua kiểm activation
và dừng tại `grant_storage` trước dispatch. Kiểm ngoại tuyến lại thấy
một intent và một plan của boot cold, chưa có receipt mới, toàn sector
NOR khớp preimage trong plan. Runner yêu cầu cold reopen thành công
trước khi kiểm thử ba boot lỗi và fallback về A. Rollback R29 chưa được
chạy. Hai ảnh fork cold đã được xóa sau khi kiểm trực tiếp ảnh và archive.
Ảnh B1 đã xác nhận và A2 đã có receipt khớp lại SHA-256 với checkpoint.
QEMU đã dừng hết. [Bằng chứng cold reopen lần hai](../../build/evidence/rl09-vmware-release-proof-20261207/r29-cp2-retry-evidence.tar).

### Phạm vi đã duyệt cho cold reopen và rollback

Trace R29 cho thấy chi phí khác nhau theo kích thước và dạng journal.
`plan_encode_verify` mất 51,3–54,4 ms ở cold B1, so với 18,4 ms ở A2.
Lần cold thứ hai còn khoảng 82 ms khi requester sẵn sàng. Kiểm storage
cuối mất 20,4 ms và đường này dừng trước `grant_deadline`. Phần đối
chiếu exact activation riêng chỉ mất dưới 0,1 ms ở các lần đi qua đủ
pha. Đọc lại và kiểm extent của activation vẫn mất 55–60 ms mỗi lần.

Đề xuất tối ưu CPU của đường foreground rolling trong
`tests/lab/rauc_health_window.hpp` và
`tests/lab/rauc_health_checkpoint_store.hpp`, cùng regression
`tests/unit/update/rauc_install_record_test.cpp`:

1. Khi append intent/plan, đưa verified predecessor của store vào bước
   xác minh candidate. Chỉ dùng lại phần giải mã và xác minh embedded
   checkpoint khi bytes checkpoint, install binding và predecessor khớp
   exact. Vẫn xác minh canonical encoding, record mới, inventory, replay,
   capacity và successor của candidate. Đường cold load, compaction, reopen
   sau lỗi và các caller ngoài foreground vẫn chạy xác minh đầy đủ.
2. Trong cuối read phase trước grant, kiểm lại toàn bộ I/O hiện có. Store
   ghim nguyên bytes frame head và bank từ state đã verify hoặc đã đọc lại
   sau commit. So trực tiếp bytes fresh của toàn frame với pin do store
   giữ, gồm magic, độ dài, digest và padding. Việc này thay phần parse và
   băm lặp lại. Vẫn kiểm owner/root/lock/inode/extents và binding, đối
   chiếu đúng view/predecessor của grant, kiểm stop/deadline ngay cuối.
   Pin mất hiệu lực khi ghi, reopen, đổi head hoặc gặp lỗi kiểm. Tuyệt
   đối giữ thứ tự kiểm tra requester/readers/metadata/boot/pair/policy/NOR
   và deadline gốc 1.000 ms.
3. Native CP1 so sánh kết quả candidate giữa hai đường với compacted
   predecessor, chặn thay checkpoint/head/bank, kể cả byte padding, mất
   extent, stop và expiry tại readback cuối. Fixture dương phải gửi đúng
   một lần. Ca âm phải không dispatch và giữ NOR nguyên. Giữ hồi quy
   legacy append, compaction, settle và cold reopen. Đo riêng thời gian
   kiểm canonical/replay so với readback, tránh suy tốc độ QEMU từ native.
4. Sau CP1 và đối chiếu closure ARM64, dùng bộ ảnh ký mới nếu helper
   đổi. CP2 giữ một QEMU và ưu tiên cold B1 rồi rollback. Nhánh A2 chạy
   trên predecessor xác nhận độc lập, cần receipt, source release và
   readback để mở B3. Ghi terminal và đối chiếu ngoại tuyến trước dọn
   ảnh tạm. Wire, schema, migration, slot policy và recovery contract giữ
   nguyên.

Người dùng đã duyệt cả tối ưu cold reopen và CP2 trên Ubuntu VMware.
Phương án source release exact-input đã duyệt trước đó đi cùng R31.

### R31 triển khai và CP1

Store chỉ dùng verified predecessor ở append intent và plan foreground.
Candidate vẫn qua canonical encoding, kiểm record, inventory, replay và
so successor. Embedded checkpoint dùng lại chỉ khi trùng bytes, revision
kế tiếp và digest của predecessor đang được store chọn. Cold load,
compaction, settlement và reopen sau lỗi dùng xác minh đầy đủ.

Grant ghim hai frame vật lý từ lần đọc đã xác minh trong cùng scope. Sau
kiểm native và foreground, store kiểm lại tài nguyên, binding, deadline
và đọc đầy đủ hai frame để so từng byte. Pin là biến cục bộ, không qua
thao tác ghi hoặc lần gọi grant khác. Trường hợp sai padding, mất extent,
stop và hết hạn trong lần đọc cuối đều dừng trước dispatch. Deadline
1.000 ms, thứ tự kiểm trước ghi NOR và định dạng đĩa giữ nguyên.

Native Ubuntu VMware đạt 169/169 C++ và 5/5 ca gọi helper. Test với
compacted predecessor đối chiếu record set, last-good và trạng thái với
đường replay đầy đủ. ARM64 khớp source closure và reader notes. Cả ba
helper liên quan đổi byte, cần bộ ảnh LAB ký mới cho CP2. Đã đối chiếu
SHA-256 của archive giữa Windows và VM.
[Bằng chứng CP1 R31](../../build/evidence/rl09-vmware-release-proof-20261207/r31-cp1-evidence.tar).

### R31 CP2 cold reopen B1

Bộ LAB mới xác minh bảy bundle. Startup, cài B1, xác nhận và nhả giữ
slot nguồn đạt. Cold reopen từ bản sao đã dừng thoát 0, đọc lại dữ liệu
dịch vụ và hoàn tất xác nhận boot B mới. Trace ghi `plan_encode_verify`
37,334 ms và `grant_storage` 4,142 ms. Root gửi NOR ở 977,016 ms và
đọc lại ở 993,669 ms tính từ mốc trace. Đây là kết quả của lượt QEMU
này. Đọc ngoại tuyến xác nhận rolling head rev12, receipt khớp
operation và toàn sector NOR khớp hiệu ứng của plan.

Rollback tiêu thụ ba lần boot lỗi B theo bộ đếm phần cứng ảo rồi chọn
A. Root dừng xác nhận A tại `activation` với `remaining_ms=-2`. Trace
ghi requester ready ở 922,013 ms và `plan_encode_verify` 60,755 ms.
Đọc ngoại tuyến thấy head rev17, một intent và plan của boot fallback,
chưa có receipt. Toàn sector NOR khớp preimage của plan. Hai slot ký
khớp ảnh nguồn. Bản sao rollback đã dọn sau đối chiếu và archive.
[Bằng chứng B1 cold và rollback R31](../../build/evidence/rl09-vmware-release-proof-20261207/r31-cp2-terminal-evidence.tar).

Lần rollback thứ hai bắt đầu từ một fork mới của cùng B1 cold. Năm ảnh
gốc được kiểm SHA-256 trước và sau. Root hết hạn tại activation ở −3 ms
sau mốc requester ready 931,800 ms. Đối chiếu ngoại tuyến xác nhận
head rev17, intent và plan mới, chưa có receipt, toàn sector NOR
khớp preimage và hai ảnh slot không đổi. Đã dọn các ảnh fork và bản
khôi phục tạm sau khi giữ evidence. [Bằng chứng rollback lần hai](../../build/evidence/rl09-vmware-release-proof-20261207/r31-cp2-fallback-retry-evidence.tar).

### R31 CP2 A2 và điều kiện B3

A2 cài, kích hoạt, boot A và đọc lại dữ liệu qua dịch vụ. Root trace gửi
NOR ở 947,076 ms và đọc lại ở 963,834 ms. Kiểm ngoại tuyến cặp signed
A2/B1 cho thấy head rev6 và đúng receipt cho sector NOR theo plan.

Lần này Root đã hoàn tất cả hai lần kiểm proof release rồi gửi IPC. Manager
trả `forbidden`. Root ghi `rejected/error=3/broker_error=0`. Registry
ngoại tuyến ở rev8 và vẫn chứa hold chưa có release. Do thiếu điều kiện
predecessor, runner chưa mở B3. Đây là điểm chặn sau dispatch của lệnh
release và tách khỏi deadline xác nhận NOR. [Bằng chứng A2](../../build/evidence/rl09-vmware-release-proof-20261207/r31-cp2-a2-b3-evidence.tar).

### Kế hoạch đã duyệt để tối ưu replay cho xác nhận rollback

Hai lần fallback R31 đều boot A sau ba lần B lỗi. Đường kiểm trước NOR
hết hạn khi capture activation cuối còn đang chạy. Không bỏ capture
hay kiểm extent. `plan_encode_verify` trước grant vẫn là một điểm
có thể giảm chi phí CPU trong đường đã đọc đúng đầu vào.

`rauc_health_window::Verified` hiện xây cùng lịch sử hai lần. Hàm
`inventory::classify` replay để điền facts. Sau đó constructor dựng
lại index từ cùng files/boundary và replay để lấy `State`. Đề xuất
tách kết quả facts/state nội bộ trong `tests/lab/rauc_reader_inventory.hpp`,
cho `tests/lab/rauc_health_window.hpp` lấy cả hai kết quả của một
lần replay ở đường append foreground intent/plan. Nối test trong
`tests/unit/update/rauc_install_record_test.cpp`. Giữ wrapper phân loại
cho caller cũ, giữ full replay ở cold load, compaction, settlement và reopen
sau lỗi. Cần kiểm rằng hai index hiện có xử lý witness, suffix, name-stage
và optional pending giống nhau với mọi dạng payload được chấp nhận.
Chỉ dùng chung khi bình đẳng các đầu vào đã được chứng minh.

Đối chiếu thêm R31 cho thấy một khác biệt phải giữ. Index trong
`classify` chỉ thêm tên install, disarm, activation, last-good và
fallback nằm ngoài witness. Index của `Verified` gọi `add` cho mọi tên
ngoài witness, kể cả `owner.lock` và record health. `add` tăng
`entries` trước khi bỏ qua tên ngoài nhóm install. Dùng lại nguyên
`State` từ index của `classify` sẽ đổi số record dùng để tính quota.
Ca so sánh cần kiểm `entries` và `durable_entries()` với dữ liệu dạng
có và không có anchor, đồng thời giữ kết quả pending và lỗi staging.

CP1 so facts, state, latest-good và pending giữa hai đường với cold
target và fallback. Mutation ở checkpoint và record mới vẫn phải fail
closed. Giữ các ca hỏng bytes, extent, revoke, stop và expiry trước NOR.
Đo thời gian và số lượt replay. Không đổi public wire, schema, deadline
1.000 ms, rollback policy hoặc điều kiện durable intent/plan/grant.
CP2 cần fresh signed helper nếu đổi ELF, tiếp tục từ bản gốc đã xác
nhận và so full NOR/receipt/data sau terminal. Phương án này cần xem
xét cùng chẩn đoán Manager release để chỉ ký lại một cohort.

### R32 triển khai và CP1 rollback

Foreground append có predecessor do publisher ghim lấy facts và `State`
từ cùng một lần replay cho intent/plan. Index của đường này thêm mọi tên
ngoài witness để giữ `entries` dùng cho quota, kể cả `owner.lock` và
record health. Kết quả chỉ được chuyển sang caller sau khi phân loại và
kiểm tra đầy đủ. Cold load, compaction và settlement giữ đường cũ. Deadline
1.000 ms, điều kiện trước khi ghi NOR và thứ tự durable intent/plan/grant
giữ nguyên. Format và schema trên đĩa giữ nguyên.

Native trên Ubuntu VMware đạt 170 kiểm thử C++ và 5 kiểm thử tiến trình
helper. Regression kiểm `entries`, số durable/staging/fallback, facts và
kết quả phân loại ở dữ liệu có và không có anchor. Ca record health lỗi
vẫn bị từ chối. CP1 chưa đo timing rollback trong QEMU.
[Bằng chứng native R32](../../build/evidence/rl09-vmware-release-proof-20261207/r32-native-cp1.tar).

### R32 CP2 B1, cold reopen và rollback

R32 xác minh đủ bảy bundle mới. B1 đạt startup, cài bundle, boot B,
receipt, source release, đọc lại dịch vụ và cold reopen. Cold reopen
đạt cả kiểm tra ngoại tuyến. Rollback tiêu thụ ba lượt B lỗi và chọn A,
sau đó dừng ở `boot_capture` với `remaining_ms=-1`, sau khi activation
đã qua. `plan_encode_verify` đo 58,673 ms, nằm trong khoảng hai lần R31
(55,271–60,755 ms). Mẫu này chưa chứng minh giảm thời gian trên QEMU.

Kiểm tra ngoại tuyến trước khi dọn ảnh nhánh rollback ghi nhận head
revision 17, một intent, một plan và chưa có receipt. Toàn sector NOR
khớp preimage xác nhận, phần đuôi NOR và hai raw slot giữ nguyên. Đã
lưu serial bốn lượt, SHA ảnh và báo cáo ngoại tuyến trước khi dọn.
[Bằng chứng CP2 đến rollback](../../build/evidence/rl09-vmware-release-proof-20261207/r32-cp2-through-fallback.tar).

### R39 xác định lỗi xác nhận rollback trước NOR

R39 xác nhận B1 và cold reopen đạt trên Ubuntu VMware. Nhánh rollback
tiêu thụ đúng ba lượt B, chọn A và nhận đúng boot context. Root ghi
durable intent và plan trong hạn. Ở lần kiểm đầy đủ trước cấp grant,
`activation` báo `remaining_ms=-2`, `open=0`, `stop=0`; lần kiểm
metadata trước đó đã qua. Ba lần `activation_capture` đo được lần lượt
57,243 ms, 59,320 ms và 48,221 ms. Thời gian từ Root vào confirm tới
`leave` là 986,656 ms, sau 24 ms chuyển yêu cầu từ Main tới Root.

Đọc ngoại tuyến xác nhận head revision 17, một intent, một plan và
không có receipt. Toàn sector NOR khớp preimage của plan. Hai raw slot
giữ nguyên và khác biệt với parent chỉ nằm ở hai bộ đếm boot. Giữ ảnh
state, NOR và parent cold để truy vết. Chuỗi A2 → B5 tiếp tục từ bản B1
đã xác nhận riêng. [Serial rollback](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-rollback.tar) ·
[Đối chiếu ngoại tuyến](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-rollback-offline.tar) ·
[Đối chiếu toàn bộ NOR ngoài vùng biến môi trường](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-rollback-tail-audit.tar).

### R40 kiểm lại reserve records bằng preimage đã ghim

Mục tiêu là giảm đọc lặp ở `activation_capture` của fallback tại các cut
hiện có, giữ deadline gốc 1.000 ms. `RootJobRecordSession::capture` đọc
toàn bộ file trước khi phân loại record. Sau đó record đã ghi được đọc
lại bởi `verify_reserved_record`; slot trống được đọc lại kèm kiểm FIEMAP
bởi `verify_unused_records`. R40 ghim exact envelope của record
đã ghi và tập slot trống trong lần capture đầy đủ trước foreground. Pin
thuộc session/owner và reservation đã mở, giữ giới hạn bytes và số file
hiện hành. Tại mỗi cut dùng pin để gọi verifier hiện có ngay trên file
thật, tránh lượt đọc chỉ để phân loại lại. Slot trống vẫn phải có đủ
extent và toàn bytes bằng zero. Record đã ghi vẫn phải khớp exact bytes,
path, inode, kích thước và recheck sau đọc. Manifest, root/lock, layout,
quota, stop/revoke/deadline và các phép kiểm trước/sau capture giữ nguyên.

Phạm vi đã duyệt gồm `apps/update-agent/root_job_records.cpp`,
`apps/update-agent/include/sbk_edge/update/root_job_records.hpp`,
`tests/lab/rauc_journal_slot_adapter.hpp`,
`tests/lab/rauc_health_window_recovery.hpp` và regression liên quan.
Chỉ gọi đường này trong LAB rolling fallback từ pin đã được kiểm đầy đủ.
Giữ đường capture cũ cho các caller khác, bao gồm cold load và settle.
Không cấp pin từ caller DTO. Vẫn kiểm nguồn vật lý, frontier, boot/slot,
metadata, readers, policy, toàn bộ NOR và readiness Main tại đúng cut.
Intent và plan vẫn durable theo đúng thứ tự. Format, wire và migration
giữ nguyên.

CP1 so tương đương giữa capture đầy đủ và pin với record zero/complete,
kiểm thay bytes, inode, extent, layout, mất quyền hoặc hết hạn trước
exchange/grant. Ca âm phải giữ NOR nguyên, ca dương chỉ gửi một effect.
Đo phần đọc bản sao trên native và thời gian cut trên QEMU. CP2 ký bộ
ảnh LAB mới nếu ELF đổi, dùng parent đã xác minh và đọc lại durable
receipt, last-good cùng cả sector NOR.

Người dùng duyệt R40 và chạy chuẩn bị song song với ca reader v2 R39.
CP1 Ubuntu VMware đạt **45/45 RootJobRecord** và **139/139 reader, lineage,
rollback và rollover**. Native đo được đường kiểm pin không gọi lần đọc
phân loại, kiểm batch slot trống đúng một lần và vẫn so byte manifest,
record hoàn chỉnh bằng verifier hiện có. Thay byte record, mất extent,
khác session hoặc hết deadline đều bị từ chối. CP1 chưa đo thời gian trên
QEMU. Deadline 1.000 ms và chuỗi kiểm NOR giữ nguyên.
[CP1 R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-native-cp1.tar).

ARM64 build lại ba helper `rauc-install-lab`, `rauc-trial-dispatch-v2-lab`
và `rauc-health-owner-window-lab` cùng thư viện RootJobRecord đã sửa.
Đối chiếu 159 đầu vào chung với native trong 172 đầu vào mã nguồn ARM64
thực tế từ depfile. Tám helper khác giữ đúng byte của bộ R39. Bộ ảnh mới
dùng harness, gateway package và mô hình clock của R39 đã ghim.
[Đối chiếu ARM64 R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-arm64-parity.tar).

Kiểm offline trên Ubuntu VMware xác minh RAUC codesign và checksum ảnh
cho 7/7 release R40. Đọc từ ảnh đã ký cho thấy cả ba ELF mới khớp gói
ARM64 ở từng release, reader khai báo v3 và marker rolling giữ nguyên.
Harness R39 khớp từng tệp trong payload của bộ mới. Hồ sơ ký được đóng
lại sau khi bổ sung hai bảng SHA bị thiếu trong bước đóng gói bằng chứng.
CP2 chờ QEMU của nhánh reader v2 R39 hoàn tất.
[Hồ sơ ký R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-positive-signing.tar).

### R41 giảm chi phí kiểm byte zero và định danh reserve records

Trong QEMU R40, B1 đã xác nhận, nhả source và cold reopen. Rollback
chọn slot A sau ba lần B lỗi. Serial cho thấy check grant tới
`requester_ready` sau 955,318 ms trong Root rồi bị từ chối ở `activation`,
với `remaining_ms=-11`, `stop=0` và lần kiểm gần nhất đạt là `metadata`.
Ba lần `activation_capture` mất 45,488 / 50,827 / 28,996 ms, so với
57,243 / 59,320 / 48,221 ms ở R39. Bằng chứng này định vị đường lặp cần
đo thêm. Sau khi guest dừng, audit ngoại tuyến đọc head revision 17,
một intent, một plan và zero receipt. Toàn sector NOR khớp preimage của
plan, đuôi NOR và hai raw slot khớp parent. Chuỗi A2 → B5 R40 tiếp tục
từ bản B1 đã xác nhận độc lập.
[Rollback R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-rollback.tar) ·
[Kiểm ngoại tuyến R40](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-rollback-offline.tar).

Phạm vi người dùng đã duyệt là `platform/linux/src/durable_files.cpp` và
`tests/unit/platform/durable_files_test.cpp`, kèm tài liệu và evidence.
Tối ưu `LinuxFiles::Reservation::untouched` bằng so sánh exact byte theo
chunk với một vùng zero tĩnh, chỉ so số byte thực sự đọc được. Đo phần
đọc, so zero và kiểm file bằng workload có số record và kích thước như
rollback. Nếu số lần lấy metadata chiếm phần đáng kể, gộp các lần lấy
`stat` liền kề của cùng descriptor trong đường `verify_unused_records`
thành một mẫu tại mỗi cut, vẫn kiểm loại file, mode, owner, nlink, inode,
kích thước và tên ở từng cut hiện có. Giữ mọi kiểm sau đọc, sau FIEMAP,
trước/sau close, root/lock, id parent, quota, stop và deadline. Cả hai
thay đổi áp dụng cho phần kiểm đọc; không đổi API, format, phân bổ,
commit order, health proof, deadline 1 giây hoặc chuỗi kiểm trước NOR.

CP1 chạy toàn bộ durable-files, RootJobRecord và regression rolling
fallback. Ca âm bắt nonzero ở đầu/cuối chunk và chunk cuối ngắn,
short/failed read, mất extent, thay tên/inode, lỗi close, revoke và expiry.
Đo số syscall, thời gian so byte và thời gian toàn batch trên native.
Đối chiếu closure trước khi build/ký ảnh mới; re-link các helper tiêu thụ
thư viện Linux, xác minh byte đã ký. CP2 ưu tiên startup → B1 → cold →
rollback độc lập, lưu Main receipt, last-good và đối chiếu toàn sector
NOR với plan. Chỉ gộp kết quả job 5 R40 theo phần tương đương đã xác minh.

Người dùng duyệt triển khai song song với QEMU R40. Mẫu native 64 reserve
records qua `strace` cho thấy nhóm `fstat`, `openat`, `close` chiếm phần
lớn thời gian syscall. R41 dùng so byte theo chunk và lấy một mẫu `stat`
cho mỗi descriptor tại từng cut hiện có. Hai cut trước/sau I/O vẫn dùng
mẫu riêng. Với tên record, dùng `fstatat` không theo symlink trên parent
đã xác minh, rồi đối chiếu cùng định danh và metadata.

CP1 Ubuntu VMware đạt **60/60 durable files, 45/45 RootJobRecord và
139/139 reader, rollback và rollover**. Ba cặp đo native `-O3` của batch
64 record có trung vị nền 6,080–6,107 ms và R41 5,056–5,169 ms. Đây là
phép đo native trên cùng fixture. Cần kiểm deadline thực trong guest R41.
[CP1 và phép đo R41](../../build/evidence/rl09-vmware-release-proof-20261207/r41-native-cp1.tar).

R41 dùng đúng nguồn `durable_files.cpp` đã kiểm native cho hai cấu hình
build ARM64. Bản nền ở Windows đã có khởi tạo zero tường minh cho header
FIEMAP, được giữ trong R41. Ba Root helper và Manager được relink từ
liên kết nền đã tái tạo exact ELF bằng archive hiện hành, sau đó chỉ
thay object của durable files. Bốn helper phụ có link map chứng minh
không kéo object này và giữ đúng byte R40. Đã lưu toolchain, depfile,
source SHA, link và từng ELF trước khi ký ảnh mới.
[Đối chiếu ARM64 R41](../../build/evidence/rl09-vmware-release-proof-20261207/r41-arm64-parity.tar).

Kiểm offline R41 xác minh 7/7 bundle và exact bytes của ba Root helper
cùng Manager trong raw rootfs đã ký. Reader v3 và harness được đọc lại
từ ảnh. Đã dọn khóa ký LAB sau khi niêm phong hồ sơ. CP2 dùng startup mới
trên Ubuntu VMware và chỉ chạy sau khi chuỗi R40 kết thúc.
[Ký và đọc lại R41](../../build/evidence/rl09-vmware-release-proof-20261207/r41-cp2-positive-signed-readback.tar).

QEMU R41 dừng khi factory Manager thoát trước `listening`. Phân tích
object phát hiện Manager frozen dùng bảng virtual `DurableFiles` 216 byte,
trong khi object relink theo Root dùng 224 byte với thêm phương thức
`exchange_allocated_files`. Hai object Root có cùng layout 224 byte.
Kết quả này chặn bộ ảnh R41 đã ký. Bản ký lại cho rollback giữ nguyên
Manager R40 byte-for-byte, đồng thời dùng các Root helper R41 đã kiểm.
Tối ưu R41 cần thiết trong Root guard của rollback. Chưa có kết quả QEMU
rollback trên bộ ảnh đã sửa provenance.
[Terminal startup R41](../../build/evidence/rl09-vmware-release-proof-20261207/r41-cp2-startup.tar).

R43 đã ký và xác minh 7/7 release. Ba Root helper có byte R41, Manager
lấy exact bytes R40 theo gateway closure riêng. Kiểm `exchange_allocated_files`
và vtable từ object thật trước khi dùng lại Root archive. QEMU startup
đã đi qua lỗi factory Manager trước đó và bắt đầu cài B1.
[Kiểm ABI](../../build/evidence/rl09-vmware-release-proof-20261207/r41-manager-abi-rejection.tar) ·
[Đọc lại ảnh R43](../../build/evidence/rl09-vmware-release-proof-20261207/r43-cp2-positive-signed-readback.tar).

### R43 xác nhận rollback B1 trong deadline gốc

Trên Ubuntu VMware, ba lần boot B lỗi dùng hết bộ đếm tự nhiên. Boot tiếp
theo chọn A. Root xác thực grant, phát lệnh một lần tại 938,943 ms và đọc
lại NOR tại 950,429 ms tính từ lúc Root vào confirm. Chuỗi kiểm deadline
guest, Main, preimage và NOR giữ nguyên. Inspect sau effect ghi durable
receipt và last-good với zero dispatch bổ sung.

Trên ảnh đã dừng, đọc lại head revision 19 và đúng một receipt. Operation,
boot, slot A, last-good và toàn sector NOR khớp plan. Toàn phần NOR sau
vùng env và cả hai raw slot khớp cold parent. Guest kiểm cấu hình, dữ liệu
dịch vụ và credential trên A rồi nhả source. Auditor offline ban đầu còn
tên thư mục R40, đã sửa đường dẫn audit và kiểm lại đúng ảnh R43 đã dừng
mà không boot lại. Readback cold B1 cũng đạt.
[Serial rollback R43](../../build/evidence/rl09-vmware-release-proof-20261207/r43-cp2-rollback.tar) ·
[Đối chiếu ngoại tuyến R43](../../build/evidence/rl09-vmware-release-proof-20261207/r43-cp2-rollback-offline.tar).
