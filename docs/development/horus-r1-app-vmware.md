# Horus R1 — Manager Web và Runtime trên Ubuntu VMware

Phạm vi CP0–CP2 được người dùng duyệt ngày 10/12/2026. Kiểm bộ ứng dụng
development/LAB với đúng SDK và rootfs `horus-r1-headless-05`. Kết quả nhằm
chuẩn bị gói ứng dụng thử trên Horus, hỗ trợ các mốc PL01, PL03, PL04 và
PL10. Việc nạp ảnh, kiểm I/O vật lý và xác nhận triển khai trên board thuộc
đợt sau. [Firmware và SDK R1](../boards/sbk-edge-horus/linux61-baseline.md).

## CP0 — Đầu vào đã xác minh trên VMware

- Ubuntu 22.04.5 VMware chạy build native trong userspace Noble đã có.
  SDK R1 GCC 12.4.0 được giải nén và relocate trong thư mục riêng. Xác
  minh SHA-256 của SDK, rootfs ext4 và `parameter.txt` khớp từ artifact
  đã phát hành nội bộ. Rootfs trích bằng `fakeroot debugfs` đọc được loader
  ARM64 và thư viện OpenSSL, libstdc++, zlib, libuuid. Bản trích thử đầu
  phát sinh cảnh báo quyền sở hữu, đã thay bằng lần trích sạch và dọn bản cũ.
- Snapshot private có 1.099 tệp khớp Windows share lúc pin, HEAD
  `3a1c9883efe793295b02ecaf19fe3f959c66543f`. Manifest SHA-256
  `8ff6ea4912f13b91e5e9e0a69f2fe0499d8745a09157a504d4ac90c17f14dcf8`.
  Host protoc đã đối chiếu bản và hash từ nghiệm thu PL10.
- Giữ source snapshot chung cho native/ARM64. Dùng cache dependency hiện
  có ở chế độ chỉ đọc, build tree riêng và CMake opt-in cho ARM64 LAB.
  R1 cấp cả UUID/zlib headers và thư viện, truyền đường dẫn sysroot trực
  tiếp khi FindUUID của Drogon không tự dò được.

| Mẫu PL03 | Bằng chứng LAB dùng đối chiếu | Phần cần thiết bị thật |
| --- | --- | --- |
| PM5300 | Golden RTU FC03, word order, dấu và đơn vị power/energy | Phiên bản firmware, CT/chiều meter và đọc từ bus thực |
| SG33CX | Golden RTU FC04, identity, sentinel, batch polling DV01 và gói MX02 | Đối chiếu model/firmware, truyền nhận RS485 và timeout thực tế |
| EH12 | Golden TCP FC04, scale/dấu và quality khi thiếu block | Đối chiếu firmware và kết nối thiết bị thật |
| SolarBK/EVN | Baseline Aster tách ba phiên bản map. Giữ các ca IOA, register và quy ước dấu theo danh mục profile đã triển khai | Master/HIL và các ca điều khiển thuộc gate tương ứng |

