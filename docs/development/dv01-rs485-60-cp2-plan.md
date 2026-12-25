# DV01 CP2 · 60 inverter RS485 qua Manager → Runtime

Ngày 10/12/2026. Người dùng đã duyệt và DV01 CP2 LAB đã đạt trên Ubuntu VMware. [DV01 CP1 đã đạt native](dv01-rs485-60-inverter-lab-plan.md#kết-quả-cp1-native-trên-ubuntu-vmware) với 60 Unit ID qua adapter PTY trực tiếp. CP2 kiểm luồng Manager quản lý cấu hình, Runtime sở hữu polling và phục hồi trên cùng đĩa dữ liệu LAB. Nghiệm thu board và OP01 thực hiện ở mốc riêng.

## Điều kiện phải chứng minh

1. Manager lưu 60 inverter, cấp đúng cấu hình và Runtime thu được 60 mẫu đúng ID trên cùng một bus RS485 mô phỏng. Đối chiếu cả trạng thái đã áp dụng và dữ liệu thực đọc từ thiết bị.
2. Cấu hình polling v1 hiện tại dùng được qua cặp Manager/Runtime mới, với giới hạn và định danh lưu trữ hiện hành.
3. Áp dụng cấu hình lỗi phục hồi cấu hình đã xác nhận gần nhất. Quay về cặp binary cũ đọc được kho polling v1 đã lưu trước đợt thử v2.
4. Chạy native Ubuntu VMware trước, sau đó ARM64 QEMU trên cùng môi trường. Chốt CP2 khi đủ ca dương, ca từ chối, phục hồi và provenance.

## Thiết kế đề xuất

| Ranh giới | Polling v1 | Polling v2 trong LAB |
| --- | --- | --- |
| Tài liệu | `schema_version: 1`, 1–32 thiết bị, schema hiện hành. | `schema_version: 2`, cùng cấu trúc trường và 1–60 thiết bị. Runtime áp trần thực bằng mức nhỏ nhất trong 60, ngân sách hardware và giới hạn projector hiện có. |
| Lưu bền | File `devices.json`, format `sbk.polling` v1, binding `polling-v1`, root v1 đang dùng. | File `devices.json`, format `sbk.polling` v2, binding `polling-v2`, root LAB riêng. Phân loại đúng version từ deployment, file metadata và JSON trước khi mở worker. |
| IPC | `manager.polling.v1`, protobuf và ABI cũ, quyền `runtime_owner`. | Cùng envelope và receipt, thêm capability `manager.polling.v2` cho phiên chỉ định. Hai peer phải thương lượng v2. Manager chặn cả Get và receipt từ phiên v1 trên endpoint v2. Runtime kiểm version và binding nhận được trước apply. |
| Phạm vi kích hoạt | Mặc định của binary mới và đường cấu hình cũ. | Opt-in từ bootstrap tin cậy của cả hai phía, kiểm hardware LAB, endpoint/key và root riêng của cohort. Từ chối dùng v2 ở composition bảo vệ OTA/COW hoặc các đường reset/catalog chưa có contract v2. |

Giữ trần tài liệu logical 16 KiB, generation 32 KiB và frame IPC profile
256 MiB 32 KiB. Mẫu 60 inverter đã ước lượng khoảng 11 KiB. Gate CP2 đo
byte canonical và kích thước frame thực. Một bus có một owner và Unit ID
duy nhất trong bus. Giữ kiểm profile, digest, revision/CAS, deadline,
quyền peer và tie-break receipt hiện tại.

Giữ định dạng v1 để đọc lại kho đã lưu và dùng trong rollback. Cặp mới
chọn v1 hoặc v2 trước khi mở store. Chỉ một mode polling hoạt động tại một
thời điểm. Manager kiểm đồng nhất JSON version, catalog/hardware và
metadata file với mode. Runtime kiểm thêm binding/version trước khi đổi
owner, dùng buffer có trần theo policy đã chọn. Tránh cấp phát lại theo
mỗi lần dựng projection. Giữ nguyên trần 32 trên đường khởi động v1,
default reader và mọi nhánh sử dụng format v1. Việc mở rộng v2 có root
mới, nên CP2 không có migration chuyển đổi hoặc ghi đè cấu hình v1.

### Hai ca rollback

| Ca | Cách kích hoạt | Cách xác nhận |
| --- | --- | --- |
| Cấu hình lỗi trên cặp mới | Xác nhận v2-A 60 ID. Lưu v2-B với revision profile mà catalog Manager đã nạp, còn Runtime không hỗ trợ. Dùng apply/receipt thật. | Manager ghi v2-B là desired và nhận `failed`. Confirmed vẫn là đúng v2-A theo generation, revision và digest. Runtime nhả owner cũ rồi mở lại v2-A, có epoch phù hợp và đọc đủ 60 ID. Lặp sau restart để kiểm trạng thái lưu bền. |
| Quay về cặp binary v1 | Chạy cặp cũ đã pin với root v1 và lấy baseline. Kích hoạt/chốt v2 bằng cặp mới. Dừng sạch, giữ cùng data image rồi khởi động lại cặp cũ với cấu hình triển khai v1 ban đầu. | Old Manager mở đúng kho v1, old Runtime nhận bản v1 và lấy mẫu thật. So `devices.json`, ID kho, epoch, revision, generation và digest của v1. Trước khi reboot, chứng minh v2 đã confirmed bền vững và v1 vẫn giữ canonical input đã pin. Đối chiếu v2 sau rollback để thấy dữ liệu của hai root vẫn phân biệt được. |

Rollback cấp binary/service LAB dùng hai gói x86_64 hoặc ARM64 thật,
cùng đĩa dữ liệu. Không đổi trực tiếp `current`, `confirmed`, catalog
hay nội dung generation để tạo kết quả. Việc tích hợp format v2 vào
Root/RAUC và A/B sản phẩm có gate riêng.

## Phạm vi file/component dự kiến

| Thành phần | File/component và thay đổi |
| --- | --- |
| Cấu hình | `schemas/polling-v2.schema.json` mới, `libs/config/include/sbk_edge/config/polling_config.hpp`, `libs/config/src/polling_config.cpp`. Chia sẻ kiểm tra trường, giữ v1 làm mặc định và thêm policy v2 có giới hạn riêng. |
| Manager | `apps/manager/include/sbk_edge/manager/polling_owner.hpp`, `apps/manager/polling_owner.cpp`, `apps/manager/config_ipc_lab.cpp`. Chọn owner theo mode, kiểm binding/schema metadata cùng vị trí root và khóa, chọn đúng capability LAB. Reuse save/confirm, CAS và rollback hiện có. |
| Runtime | `apps/runtime/managed_main.cpp`, `apps/runtime/polling_apply.cpp` và header tương ứng, `apps/runtime/device_polling.cpp` và header tương ứng. Validate mode trước mở transport, dùng sức chứa có giới hạn, giữ đường rollback confirmed và bổ sung bằng chứng đọc theo ID trong LAB. |
| Manager IPC | `libs/ipc/include/sbk_edge/ipc/manager_config/{types,client,server,codec}.hpp` và `libs/ipc/manager_config/{client,server,codec}.cpp`. Thương lượng capability bổ sung và kiểm theo session. Giữ schema Protobuf, kiểu frame và mã lỗi tương thích. |
| Fixture và runner | `tests/qemu/dv01-rtu-lab.cpp` thêm mode PTY phục vụ Runtime, reuse oracle nhiều Unit ID. Test mới `tests/integration/dv01_manager_fleet_test.py`, regression `tests/unit/manager/polling_owner_test.cpp`, `tests/unit/ipc/manager_config_test.cpp`, và đăng ký ca phù hợp trong `tests/CMakeLists.txt`. QEMU dùng nhánh riêng trong `tools/qemu/{build-arm64-wan-lan.sh,run-arm64-wan-lan-256mib.sh}` và guest runner `tests/qemu/{wan-lan-256mib-init.sh,wan-lan-256mib.py}` nếu cần stage hai cặp binary. |
| Tài liệu và evidence | Tài liệu này, [contract Manager/Runtime](manager-runtime-polling.md), [bảng checkpoint](dv01-mx02-mx05-closure-checkpoints.md) và [SESSION.md](../../SESSION.md). |

### Cách xác minh 60 mẫu qua Runtime

- Fixture SG33CX phục vụ các thanh ghi với công suất và bộ đếm phân biệt
  theo từng Unit ID. Mỗi yêu cầu kiểm CRC và unit đã cấu hình. Case
  healthy dùng đủ Unit ID 1–60 trên một bus. Phân biệt Logical Device ID
  với Unit ID để phát hiện nhầm chỉ mục hoặc nhầm binding.
- Opt-in LAB cung cấp snapshot kiểm thử của Runtime, đọc từ cùng nguồn
  `latest` và cùng epoch/generation đã apply. Bản tin nhỏ, phân mảnh
  theo số dòng cố định và giới hạn số lượt quan sát. Đối chiếu đủ 60 cặp
  Device ID/Unit ID, giá trị, quality và tuổi mẫu. Socket/status API cũ
  giữ hành vi mặc định. Bằng chứng gắn revision/digest của chính cấu hình
  active, ngoài số lượng giao dịch phía simulator. Ca 60 PV dùng công suất
  phát và mẫu từng inverter làm oracle. Ca đối chứng có PCC của managed
  polling hiện tại tiếp tục kiểm riêng qua đường IEC104.
- Kiểm timeout giữ nguyên cơ chế quarantine và từ chối dùng phản hồi muộn.
  Dừng rồi mở lại owner theo vòng đời hiện có, đọc lại đầy đủ. Ca cô lập
  bus trên native dùng 59 thiết bị ở bus chính và một thiết bị đối chứng ở
  bus thứ hai. Ca này giữ tổng số thiết bị trong trần 60.
- Giữ policy đọc `max_age_ms = 1000` và `max_skew_ms = 500` của bài
  đối chứng ban đầu. Ghi số đo và báo rõ nếu có stale/skew. Mẫu expired
  giữ quality tương ứng, không dùng lại giá trị cũ như mẫu mới.

## Thứ tự kiểm thử

### 1. Native trên Ubuntu VMware

1. Pin source/build đã nghiệm thu v1 và lấy hash cặp binary baseline.
   Nếu cache hiện có thiếu provenance, dựng lại từ snapshot baseline trước
   khi sửa. Chuẩn bị manifest/profile và một ext4 LAB tạm tách khỏi store
   đang dùng của người dùng.
2. Gom build incremental các target bị ảnh hưởng. Chạy unit/codec và
   smoke `manager-runtime-polling-process` trước kịch bản mới. Kiểm v1
   1/32 hợp lệ, 33 sai. V2 33/60 hợp lệ, 61, vượt trần hardware, document
   hoặc frame quá giới hạn, trùng Device ID/Unit ID, thiết bị sai profile,
   root/binding nhầm và receipt lỗi đều bị chặn.
3. Cặp mới ở mode v1 đọc được baseline cũ. V2 mode chỉ nhận peer được
   phép đúng capability. Kiểm hai phía ghép lệch mode và yêu cầu Get/receipt
   sai feature. Mở nhầm root v1 bằng mode v2 phải dừng trước khi khởi tạo hoặc
   thay đổi kho. Restart để kiểm receipt phiên cũ không xác nhận nhầm revision mới.
4. Chạy v2/60 healthy, timeout/reopen, xác minh 60 mẫu, lỗi apply/last-good
   và downgrade service về cặp v1 trên cùng đĩa. Kiểm one owner, bộ nhớ,
   audit, thời gian poll và data hash. Native phải đạt trước khi stage
   QEMU. Chỉ chọn sanitizer của vùng parsing/lifetime hoặc stop/concurrency
   bị ảnh hưởng theo checkpoint.

### 2. ARM64 QEMU trên Ubuntu VMware

1. Pin cùng source/profile/fixture đã kiểm native. Build/stage mới và
   baseline ARM64 với toolchain/ABI và hash rõ ràng. Mở một QEMU mỗi lần.
   Tái dùng runner managed polling, guest 256 MiB, hai NIC và một ổ dữ liệu
   scratch mới. Dùng chung kernel/rootfs đã pin khi đúng closure. Chạy cả
   60 inverter trên một PTY, bus còn lại trong inventory để rảnh ở ca này.
2. **Boot 1.** Seed và đọc v1 bằng cặp cũ. Dừng dịch vụ sạch, dùng cặp mới
   ở mode v1 để đọc lại. Sau đó chọn mode v2 và chạy 33/60, gồm lỗi
   apply/rollback last-good. Ghi durable snapshot và process terminal.
3. **Boot 2.** Khởi động mới cặp v2 trên cùng ổ dữ liệu. Giữ v2-B là
   desired lỗi và v2-A là confirmed từ Boot 1. Kiểm Runtime đọc lại đúng
   v2-A qua đường phục hồi và lấy đủ mẫu 60 ID. Chạy fault RTU một lần,
   nhả owner rồi mở lại, đối chiếu snapshot và quality.
4. **Boot 3.** Chọn cặp binary v1 cũ, mount cùng ổ dữ liệu, nhận đúng v1
   qua Manager → Runtime và xác nhận 32 mẫu. So v1 canonical digest và
   các ID/version, kiểm v2 vẫn đọc được trong đối soát offline. Lưu serial,
   terminal và hash đĩa trước dọn. Stop/reap trước khi đọc hoặc chuyển
   phase ghi đĩa.

## Tiêu chí đạt và bàn giao

- DUT thực lưu và cấp đúng cấu hình qua Manager IPC, receipt đúng vai trò,
  phiên, version, digest và deadline. Runtime polling đủ 60 ID đúng
  binding, không dựa riêng vào `applied` hoặc tổng công suất.
- V1 đọc và rollback được bằng binary cũ thực. Negative v1 33 và mixed
  session bị chặn trước khi tạo effect. V2 last-good phục hồi khi cấu
  hình desired lỗi. Quarantine/reopen giữ được semantics của CP1.
- Native và QEMU có evidence đủ. QEMU giữ `MemAvailable ≥ 25%` tại các
  mốc đo dự án, swap 0, không OOM. Báo latency theo mốc và điều kiện LAB.
- Archive tối thiểu có source/build manifests, hash phần mềm v1/v2 và
  profile, config/generation/digest đã che secret, kết quả unit/process,
  log boot và báo cáo đủ ID cùng số liệu timing/quality/RAM. Xác minh
  archive trước khi dọn PTY, process, đĩa scratch, staging và transfer tạm
  ở Windows/Ubuntu. Giữ artifact còn tham chiếu và cache incremental.

Sau khi đạt, ghi **DV01 CP2 LAB** và giữ mốc nghiệm thu RS485 vật lý của
DV01 trên board. OP01 tiếp tục sau khi người dùng rà thiết kế dữ liệu.

## Kết quả trên Ubuntu VMware

| Ca kiểm | Native x86_64 | ARM64 QEMU 256 MiB |
| --- | --- | --- |
| V1 và V2 qua Manager → Runtime | Cặp mới đọc đúng 32 ID từ kho v1. V2 đọc 33 và 60 ID, xác minh giá trị, quality, sequence và tuổi mẫu theo từng Unit ID. | Boot 1 tái lập đủ 32/33/60 ID trên kho và process ARM64. |
| Rollback cấu hình lỗi | Desired rev5 nhận `failed`. Runtime mở lại đúng confirmed rev4 và lấy đủ 60 mẫu. | Boot 1 giữ desired rev3 và confirmed rev2. Boot 2 khởi động mới từ cùng đĩa và đọc lại đủ 60 mẫu từ rev2. |
| Timeout và phản hồi muộn | Bus 59 thiết bị bị quarantine, thiết bị thứ 60 ở bus khác vẫn đọc tốt. Mở PTY mới khôi phục dữ liệu. | Boot 2 gửi phản hồi muộn sau timeout, kiểm owner cũ chặn đọc tiếp và owner trên PTY mới đọc đủ 60 ID. |
| Rollback cặp binary cũ trên cùng data | Cặp v1 cũ đọc lại cả 32 Unit ID. Store ID, epoch, revision, generation và SHA-256 của cấu hình v1 giữ đúng. | Boot 3 đọc lại cả 32 Unit ID qua cặp ARM64 v1 cũ. Hash tài liệu và định danh của cả hai kho khớp mốc Boot 1. |

Native Debug đạt 12/12 ca PollingOwner/config, 19/19 ca IPC liên quan và
`manager-runtime-polling-process`. Fixture tích hợp v2 chặn trùng ID hoặc
trạm, 61 thiết bị, tài liệu quá giới hạn, schema sai, hai chiều ghép sai
mode và trỏ mode v2 vào root v1. Unit test kiểm giới hạn inventory thấp
hơn 60, từ chối 33 ở v1 và đo frame protobuf 11.426 byte. File cấu hình
60 thiết bị trên đĩa dài 17.230 byte do JSON thụt lề. Manager v2 cấp
bản compact với giới hạn 16 KiB, giữ nguyên trần frame 32 KiB.

QEMU Release chạy tuần tự ba boot với cùng đĩa ext4, mỗi boot có boot ID
riêng và guest/QEMU exit 0. MemAvailable thấp nhất tại các mốc lấy mẫu là
155.048/208.332 KiB (74,4%). Không ghi nhận swap hoặc OOM. Tuổi lớn nhất
của mẫu trong lần quan sát đủ 60 ID là 112 ms native và 374 ms QEMU.
Các số đo này thuộc SG33CX mô phỏng qua PTY. Timing điện và driver RS485
thuộc nghiệm thu board.

Native và ARM build chung snapshot cô lập. 28/30 đầu vào kiểm trực tiếp
khớp workspace Windows sau chuẩn hóa LF. Hai entry point `config_ipc_lab.cpp`
và `managed_main.cpp` sử dụng baseline VMware ghép các hunk DV01 để tách
thay đổi OP02/OTA đang có ở workspace. Archive có hash hai cây, diff overlay,
hash binary v1/v2, toolchain, profile, log unit/process, serial và hash đĩa
sau từng lần QEMU đóng. Tích hợp với toàn bộ thay đổi đồng thời ở Windows
còn chờ kiểm khi ghép các nhánh.

[Tóm tắt kết quả](../../build/evidence/dv01-cp2-20261210/summary.json) ·
[Archive bằng chứng](../../build/evidence/dv01-cp2-20261210/dv01-cp2-evidence.tar.gz) ·
[Biên nhận dọn dẹp](../../build/evidence/dv01-cp2-20261210/cleanup.json).

### Kiểm hồi quy B4, B5 và R4 ngày 12/12/2026

Ubuntu VMware đạt test PTY hai bus, deadline ngắn không phát request,
phản hồi muộn bị cách ly và owner đọc được dữ liệu sau khi cấp phiên PTY
mới tại endpoint LAB đã khai báo. Native Runtime đạt ca ba block mất
325 ms mỗi block và suite Manager → Runtime 60 inverter. QEMU ARM64 256 MiB
chạy ba boot apply, cold reopen và rollback. Pha apply đọc được 32 device
v1, 33 và 60 device v2. Pha reopen đọc lại đủ 60 sau timeout và thay phiên
PTY. Pha rollback đọc lại bằng cặp binary v1 đã pin. Chưa kiểm timing và
phục hồi trên dây RS485 thật.
[Bằng chứng native](../../build/evidence/source-review-20261212/native-evidence.tar.gz)
và [bằng chứng ba boot](../../build/evidence/source-review-20261212/qemu-evidence.tar.gz).
