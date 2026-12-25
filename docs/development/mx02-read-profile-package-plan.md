# MX02 CP0–CP2 · Gói profile Modbus chỉ đọc

Ngày 10/12/2026. MX02 đã đóng ở phạm vi spike sau khi người dùng duyệt CP3. MX02 thuộc [GAP02 và roadmap](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md), với đầu ra là contract gói, PoC decoder, golden, version/rollback và ước lượng triển khai. Phép thử dùng Ubuntu VMware, native x86_64 trước và ARM64 QEMU sau. Board thật và OP01 để sau.

## CP0 · Chốt hợp đồng gói và baseline

Đối chiếu [loader hiện hành](../../libs/profiles/README.md),
[golden của DV04](dv04-device-profile-plan.md) và cách
`PollingProfileCatalog` chọn đúng `(profile_id, profile_revision)`.
Pin source, schema, fixture và binary đối chứng. Dùng lại kết quả baseline
khi các đầu vào liên quan khớp hash. Nếu khác, chạy nhóm test profile trên
Ubuntu VMware từ cùng snapshot sẽ dùng cho PoC.

| Đầu vào hiện có | Hành vi dùng làm đối chứng |
| --- | --- |
| PM5300, profile rev1, schema v1 | RTU FC03, float32 MSW-first, kiểm dấu công suất, scale W/Wh, số 0, NaN/Inf và block ngắn. |
| SG33CX, profile rev1, schema v2 | RTU FC04, `uint16`/`uint32` và LSW-first. Kiểm device code trước phát mẫu, sentinel all-ones theo độ rộng và số 0 hợp lệ. |
| EH12, profile rev1, schema v3 | TCP FC04, integer MSW-first có dấu/không dấu, giới hạn sau scale và hành vi lỗi nhiều block của `battery.fault`. |

**Đề xuất hợp đồng.** PoC nhận một thư mục gói gồm `manifest.json` và
`profile.json`. Manifest chứa `format` (`sbk.device-profile-package`),
`package_schema_version`, `profile_id`, `profile_revision` và
`profile_sha256` của đúng byte trong `profile.json`. Version gói định
nghĩa lớp bao. Schema của mapping lấy từ `profile.json`, revision profile
định danh lần phát hành mapping. Gói hiện hành chỉ ánh xạ vào `PointId`
và instance đã có trong catalog. Metadata model/firmware theo provenance
của fixture, còn kiểm model thật thực hiện ở mốc board.

- Giữ trần hiện hành của profile là 16 KiB, 16 block, 64 point và 125 word
  mỗi block. Đề xuất manifest tối đa 4 KiB, tên hai tệp cố định, đọc file
  thường có giới hạn. Từ chối trường hoặc version lạ, link, tệp dư, tên
  trùng và gói vượt giới hạn. Adapter chỉ nhận FC03/FC04 theo schema.
- Dùng lại loader hiện có cho mapping, chất lượng, identity và decoder.
  Đối chiếu ID/revision ở manifest với profile đã validate. Cùng ID/revision
  phải trỏ tới cùng nội dung đã pin. Bản khác byte cần revision mới, hoặc
  được từ chối nếu revision đã có. Nạp lại cùng gói là idempotent.
- Catalog và file raw v1–v3 hiện hành tiếp tục theo contract cũ, không cần
  chuyển dữ liệu. PoC chạy với kho riêng. Đường tích hợp Manager, Web, xuất
  bản gói và xác thực người phát hành là phần estimate sau thử nghiệm.

**Đạt CP0 khi** có đặc tả và ma trận reader/profile, ba baseline có nguồn
golden độc lập, chốt artifact A để rollback và định nghĩa những lần ghi bền
cần ngắt thử ở CP2. Bằng chứng gồm manifest đầu vào, lệnh và kết quả baseline
hoặc dẫn lại evidence có đúng hash.

## CP1 · Kiểm tương thích decoder trên native