[Baseline Aster](aster-baseline.md) · [Golden fixtures](../../tests/fixtures/profiles/) ·
[Nghiệm thu MX02](mx02-read-profile-package-plan.md#biên-bản-chốt-cp3).

## CP1 — Native và cross-build đã đạt

| Kiểm | Kết quả |
| --- | --- |
| Native PL10 | 6/6 nhóm CTest, gồm HTTPS, phiên/role, capabilities IPC, provisioning và shutdown |
| Native Runtime | 16/16 ca process, 27/27 core và 55/55 lab Runtime |
| Golden P0 | 12/12 profile reader và 4/4 gói Modbus |
| Native P3 | 1/1 nhóm veth/PTY với bốn topology, kiểm binding/stale/restart; đối chiếu mạng VM trước/sau khớp |
| Firefox 130 | Xác minh TLS, quyền đọc, carrier, PTY, tuổi quan sát và mất IPC; thay đổi carrier hiển thị trong 1,010 giây |
| Cross-build R1 | GCC 12.4.0, Release, warnings-as-errors; link `sbk-edge-runtime`, `sbk-edge-ipc-lab`, `sbk-edge-linux-ports-lab`, `sbk-edge-manager-web` |

Lượt cấu hình ARM64 đầu báo thiếu opt-in của IPC LAB. Lượt sau báo
FindUUID không tự thấy libuuid. Dùng tùy chọn CMake đã có và đường dẫn
SDK R1 cho UUID/zlib. Source, schema, dữ liệu và chính sách runtime giữ
cùng nội dung đã pin. Kết quả test gồm nhóm liên quan và không đại diện
cho CTest đầy đủ toàn repo.

## CP2 — Tích hợp ARM64 QEMU user-mode đã đạt

| Kiểm | Kết quả |
| --- | --- |
| ELF và ABI | Bốn binary AArch64, loader `/lib/ld-linux-aarch64.so.1`; loader R1 đã phân giải dynamic dependency của từng binary với thư viện trong rootfs R1 |
| Runtime CLI | `--version`, kiểm cấu hình 2 RS485/2 Ethernet và vòng đời `--run-lab` đạt; stop exit 0, dọn đủ bốn worker |
| HTTPS thực | 7/7 nhóm gồm profile 1/1, 2/2, 3/4 và 2/2 low-memory, phân quyền, phiên, giới hạn request, TLS, mất IPC và cấu hình lỗi |
| P3 qua HTTPS | Cùng binary ARM64 chạy bốn profile với veth/PTY. Carrier đổi trong 0,669 giây. Runtime restart, thay epoch và Web phục hồi trong 6,056 giây. Trạng thái link ngoài namespace khớp trước/sau |

QEMU 6.2 dùng `-cpu cortex-a53` và gọi loader từ đúng rootfs R1 với
`--library-path` chỉ tới các thư viện R1. Lượt dùng `-L` trỏ vào rootfs từng
làm bài kiểm tạo khóa LAB thất bại khi phép duyệt đường dẫn từ `/` bị chuyển
sang cây filesystem khác. Cách gọi loader trực tiếp giữ namespace của bộ
kiểm, và phép thử sinh đủ 10 file khóa mode `0600`. Lượt dùng CPU mặc định
có login 504. Probe PBKDF2 600.000 vòng đo 2,908–2,995 giây với `max` và
1,421–1,520 giây với `cortex-a53` trên cùng VM. Các lượt lỗi được lưu riêng.
Deadline login 3 giây, PBKDF2 và kiểm TLS/quyền truy cập giữ theo source
đã pin. Không dùng số đo QEMU làm timing trên board.

Đã kiểm lại hash của 1.099 tệp nguồn, bốn binary và gói ứng dụng. Gói
21.912.526 byte, có binary, Web UI, profile LAB và manifest đầu vào.
Windows đọc lại archive và xác minh SHA-256
`021f47c321c3ef28e20cf4c045fa2e5f29e1a7ba6f7a2074fee6f8656469c2e8`.
[Gói ARM64](../../build/evidence/horus-r1-app-vmware-20261210-r1/horus-r1-apps-lab-arm64.tar.gz) ·
[Log HTTPS](../../build/evidence/horus-r1-app-vmware-20261210-r1/arm64-https.log) ·
[Log P3](../../build/evidence/horus-r1-app-vmware-20261210-r1/arm64-p3.log).

Sau khi xác nhận tiến trình kết thúc và gói trên Windows đã khớp, đã dọn
wrapper, probe tạm, staging và bản sao archive trên VM. Fixture đã tự dọn
khóa/CA, socket và profile Firefox. Giữ SDK, rootfs trích sạch, snapshot và
cây build cho lần kiểm incremental. Không có commit hay kết quả CI mới.
[Biên bản cleanup](../../build/evidence/horus-r1-app-vmware-20261210-r1/cleanup.log).

CP2 khép phần kiểm ABI và tích hợp ứng dụng trong LAB trên VMware. QEMU
user-mode dùng kernel của VMware. Nghiệm thu kernel/BSP, boot và mount
`/data` qua reboot, I/O vật lý, P0/HIL, `systemd` và triển khai trên board
thuộc các gate target. Bản compact tiếp tục thuộc nhánh build image.

## Rà roadmap sau CP2

| ID | Kết luận và tiêu chí còn lại |
| --- | --- |
| PL01 | Đạt phạm vi khảo sát ABI/toolchain/image cho Horus R1 eMMC LAB. Đã đọc lại SHA-256 trên Windows của SDK GCC 12.4.0, ext4, `parameter.txt`, firmware tổng và gói app. Manifest R1 gắn đúng gói ứng dụng và CP2 xác minh loader/thư viện. Hồ sơ có lệnh build, cách nạp, điều kiện R1/R2 và danh sách cần kiểm sau khi nạp. [Hồ sơ đích và hướng dẫn nạp](../boards/sbk-edge-horus/linux61-baseline.md#firmware-nạp-tổng-emmc-từ-headless-r1). |
| PL02 | Đợi board để lấy log RS485, WAN/LAN, RTC và watchdog theo từng I/O. VMware có bằng chứng mô phỏng để chuẩn bị kịch bản bench. |
| PL03 | Có baseline Aster và golden LAB cho PM5300, SG33CX và EH12. Cần chốt danh sách P0, revision và nguồn của từng golden, cùng danh sách ca HIL. Tiêu chí của spike PL03 là có danh sách HIL. Kết quả thực thi HIL được ghi ở các hạng mục tích hợp tương ứng. |
| PL04 | Đạt native lifecycle và cross-build bốn target LAB bằng SDK R1. Cần preset Horus R1 chính thức trong repo và một lần configure/build tái lập bằng preset đó. |
| PL10 | Phần mềm LAB đã đạt native, sanitizer P3 và ARM64 user-mode. Cần triển khai và đối chiếu mapping, driver, carrier vật lý và Web trên đích. [Biên bản P3](p3-linux-ports-vmware.md). |

## Kế hoạch CP3 trên Ubuntu VMware

Mục tiêu là hoàn tất quy trình build LAB Horus R1 cho PL04 và hoàn thiện
hồ sơ baseline/golden P0 cho PL03. Chốt kết quả theo phạm vi phần mềm đã
kiểm. Board thật để sau. Chat build image tiếp tục phụ trách bản compact.

| Bước | Việc làm và điều kiện đạt |
| --- | --- |
| 1. Chọn snapshot và đối chiếu bằng chứng | So SHA nguồn, fixture, schema, dependency, compiler/flags và môi trường giữa bộ CP2 Horus và các lượt PL10/P3. Hai manifest hiện trùng 49/50 tệp overlay, khác `tests/pl10/p3_ports_test.py`. Đọc chênh lệch trước khi chọn fixture CP3. File trùng chỉ là đầu vào để kiểm khả năng dùng lại kết quả. Ghi rõ bộ test nào dùng lại và bộ nào chạy mới. |
| 2. Preset Horus R1 cho PL04 | Thêm preset `horus-r1-lab-release` trong `CMakePresets.json` và wrapper `cmake/toolchains/horus-r1.cmake` gọi toolchain Buildroot của SDK đã xác minh. Lấy đường dẫn SDK, rootfs, QEMU và host protoc từ tham số cấu hình. Kiểm hash protoc, ABI và đường dẫn tìm OpenSSL/zlib/UUID trong sysroot. Chạy configure từ build tree trống và build đúng bốn target CP2 với warnings-as-errors. Có negative test setup thiếu/sai đầu vào và danh sách ELF dependency khớp rootfs. |
| 3. Nghiệm thu native PL04/PL10 | Kiểm đủ nhóm Runtime/Registry/IPC/PL10/P3 trong phạm vi milestone. Chạy `build-variant-contract`, `runtime-lab-process` và bộ CTest ở `tests/pl10` theo cấu hình tương ứng. Chốt Debug/Release native, ASan/UBSan parser/binding/lifetime và Clang 19 TSan IPC, publish/shutdown. ASan/TSan dùng Protobuf/Abseil đồng bộ. Dùng lại các nhóm đã có bằng chứng tương đương sau bước 1. Kiểm UID thường, thiếu quyền, stop/restart, không còn tiến trình/fixture và tập tin đóng gói đúng danh sách. |
| 4. ARM64 và bàn giao | Nghiệm thu gói dựng từ preset bằng QEMU user-mode Cortex-A53, loader R1 và TLS có xác minh. Nếu binary khác hash CP2, chạy lại HTTPS, P3 và restart trên đúng gói mới. Nếu binary, rootfs, emulator, fixture và môi trường khớp, dùng lại kết quả CP2. Đầu ra gồm lệnh tái lập, gói LAB và manifest. |
| 5. Baseline/golden P0 cho PL03 | Song song với test, cập nhật `aster-baseline.md` và ma trận P0 theo model/profile/revision, nguồn/hash và test tương ứng. Đối chiếu các fixture PM5300, SG33CX, EH12 và ba map SolarBK/EVN nếu nằm trong P0. Chạy lại nhóm golden nào thay đổi. Nếu nguồn Aster ở đường dẫn cũ vẫn thiếu, dùng snapshot/manifest tham chiếu có sẵn và ghi dòng nào thiếu bằng chứng nguồn. Mỗi model trong P0 phải có golden kiểm được cùng ca HIL cần làm mới đề xuất gạch. |

Phạm vi dự kiến sửa cấu hình build ở hai tệp nêu trên và tài liệu
`linux-build.md`, `cmake/toolchains/README.md`, `aster-baseline.md`,
`SESSION.md`. Dùng các test/fixture sẵn có. Giữ nguyên schema hardware v1,
API, IPC, deadline, layout và dữ liệu. Luồng này không cần migration. Đợt
CP3 chốt LAB; bảng trạng thái theo từng ID vẫn theo tiêu chí roadmap.

Lưu lệnh, log, manifest và checksum trước khi dọn fixture/scratch Windows
và VMware. Giữ artifact nghiệm thu, SDK và cache incremental có tham
chiếu. CP3 mới là kế hoạch và chưa chạy ở lượt rà soát này.

## Nghiệm thu CP3 ngày 11/12/2026

Người dùng duyệt preset R1, golden P0 và kiểm VMware. Snapshot CP3 có
1.100 tệp, lấy từ CP2 và đối chiếu ba đầu vào thay đổi. Hai tệp build là
`CMakePresets.json` và `cmake/toolchains/horus-r1.cmake`. Fixture P3 lấy
bản đã kiểm legacy negotiation, role và pin server. Xác minh cuối cho
thấy hash của cả 1.100 tệp giữ đúng snapshot.

| Phép kiểm | Kết quả |
| --- | --- |
| Preset PL04 | Configure từ cây trống, build mặc định 4/4 target Release bằng GCC 12.4.0 và warnings-as-errors. Bốn thử âm từ chối SDK thiếu, rootfs hoặc QEMU sai và protoc sai hash. Cài thử vào staging bằng UID 1000. Hash và byte của hai executable có install component khớp gói nghiệm thu. |
| Native Debug và Release | Mỗi cấu hình đạt 8 ca build variant, 16 ca Runtime lifecycle, 27 core, 55 Runtime lab, 78 registry, IPC 41 codec + 32 query + 39 status, PL10 6/6 nhóm và P3 1/1 nhóm. P3 gồm mất binding, snapshot quá hạn, restart và peer cũ. |
| ASan/UBSan và Clang 19 TSan | Mỗi cấu hình đạt 121 ca RuntimeCore/registry/profile và 4/4 nhóm PL10/P3, gồm shutdown và pipeline IPC/HTTPS ở bốn topology. Không ghi nhận lỗi sanitizer trong các lượt đạt. |
| ARM64 app | Bốn ELF dùng loader và thư viện R1. Runtime CLI lifecycle, HTTPS 7/7 và P3 bốn profile qua QEMU user-mode Cortex-A53 đều đạt. P3 có legacy negotiation, khóa sai hoặc thiếu quyền; carrier đổi sau 0,475 giây và snapshot phục hồi sau restart trong 5,890 giây. |
| Golden PL03 | Native và ARM64 đều đạt 61 ca đối chiếu thiết bị và mapping. [Ma trận baseline P0 và HIL](aster-baseline.md#pl03--ma-trận-baseline-p0). |

Gói LAB 21.916.902 byte đã được đọc lại trên Windows và khớp SHA-256
`e22220a1d9c73c38e61e3636fe18708ce8e5f97e844cf1d7428a3a05cb4d205d`.
[Gói ARM64 CP3](../../build/evidence/horus-r1-cp3-20261210-r1/horus-r1-apps-lab-arm64-cp3.tar.gz) ·
[Log QEMU HTTPS](../../build/evidence/horus-r1-cp3-20261210-r1/arm64-https.log) ·
[Log QEMU P3](../../build/evidence/horus-r1-cp3-20261210-r1/arm64-p3.log).

Đầu vào ngoài overlay của P3 có khác biệt nên chạy lại sanitizer trên
snapshot CP3. TSan dùng `CMAKE_BUILD_WITH_INSTALL_RPATH=ON` trong cây test
sau lỗi generate Ninja. Runner ASan đầu bị gián đoạn do chỉnh script lúc
đang chạy. Lượt sau dùng bản runner riêng và lấy lại kết quả đầy đủ từ
cùng cây build. Các lượt đầu và lệnh kiểm nằm trong hồ sơ.

Đã xác nhận archive log trên Windows rồi dọn 2.490.822.656 byte allocated
trên VM, gồm staging, bản sao archive, Release native và cây kiểm
sanitizer/golden dùng một lần. Giữ SDK/rootfs R1, snapshot, cache ARM64 và
native Debug. [Archive log CP3](../../build/evidence/horus-r1-cp3-20261210-r1/cp3-logs.tar.gz) ·
[Biên bản dọn dẹp](../../build/evidence/horus-r1-cp3-20261210-r1/cleanup.log).

PL03 và PL04 đã gạch trong roadmap. Board Horus còn kiểm boot, `/data`,
cổng vật lý, triển khai PL10 và các ca HIL đã xác định. Bản compact tiếp
tục ở chat build image. Chưa commit hoặc chạy CI cho đợt này.

## Checklist một lượt trên Horus thật

Lượt này dùng **Horus R1 headless eMMC** khớp SDK đã kiểm. Firmware tổng
có ID `horus-r1-headless-05-full-01`. Trong hệ điều hành, ID kỳ vọng là
`horus-r1-headless-05`, kernel `6.1.118`, kiến trúc `aarch64`.

**Điều kiện gạch PL10 trong cùng lượt.** Chuẩn bị gói Runtime → IPC → Web
ARM64 đạt trên VMware và đem đúng gói đó lên Horus để đối chiếu carrier
trên từng jack, node UART, quyền Web và epoch sau restart. Gói staging
Horus CP2 dùng nguồn `production_uart`. [Hướng dẫn bench](../../board_profiles/sbk-edge-horus/README.md) ·
[Kết quả CP0–CP2](#kết-quả-pl10-arm64-trên-ubuntu-vmware).

### Chuẩn bị trước bench

- **Board và hồi phục.** Horus/eMMC đủ dung lượng cho layout GPT R1, nguồn
  ổn định, cáp console COM9, cáp USB nạp, RKDevTool, ảnh phục hồi và bản sao
  dữ liệu/cấu hình đọc được ngoài board. Ghi revision và layout hiện hành.
  Firmware tổng ghi GPT và khởi tạo `userdata`. Nếu board đã có đúng kernel
  và layout R1, có thể dùng quy trình cập nhật riêng rootfs để giữ `userdata`.
  [Firmware, SHA-256 và quy trình nạp](../boards/sbk-edge-horus/linux61-baseline.md#firmware-nạp-tổng-emmc-từ-headless-r1).
- **Mạng và RS485.** Hai cáp Ethernet, mạng bench có DHCP, máy đối chứng
  và một peer RS485 có Unit ID, baud/parity và giá trị thanh ghi đã biết.
  Peer có thể là thiết bị thật hoặc USB–RS485 với simulator chạy slave.
  Chuẩn bị Modbus master chạy trên Horus bằng SDK R1. Ghi nhãn đầu nối,
  đối chiếu A/B, GND và pinmux, giữ một owner mở mỗi bus. Dùng thanh ghi
  đọc trong lượt test. [Cổng và chip cần xác minh](../boards/sbk-edge-horus/implementation-roadmap.md#đề-xuất-image-tối-giản-cho-bsp-linux-61118-r1).
- **RTC và watchdog.** Chuẩn bị pin RTC, giờ UTC đối chứng và cách cô lập
  đồng bộ giờ mạng. Xác nhận công cụ đọc RTC và harness watchdog chạy
  được trên R1. Chuẩn bị phép thử ngừng nuôi watchdog có kiểm soát, một
  owner và console ghi log liên tục.
- **Ứng dụng.** Gói staging PL10 ARM64 CP2, `hardware.json`
  cho board, tài khoản viewer/restricted và khóa IPC riêng. Chạy từ
  staging có quyền thực thi bằng UID thường. Gói hiện có dùng chứng
  chỉ SAN `localhost` cho smoke loopback. Với HTTPS LAN, cấp chứng chỉ
  theo IP LAN và CA tin cậy trên máy tính dùng trình duyệt. Kiểm
  SHA-256 firmware và app trước khi chuyển. [Gói staging PL10 ARM64](../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/horus-r1-pl10-arm64-20261211-r1.tar.gz) ·
  [Cấu hình HTTPS và quyền](pl10-manager-https.md).

### Thứ tự chạy và tiêu chí đạt

| Bước | Việc làm | Tiêu chí và bằng chứng |
| --- | --- | --- |
| 1. Boot R1 | Ghi COM9 từ U-Boot đến login. Đọc `/etc/sbk-edge/image-release.json`, `uname -m`, `uname -r`, `systemctl --failed --no-pager` và bảng phân vùng. | Đúng build ID, kernel và kiến trúc, boot từ eMMC, vào console. Lưu serial boot và layout/`PARTUUID` thực. Dừng phép thử phụ thuộc nếu boot hoặc layout sai. |
| 2. `/data` | Dùng `findmnt --mountpoint /data` hoặc kiểm entry `/data` trong `/proc/mounts`. Đối chiếu `PARTUUID` của `userdata`. Ghi tệp marker trong thư mục thử riêng bằng UID dự kiến, lưu SHA-256 và `sync`. | `/data` mount ext4 đọc/ghi từ đúng phân vùng. Sau lần tắt/bật nguồn ở ca RTC, mount lại cùng phân vùng và marker giữ nguyên SHA-256. Lưu boot ID và kết quả đọc kiểm trước/sau. |
| 3. Ethernet · PL02 | Kiểm từng đầu RJ45 rồi cắm đồng thời. Ghi link, IP, route, `ethtool` và DHCP khi rút/cắm từng dây. Giữ console hoặc đường quản trị trên cổng còn lại. | Khớp nhãn vật lý ↔ interface/MAC ↔ ID WAN/LAN theo profile. Đúng tốc độ theo cổng/peer, địa chỉ và route. Link và kết nối phục hồi khi cắm lại. |
| 4. RS485 · PL02 | Chạy master trên Horus, thử từng bus theo mapping `/dev` và cấu hình serial. Đọc thanh ghi đối chứng, ngắt peer để gây timeout rồi nối lại. | Request/response đúng bus, giá trị khớp peer. Khi ngắt ghi timeout hoặc chất lượng mất dữ liệu, khi nối lại nhận mẫu mới. Lưu mapping đầu nối ↔ device node ↔ ID logic và log từng cổng. |
| 5. RTC · PL02 | Ghi RTC và giờ UTC đối chứng, cô lập NTP, tắt máy sạch và ngắt nguồn trong khoảng thời gian đã ghi. Khi bật lại, đọc RTC trước khi đồng bộ giờ rồi đọc lại marker `/data`. | Xác định đúng thiết bị RTC. Giờ tiếp tục qua mất nguồn và phù hợp thời gian đã trôi trong dung sai bench. Lưu giờ đầu/cuối, thời lượng và sai lệch. Khôi phục đồng bộ giờ trước bước TLS. |
| 6. Web · PL10 | Trên máy tính cùng mạng quản trị, mở `https://<IP-LAN-của-Horus>:8443/web.html#gw-ports-horus` sau khi HTTPS LAN được triển khai. Kiểm chưa đăng nhập, viewer, restricted, Runtime dừng rồi khởi động lại. Đổi link từng RJ45 và đối chiếu ID/serial trên Web. | Nghiệm thu khi máy tính xác minh được HTTPS theo IP LAN, WAN bị chặn, phân quyền đúng, Web báo mất nguồn và đọc lại sau restart với epoch mới. Khi rút dây LAN đang dùng, xác nhận kết nối phục hồi sau khi nối lại. Lưu log Runtime/Manager, phản hồi API và ảnh Web. |
| 7. Watchdog · PL02 | Làm cuối sau khi lưu log và `sync`. Ghi driver, owner và timeout. Thực hiện ca ngừng nuôi watchdog đã chuẩn bị, giữ COM9 và đọc lại boot ID, reset cause nếu có, cùng marker `/data`. | Board tự reset trong khoảng tương ứng timeout, boot lại được và marker còn đúng. Lưu mốc ngừng nuôi và log reset để chứng minh watchdog đã tác động. |

Lưu một bộ bằng chứng có model/revision, build ID, SHA-256 firmware/app/config,
layout, mapping từng cổng, log COM9 và kết quả `PASS`, `FAIL` hoặc `BLOCKED`
theo từng dòng. Gạch PL02 khi đủ Ethernet, RS485, RTC và watchdog. Gạch
PL10 khi đủ Web, quyền, mapping/trạng thái cổng vật lý và khôi phục sau
restart trên Horus. Sau khi lưu log, dọn marker, khóa/CA, tài khoản tạm
và staging do lượt thử tạo. Firmware compact/A/B dùng [hồ sơ riêng](../boards/sbk-edge-horus/compact-ab.md).

## Kế hoạch CP0–CP2 cho PL10 đọc cổng thật trên Horus R1

**Đã duyệt CP0–CP2.** Đầu ra là gói staging ARM64 có Runtime đọc cổng
Linux, xuất snapshot qua Unix IPC và Manager HTTPS đưa trạng thái lên PL10.
Gói nhắm Horus R1 headless eMMC `horus-r1-headless-05`, chạy bằng UID
thường và Web qua HTTPS loopback/SSH tunnel. Firmware compact/A/B theo
[hồ sơ build riêng](../boards/sbk-edge-horus/compact-ab.md). CP2 bàn giao gói để
chạy [lượt bench đã lập](#checklist-một-lượt-trên-horus-thật).

### Dùng lại luồng đang có

Production bootstrap x86_64 đã có bằng chứng cho Ethernet. Working tree
đã có `--ipc-config`, capability `production.ports.read` và đường Web v3.
CP0 xác định snapshot đã nghiệm thu để dùng chung với luồng P3. Phần
production hiện xử lý RS485 như cổng chưa hỗ trợ, Web v3 chỉ xác minh
identity cho Ethernet. Preset Horus hiện build các executable LAB. Gói
lượt này dùng `sbk-edge-runtime-production` và `sbk-edge-manager-web`,
với preset staging ARM64 riêng dựa trên SDK R1. Dùng đường cross-build LAB
đã kiểm của CMake làm môi trường build, kiểm đúng hai target và closure
trước đóng gói. Gate `production` x86_64 và quy trình phát hành giữ phạm vi
hiện tại. [Tuyến P3](production-build-plan.md#đợt-đưa-trạng-thái-cổng-production-qua-ipc-lên-pl10) ·
[Preset SDK R1](../../cmake/toolchains/README.md#horus-r1-arm64-lab).

### Phạm vi trạng thái quan sát

| Cổng | Cách Runtime quan sát | PL10 hiển thị |
| --- | --- | --- |
| Ethernet | Dùng `NetlinkLinkObserver` và binding hiện có theo tên hoặc MAC được cấu hình. Ràng buộc danh tính namespace, ifindex và MAC, kiểm lại trước khi publish. Chốt ánh xạ jack ↔ interface ↔ ID WAN/LAN từ inventory bench. | ID logic, admin up/down, carrier up/down/unknown, xác minh danh tính và tuổi quan sát. Hạ carrier trên binding còn hợp lệ chỉ thay đổi trạng thái đúng cổng. |
| RS485 | Đọc metadata node UART từ đường dẫn `/dev` trong profile, giữ descriptor `O_PATH` và đối chiếu inode, `st_rdev` cùng nguồn UART qua sysfs `dev_t`/driver hoặc parent đã chọn. Kiểm lại binding khi publish. Duy trì owner transport hiện hành. | ID logic, node hiện diện/thiếu/chưa xác minh và tuổi. `direction` là khai báo cấu hình, còn DE/RE, half-duplex, truyền nhận và Modbus dùng kết quả PL02. |

Profile Horus dùng `hardware.json` v1 với `environment=production` và ID
ổn định. Tên giao diện, MAC và `/dev` dùng giá trị bench xác nhận, không
đoán từ tên UART2/UART9. Mẫu cấu hình bàn giao đánh dấu selector cần điền.
Trùng đích, node sai kiểu, nguồn UART sai, mất binding bắt buộc hoặc
không còn chắc danh tính đều chặn dữ liệu liên quan. Thiếu optional vẫn
giữ ID và reason. Restart xác minh lại binding và sinh epoch mới. Giữ
độ mới 600 ms cho tài nguyên, 1 giây cho snapshot và `ready_for_control=false`.
Net-agent sở hữu thay đổi mạng. Phạm vi serial chỉ đọc metadata, không
gọi ioctl cấu hình, gửi frame hoặc chạy polling thiết bị.

### Các checkpoint

| Mốc | Triển khai dự kiến | Điều kiện đạt |
| --- | --- | --- |
| **CP0 · Chốt đầu vào và contract** | Pin snapshot P3 có bằng chứng native, schema/descriptor v1–v3, SDK/sysroot/rootfs R1, host protoc, toolchain, dependency lock và emulator. Rà stable selector, mẫu inventory, giới hạn và dữ liệu per-kind. Chốt socket/ACL, UID/group và khóa cấp ngoài gói. Rà khả năng tái dùng `node_present`; giữ payload cũ đúng hợp đồng. Nếu v3 đã có consumer cố định, dùng capability/version mới cho UART để peer cũ tiếp tục nhận đúng contract đã chốt. | Có manifest, mẫu profile/IPC/JSON hợp lệ và bị từ chối, acceptance đối chiếu `ip -j link` và metadata UART độc lập. Chốt bản ghi nào dùng lại, bản nào chạy mới. Ghi rõ selector còn chờ xác minh trên board. |
| **CP1 · Runtime → IPC native** | Dùng Ethernet provider hiện có. Bổ sung provider quan sát UART và gắn vào composition `production_runtime`/`RuntimeCore`. Nối snapshot bất biến qua `QueryServer` và `GetSnapshot`; chỉnh codec/validator/projection theo trường đã chốt. Fixture veth và PTY hoặc sysfs giả chỉ đi qua dependency test riêng. | Trên Ubuntu VMware, Runtime → IPC đạt với 1 và 2 Ethernet, UART hiện diện/mất, type/path/permission sai, binding đổi, trùng đích, required/optional, stale, stop và restart. Kiểm ACL CURVE/ZAP, peer/pin sai, không xuất mẫu sau mất binding và tương thích wire cũ. Native qua mốc này mới sang cross-build. |
| **CP2 · Web native rồi QEMU ARM64 và bàn giao** | Nối source production vào Manager HTTPS, schema API và PL10. Kiểm native API/Firefox với CA lab, sau đó cross-build hai binary bằng SDK R1, dùng rootfs R1 và QEMU ARM64 user-mode Cortex-A53 trên VMware. Chạy lại luồng với packet/metadata fixture cách ly; Ethernet dùng kernel veth, các ca UART dùng binary/harness test ARM64 riêng. Chạy package chính với profile đủ tài nguyên của môi trường QEMU và kiểm lỗi startup khi selector UART bắt buộc vắng mặt. | Native và QEMU đạt quyền 401/403, TLS xác minh, mất hoặc quá hạn nguồn trả 503, admin up/carrier down, Web đổi đúng ID và nhận lại sau Runtime epoch mới. Có kết quả UART qua test seam, stop sạch, cùng source closure, ELF/loader/thư viện R1, kiểm dependency graph và hash archive. Ghi kết quả QEMU user-mode riêng với việc boot BSP và tín hiệu điện trên Horus. |

Tệp dự kiến sửa gồm `apps/runtime/production_runtime.*` và `production_main.cpp`,
`platform/linux/` và kiểu observation/binding trong `libs/domain/`,
`libs/ipc/` và `schemas/ipc/runtime_read/v1/` khi cần. Phần Web gồm
`apps/manager/web/`, `schemas/api/`, `schemas/manager-web-v1.schema.json`
và `web_ui/web.html`. Phần đóng gói gồm CMake leaf, `CMakePresets.json`
và profile mẫu tại `board_profiles/sbk-edge-horus/`. Test đi cùng thay
đổi ở `tests/unit/platform/`, `tests/unit/ipc/`, `tests/integration/`
và `tests/pl10/`. Giữ API v1/v2, JSONL v1, schema hardware v1, đường
khởi động production không IPC và dữ liệu hiện có. Đợt này không cần
migration. Wire cũ nhận đúng điểm cắt đã chốt ở CP0.

Kiểm hồi quy bằng CTest discovery rồi lọc các nhóm đang có
`build-variant-contract`, `ipc-schema-contract`, `p3-linux-ports-process`,
`pl10-capabilities-unit` và `pl10-https-auth-process`; thêm nhóm test
Horus cho hành vi mới sau duyệt. CP2 gom Debug/Release theo phạm vi;
ASan/UBSan kiểm binding/codec và TSan kiểm publish/revocation/stop khi
boundary tương ứng đổi. Dùng lại kết quả khi source/fixture/toolchain/
flags liên quan khớp. Ghi riêng test Firefox native và HTTPS ARM64.

Bàn giao **một gói staging** chứa hai ELF, `web.html`, mẫu config/profile,
hướng dẫn cấp khóa/CA ngoài gói, lệnh chạy và quay lui staging, phiên bản/
SHA-256 SDK/rootfs/source/binaries, license và log. Kiểm allowlist gói và
graph để loại fixture, mock, key, tài khoản thử, OTA và control capability.
Lưu evidence rồi dọn fixture, tệp chuyển, CA/khóa tạm và staging bỏ dở
sau mỗi checkpoint, giữ cache còn dùng. CP2 kết thúc ở mức sẵn sàng bench.
PL10 chốt sau khi cùng gói qua checklist trên Horus thật với cổng vật lý,
HTTPS/quyền và phục hồi Runtime.

## Kết quả PL10 ARM64 trên Ubuntu VMware

CP0–CP2 đã đạt phạm vi VMware ngày 11/12/2026. Preset
`horus-r1-pl10-release` dùng SDK R1 GCC 12.4.0 và userspace
`horus-r1-headless-05`. Bản staging lần này chạy executable Runtime
production chỉ đọc và Manager Web trên ARM64. Runtime IPC config v2
kích hoạt minor 4, Manager chọn nguồn `production_uart` và API v4.
QEMU 6.2 thiếu `openat2`, nên Runtime dùng phép mở O_PATH theo từng
thành phần trong trường hợp kernel trả ENOSYS. Các thành phần đường dẫn
vẫn được kiểm chống symlink. Thiết bị test UART dương dùng metadata
8250 mà VMware cung cấp. Các ca thay source và quyền dùng fixture riêng.

| Mốc | Bằng chứng đã đạt |
| --- | --- |
| CP0 | SDK, rootfs, manifest, host protoc và QEMU đã pin. So 1.141 tệp nguồn giữa Windows và VM. Giữ wire minor 3, API v1–v3 và hardware schema v1. |
| CP1 | Native GCC 13.3. Runtime → IPC → HTTPS đạt một và hai Ethernet, UART hiện diện/thiếu/sai nguồn, required từ chối, mất binding, sai key/pin, peer cũ, expiry và epoch mới. RuntimeCore 27/27, IPC 41/41. |
| CP2 native | Firefox 130 dùng CA kiểm chứng, hiển thị trạng thái UART, quyền viewer/restricted, đổi carrier trong 0,937 giây và xóa dữ liệu khi Runtime dừng. API v1/v2, variant và descriptor IPC đạt hồi quy. ASan/UBSan và TSan mỗi loại đạt 2/2 nhóm được chọn. |
| CP2 ARM64 | QEMU user-mode Cortex-A53 chạy đúng hai ELF cuối với loader R1. Cả hai profile đạt HTTPS 401/403, TLS, IPC minor 4, node UART, đổi carrier, mất binding, 503 khi stale, stop/restart và epoch mới. Carrier đổi sau 0,597 giây. Fixture UART ARM64 đạt 3/3. |
| Bàn giao | Archive 14.751.522 byte. Đã kiểm ELF AArch64, loader/thư viện R1, allowlist và đồ thị build của hai executable. Windows đối chiếu SHA-256 gói và evidence. Dọn 2.256.216.064 byte đầu ra dùng một lần trên VM. |

Gói chạy bằng UID thường với HTTPS loopback và khóa cấp riêng. PL10 giữ
mở tới khi xác minh trên Horus thật. Ca VM chỉ xác minh node UART và
carrier quan sát qua kernel. Lượt bench cần ghép jack/ID với interface
thật, đối chiếu node UART từng cổng, thử quyền Web và restart Runtime.
Tín hiệu RS485 và giao tiếp Modbus thuộc phép thử PL02.

[Gói ARM64](../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/horus-r1-pl10-arm64-20261211-r1.tar.gz) ·
[Hướng dẫn và config mẫu](../../board_profiles/sbk-edge-horus/README.md) ·
[Biên bản CP0–CP2](../../build/boards/sbk-edge-horus/artifacts/horus-r1-pl10-arm64-20261211-r1/report.md)