Gom thay đổi loader gói và fixture vào một lượt build incremental. Giữ
`sbk-edge-device-profile-tests` làm regression gốc. Thêm harness PoC gọi
đúng loader và decoder C++ hiện hành. Đối chiếu `PointId`, instance,
đơn vị, quality và giá trị theo sai số tương ứng của golden. Khi quality
lỗi, mẫu rỗng giữ nguyên ý nghĩa, kể cả khi số 0 cũng là kết quả hợp lệ.

| Ca kiểm | Điều kiện đạt |
| --- | --- |
| Raw v1/v2/v3 qua binary mới | Ba profile và catalog cũ đọc đúng golden. File raw và metadata phát hành giữ nguyên SHA-256. |
| Bọc gói cho ba raw profile | Cùng payload byte và cùng response words cho cùng kết quả raw/gói, gồm identity, lỗi truyền và dữ liệu ngoài miền. |
| Reader cũ và version tương lai | Chạy binary đối chứng đã pin với raw profile và catalog cũ, so với golden. Loader gói mới chỉ nhận `package_schema_version` và schema mapping mà nó hỗ trợ. |
| Gói B hợp lệ | Dựng SG33CX rev2 dành riêng cho LAB, dịch offset của một point trong block hợp lệ. Simulator trả hai giá trị phân biệt tại offset cũ/mới. Oracle cố định độc lập với manifest và mapping. Preview chỉ ra đúng register thay đổi, giá trị ở hai phiên bản và các point giữ nguyên. |
| Ca từ chối | Hash sai, trùng key, file thiếu/dư hoặc link, sai ID/revision, trùng revision khác byte, yêu cầu FC ghi, offset/point sai, vượt cỡ file/array và schema không hỗ trợ. Preview/reject giữ nguyên lựa chọn active và không gửi yêu cầu ra bus. |

Lệnh baseline có sẵn từ root repo khi preset native đã cấu hình:

```sh
cmake --build --preset linux-debug --target sbk-edge-device-profile-tests
ctest --preset linux-debug -R '^ModbusReadProfile\.' --output-on-failure --no-tests=error
```

**Đạt CP1 khi** kết quả raw/gói của cả ba baseline khớp golden, preview
B cho kết quả khác A đúng oracle và tất cả ca từ chối giữ nguyên state.
Lưu exit code, báo cáo theo ca, hash input/binary và gói A/B. Chạy sanitizer
parser/lifetime theo phạm vi thay đổi trước khi chốt CP2.

## CP2 · Kích hoạt và rollback trên Ubuntu VMware

PoC dùng một owner foreground và một kho ext4 scratch. Lưu từng gói theo
identity và hash, giữ artifact A đã xác minh khi thử B. Chỉ staging sau
khi gói qua kiểm tra; preview chạy trên golden, không thay thiết lập bus.
Với B, owner dừng phiên poll A, mở phiên thử B trên cùng bus, kiểm identity
và thu đủ mẫu bắt buộc theo deadline hữu hạn. Mẫu thử B được giữ trong
harness tới khi xác nhận. Nếu B lỗi, đóng phiên thử, mở lại A và kiểm mẫu
mới dưới epoch mới. Tại mỗi thời điểm chỉ có một transport owner của bus.

Khi probe B đạt, publish một bản ghi lựa chọn chứa generation cùng định
danh/hash của active và bản đã xác nhận trước đó. Dùng staging, đồng bộ
file và thư mục, rồi thay bản ghi lựa chọn nguyên tử trong cùng filesystem.
Chỉ báo thành công sau khi kiểm lại nội dung và đồng bộ bền. Rollback có
chủ đích tạo generation lựa chọn mới trỏ tới đúng A đã lưu và đã kiểm lại
hash, rồi mở Runtime probe bằng phiên mới. Nếu kết quả ghi chưa xác định,
reopen và xác minh record đã commit. Trước đổi record phải mở lại A. Sau
đổi record nhưng trước sync thư mục, chỉ chấp nhận A hoặc B khi record và
package xác minh thành một trạng thái hoàn chỉnh. Sau commit bền phải mở
lại B. Gói stage chưa được record tham chiếu không được tự chọn.
Record hỏng hoặc thiếu artifact đã xác minh làm owner dừng mà không phát
mẫu `good` sai nguồn. PoC dùng lại API durable-files hiện có cho phần I/O.

| Ca kiểm | Native trước | ARM64 QEMU sau |
| --- | --- | --- |
| B bị từ chối trước khi apply | Kiểm record active A và hash giữ nguyên sau gói hỏng. Verify không mở phiên B. | Boot 1 lặp ca hash sai, ghi kết quả trước khi thử B hợp lệ. |
| B hợp lệ về định dạng nhưng probe lỗi | Sai device code hoặc timeout toàn probe. Sau khi đóng B, A đọc lại giá trị theo oracle bằng epoch mới. | Boot 1 tiêm một ca lỗi chạy thật qua PTY, ghi A vẫn active và có mẫu mới. |
| Apply B và cold reopen | Chốt B, dừng/reap process, chạy process mới từ cùng kho, kiểm B còn đọc đúng mapping. | Boot 1 xác nhận B. Boot 2 mở cùng disk và đọc đúng B với boot ID khác. |
| Rollback B → A | Chọn lại A qua lệnh của harness, kiểm generation tăng, hash A trùng baseline, giá trị A và quality đọc lại đúng sau restart. | Boot 2 rollback A và kiểm mẫu thật. Boot 3 cold reopen A, kiểm provenance và giá trị cũ. |
| Ngắt giữa các bước ghi | Tiêm lỗi trước publish, sát đổi record, sau đổi record trước sync và ngay sau durable commit. Reopen kiểm đúng A/B theo điểm cắt, bỏ qua draft và không phát lại apply. Kiểm cả artifact active hỏng và predecessor không xác minh được. | Dùng ba boot trên để xác nhận hành vi sau shutdown/boot lại. Fault injection từng điểm cắt thuộc evidence native. |

Dùng image ARM64 LAB 256 MiB với thư viện và fixture được pin từ cùng
source đã qua native. Stage hai gói A/B và runner trong overlay riêng,
một QEMU mỗi lúc, một data image xuyên suốt ba lượt. Đo `MemAvailable`
trước, trong lúc probe và sau test. Gate là ít nhất 25% `MemTotal` ở các
mốc đo, swap 0 và không OOM. Lưu boot ID, exit code, serial, active/
previous ID-revision-hash qua từng mốc, mẫu từ simulator, hash đĩa sau khi
guest dừng và báo cáo theo ca. Evidence tách native khỏi QEMU.

**Đạt CP2 khi** cả hai kiểu rollback đạt gồm probe B lỗi phục hồi A và
chọn lại A sau khi B đã xác nhận, có kiểm đọc đúng dữ liệu sau reboot.
Chốt báo cáo spike với estimate riêng cho import/export, quản lý phiên
bản và quyền, nối Manager/Runtime, preview vận hành và kiểm thử. Review
đóng MX02 theo [bảng checkpoint](dv01-mx02-mx05-closure-checkpoints.md#mx02--thiết-kế-gói-profile-chỉ-đọc).

## Phạm vi chỉnh sửa dự kiến

| Vùng | Tệp hoặc component |
| --- | --- |
| Package decoder | `schemas/device-modbus-profile-package-v1.schema.json`, `libs/profiles/include/sbk_edge/profiles/modbus_profile_package.hpp`, `libs/profiles/src/modbus_profile_package.cpp`, `libs/profiles/CMakeLists.txt`. Giữ hợp đồng decoder raw hiện hành. |
| Test và PoC | `tests/unit/profiles/modbus_profile_package_test.cpp`, fixture và golden mới dưới `tests/fixtures/profiles/`, `tests/integration/mx02_profile_package_test.py`, `tests/qemu/mx02-profile-package-lab.cpp`, `tests/CMakeLists.txt`. Dùng lại baseline EH12 cho đối chứng TCP và simulator DV04 cho RTU tại `tests/qemu/dv01-rtu-lab.cpp`, bổ sung hai giá trị đối chứng tại offset A/B theo chế độ MX02. |
| QEMU | Thêm lựa chọn MX02 trong `tools/qemu/build-arm64-wan-lan.sh`, `tools/qemu/run-arm64-wan-lan-256mib.sh` và `tests/qemu/wan-lan-256mib-init.sh`. Dùng lại kernel, rootfs và package cache đã xác minh. |
| Tài liệu | [README profiles](../../libs/profiles/README.md), tài liệu này, bảng checkpoint và [SESSION.md](../../SESSION.md). Khi thực hiện mới ghi contract thực tế và kết quả. |

Cuối từng checkpoint, xác minh archive bằng chứng trước khi dọn file
chuyển, store/ảnh scratch hết tham chiếu và file tạm trên Windows/Ubuntu.
Giữ baseline, cache incremental và đầu vào còn dùng.

## Kết quả trên Ubuntu VMware

| Mốc | Kết quả thực tế |
| --- | --- |
| CP0 | Binary đối chứng build trước thay đổi đạt 12/12 ca raw. Pin SHA-256 của binary, ba profile, ba schema và golden. |
| CP1 | Native Debug đạt 12/12 raw, 4/4 package và smoke `manager-runtime-polling-process` với catalog hiện hành. ASan/UBSan đạt 4/4 package. Fixture B chỉ thay vị trí đọc công suất từ register 5030 sang 5032. |
| CP2 native | A đọc 28.000 W. B sai device code bị chặn trước telemetry và A đọc lại 28.000 W với epoch mới. B hợp lệ đọc 42.000 W và được chọn bền vững. Rollback đọc lại 28.000 W từ đúng hash A. Tám ca dừng tiến trình khi apply/rollback và ba ca hỏng artifact/record đều đạt. |
| CP2 ARM64 QEMU | Ba boot trên cùng ext4, runner và guest exit 0. Boot 1 chạy 4/4 ca package v1–v3, từ chối B lỗi và xác nhận B hợp lệ. Boot 2 mở lại B rồi chọn A. Boot 3 mở lại A và đọc đủ năm point đúng quality, giá trị, revision và SHA-256. |

QEMU dùng 256 MiB. `MemAvailable` khi giữ phiên RTU thấp nhất
161.064/208.332 KiB (77,3%), swap 0, không có dấu hiệu OOM trong log kernel.
Fault injection native dừng process tại từng điểm cắt. Ba boot QEMU
xác nhận mở lại sau shutdown và dùng lại đĩa scratch. Mất điện vật lý và
độ bền storage trên board thuộc nghiệm thu target.

27 đầu vào source/profile đã đối chiếu giữa Windows và snapshot VMware
sau chuẩn hóa LF. Native và ARM64 dùng cùng snapshot.
VM giữ `tests/CMakeLists.txt` của baseline và ghép đúng đoạn đăng ký MX02.
ARM64 dùng overlay CMake compile-only sẵn có trong kho công cụ VMware.
Archive đã xác minh đủ 65 tệp, gồm manifest, log, serial, hai gói fixture
A/B và SHA-256 đĩa sau từng boot. Đã dọn file chuyển trên Windows, staging
và đĩa scratch trên Ubuntu VMware. [Tóm tắt](../../build/evidence/mx02-cp2-20261210/summary.json) ·
[Bằng chứng](../../build/evidence/mx02-cp2-20261210/mx02-evidence.tar.gz) ·
[Biên nhận dọn dẹp](../../build/evidence/mx02-cp2-20261210/cleanup.json).

## Biên bản chốt CP3

| Tiêu chí | Kết quả rà soát ngày 10/12/2026 |
| --- | --- |
| Schema và PoC chỉ đọc | Loader kiểm manifest có version, giới hạn file, SHA-256 của payload và khớp ID/revision rồi dùng decoder Modbus hiện hành. Format package v1 độc lập với schema mapping v1–v3. Preview dùng golden và không mở bus. PoC kiểm probe trước khi thử ghi lựa chọn bền vững trên ext4. |
| Tương thích v1–v3 | Đối chiếu XML baseline và bản mới đạt 12/12 ca raw cho PM5300, SG33CX và EH12. Native Debug và ASan/UBSan đạt 4/4 ca gói. Cùng bốn ca gói đạt trong QEMU ARM64. Kiểm 1/1 smoke catalog cũ qua Manager → Runtime. |
| B lỗi thì phục hồi A | Native và QEMU ghi `trial_rejected_recovered`. Thiết bị mô phỏng trả sai mã nhận dạng với B. Phiên mới đọc đủ năm point từ A, công suất 28.000 W, generation 1 và SHA-256 của lựa chọn giữ đúng baseline. |
| B đã xác nhận rồi rollback chủ đích về A | Native và QEMU đọc 42.000 W từ B ở generation 2. Sau khi mở lại B, rollback về A tạo generation 3 và đọc 28.000 W. Lượt mở lại cuối xác nhận đúng SHA-256 của manifest và payload A. Serial xác nhận ba boot ID riêng trên cùng đĩa. |
| Phục hồi và truy vết | Đã kiểm lại 65 thành viên archive, 27 hash đầu vào hiện tại và đoạn đăng ký test MX02. Rà báo cáo native, serial và lệnh QEMU để xác nhận tám lần dừng process, ba ca hỏng dữ liệu, hai artifact A/B và trạng thái sau mỗi boot. Archive giữ lệnh và đầu vào để tái chạy với đĩa scratch mới. |

Các đầu vào được kiểm khớp kết quả đã lưu nên CP3 dùng lại bằng chứng
CP0–CP2, không build hoặc boot lại. Kết luận đủ tiêu chí đóng spike MX02.
GAP02 P1 giữ phần tích hợp sản phẩm gồm quyền nhập/xuất, xác thực nguồn
phát hành, vòng đời Manager/Runtime, preview Web và regression triển khai.
Kiểm TCP v3 ở mức decoder với golden EH12. Hai ca vòng đời dùng SG33CX
qua RTU mô phỏng. Các kết quả mất trạng thái sau ngắt thuộc fault injection
process và khởi động lại LAB.

## Ước lượng triển khai sau PoC

| Hạng mục | Đầu ra để nghiệm thu | Ngày công |
| --- | --- | ---: |
| Nhập/xuất và kho gói | Nhập gói có kiểm nguồn phát hành, ID/revision, quota và quyền. Xuất lại đúng artifact theo hash. | 2–3 |
| Tích hợp Manager/Runtime | Quản lý active/last-good, quyền apply, dừng/mở owner và phục hồi sau lỗi hoặc restart dịch vụ. | 3–5 |
| Preview Web | Hiển thị mapping thay đổi, kiểm quyền từ backend và báo trạng thái apply/rollback. | 2–3 |
| Hồi quy triển khai | Kiểm catalog cũ, profile v1–v3, cả hai ca rollback và lỗi giữa các bước ghi trong luồng tích hợp. | 2–3 |
| **Tổng effort GAP02 P1** | **Tích hợp sản phẩm trong phạm vi một gateway.** | **9–14** |

Ước lượng giả định catalog điểm giữ nguyên và dùng lại loader, adapter
bền vững, cơ chế xác thực/quyền của sản phẩm và fixture LAB. Hạng mục kho
gói đi trước tích hợp vòng đời. Preview có thể làm song song khi contract
đã ổn định, sau đó gom hồi quy. Nghiệm thu board, OP01 và xây hạ tầng phát
hành mới được tính riêng khi xác định phạm vi.
