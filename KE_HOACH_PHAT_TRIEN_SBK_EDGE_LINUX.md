# Kế hoạch phát triển sbk-edge-linux

Ngày lập: 22/11/2026  
Phiên bản tài liệu: 0.40
Ngày cập nhật: 26/11/2026
Thư mục dự án: `D:\Project\code_linux_v2`  
Sản phẩm tham chiếu: Aster ESP32 tại `D:\Project\codex_aster_v2`  
Board tham chiếu: TL536, có thể thay bằng board Linux khác  
Trạng thái: Kế hoạch phát triển. Các mốc và chỉ tiêu dưới đây là mục tiêu nghiệm thu, chưa phải kết quả kiểm thử.

sbk-edge-linux là gateway năng lượng và bộ điều khiển EMS tại chỗ, kế thừa hợp đồng dữ liệu, profile thiết bị và thuật toán phù hợp từ Aster ESP32. Sản phẩm phát triển theo hai bước: hoàn thiện nền tảng tương đương Aster với khả năng vận hành trên Linux, sau đó mở rộng quy mô, lịch sử và tối ưu năng lượng.

Điều khiển tại chỗ phải tiếp tục hoạt động khi Internet, Cloud hoặc VPN mất kết nối. Phần cứng được mô tả bằng file cấu hình có schema: số lượng, định danh và ánh xạ RS485, Ethernet cùng các tài nguyên khác không hard-code trong ứng dụng. Mẫu tham chiếu hai Ethernet dùng một WAN và một LAN; các board có số cổng khác được gán vai trò bằng cấu hình vận hành. VPN IPsec và thiết kế OTA hoàn chỉnh là yêu cầu của bản đầu tiên.

Phát triển phần mềm bắt đầu trên Linux host bằng native build, simulator và adapter mock. SDK/BSP của board không là điều kiện tiên quyết để viết core, config, protocol, API/UI hoặc OTA state machine. Cross-build, driver và bootloader thật được xác minh trong luồng tích hợp board trước khi công bố hỗ trợ phần cứng hoặc phát hành image.

## 1 Mục tiêu và phạm vi

### 1.1 Yêu cầu đã xác định

| Hạng mục | Yêu cầu |
| --- | --- |
| Nền tảng | Ứng dụng đa board; đọc file cấu hình phần cứng có version/schema, tạo tài nguyên theo danh sách |
| Ethernet | Số cổng lấy từ config; gán WAN/LAN/disabled theo ID cổng; mẫu hai cổng dùng một WAN và một LAN |
| Serial | Số RS485 lấy từ config, hỗ trợ profile một, hai, ba hoặc nhiều bus trong ngân sách tài nguyên; từng bus độc lập |
| Kết nối khác | Wi-Fi, Bluetooth, 4G và RTC; capability phụ thuộc board/module |
| VPN | IPsec cho kết nối công trình với mạng trung tâm |
| Nghiệp vụ | Giám sát thiết bị, chuẩn hóa dữ liệu, điều khiển Solar/BESS, Web và kết nối nền tảng |
| Vận hành | Hoạt động offline, lưu dữ liệu có quota, chẩn đoán, sao lưu và phục hồi |
| Phát hành | OTA có chữ ký, kiểm tra đúng board/ABI/layout/schema, tải có thể phục hồi theo contract, A/B, boot trial và rollback |

### 1.2 Thứ tự phát triển

| Mức | Phạm vi | Kết quả |
| --- | --- | --- |
| P0 | Hardware config đa board, số cổng động, WAN/LAN, IPsec, profile thiết bị ưu tiên, điều khiển, Web, MQTT, lịch sử, bảo mật và OTA/recovery | Bản đầu tiên có thể thử nghiệm công trình |
| P1 | Nhiều vùng điều khiển, tăng tải TCP, lịch sử và cảnh báo nâng cao, commissioning, quản lý vận hành | Khai thác tài nguyên Linux ở công trình lớn hơn |
| P2 | Dự báo tải/PV, tối ưu BESS theo biểu giá, phát hiện bất thường, phối hợp nhiều gateway | EMS nâng cao trên nền dữ liệu đã được nghiệm thu |

P0 không mặc nhiên bao gồm nghiệm thu toàn bộ model/firmware của 37 profile tham chiếu. Danh sách thiết bị phải thử thật được chốt ở G0; trạng thái phần mềm và trạng thái HIL được quản lý riêng.

## 2 Nền tảng tham chiếu và phần cần khảo sát

### 2.1 Aster ESP32

- Source tham chiếu hiện ghi product version `2.4.0`, build `5.487`; project session có cả thay đổi working tree chưa commit.
- Registry thực tế có 37 profile. Một số tài liệu cũ ghi 36, vì vậy danh sách triển khai lấy từ registry cùng snapshot nguồn đã chốt.
- Kiến trúc hiện tại đã tách transport, canonical point, tổng hợp site, điều khiển và northbound.
- Giới hạn 60 thiết bị tồn tại trong cấu hình, site data, trạng thái năng lượng và điều khiển. Việc mở rộng phải audit toàn bộ capacity, kiểu đếm, serialization và ngân sách bộ nhớ.
- Modem, northbound và một số đường lưu trữ vẫn có mục HIL còn mở. Không chuyển trạng thái này thành đạt chỉ vì port thành công sang Linux.

Trước khi kế thừa code, ghi nhận commit, patch được chọn, danh sách file và hash. Dự án Linux build độc lập, không phụ thuộc đường dẫn tuyệt đối hoặc binary trong thư mục ESP32.

### 2.2 TL536

Theo đặc tả EVM, dòng sản phẩm có Cortex-A55 bốn nhân, tùy chọn RAM 1/2/4 GB và eMMC 8/16/32 GB. Tài liệu nêu Buildroot 2022.05, Linux hoặc Linux-RT 5.10.198, Ethernet, RS485, Wi-Fi/Bluetooth, tùy chọn modem, RTC và watchdog. Đây là dải cấu hình sản phẩm; luồng tích hợp board ghi nhận đúng linh kiện và image trước thử nghiệm phần cứng.

CPU hỗ trợ 64 bit chưa xác định ABI của rootfs. Trước cross-build/deploy cần kiểm tra kiến trúc ELF, libc, compiler, sysroot và khả năng hỗ trợ C++20 của target. Native build trên Linux host có thể bắt đầu trước bước này; dependency và tính năng ngôn ngữ được ghi lại để kiểm tra portability khi tích hợp.

Các hạng mục tích hợp board phải kiểm tra trước HIL/phát hành, không phải toàn bộ điều kiện để bắt đầu phát triển phần mềm:

| Nhóm | Nội dung khảo sát | Đầu ra |
| --- | --- | --- |
| BSP | Source kernel, device tree, bootloader, cấu hình Buildroot, quyền phân phối và cách build | Manifest BSP và quy trình tạo image |
| CPU/RAM | ABI, RAM thực, thermal throttling, scheduler, độ trễ khi có tải | Baseline tài nguyên |
| RS485 | Danh sách cổng, device node, pinmux, DE/RE, isolation, termination, baudrate/parity | Ma trận bus theo hardware config và log giao tiếp |
| Ethernet | Nhận diện đúng cổng vật lý, MAC ổn định, PHY/link, DHCP/static | Ánh xạ WAN/LAN bền vững |
| Wi-Fi/BT | Chip, firmware, driver, chế độ AP/STA và BlueZ | Danh sách capability được hỗ trợ |
| Modem | Model, USB IDs, driver và giao thức QMI/MBIM/ECM/PPP phù hợp | Backend 4G được chọn |
| RTC/Watchdog | Battery, time validity, driver, reset reason, watchdog thật | Kịch bản mất nguồn và treo |
| Storage/Boot | eMMC, layout, recovery, boot counter, khả năng A/B | Phương án cập nhật và rollback |
| IPsec | Kernel XFRM/ESP, crypto, iproute2, strongSwan, Netfilter | VPN PoC trên image thật |
| Bảo trì | Khả năng cập nhật kernel, thư viện và bản vá của BSP | Chính sách phiên bản production |

Không lấy image demo làm mặc định production trước khi đánh giá khả năng build lại, cập nhật và phục hồi.

### 2.3 Ranh giới phát triển phần mềm và tích hợp board

| Công việc | Cần SDK/BSP của board ngay không | Nền phát triển và kiểm chứng ban đầu |
| --- | --- | --- |
| Domain model, config/schema, HardwareRegistry và control core | Không | Linux host, unit/golden/scenario, hardware profile fixture |
| Modbus TCP/IEC104/MQTT, API/UI, history và database | Không | Simulator, peer/master thử và filesystem trên host |
| Worker RS485 và resolver/adapter contract | Không để viết phần mềm | Mock transport hoặc pseudo-terminal; timing DE/RE và driver cần HIL sau |
| WAN/LAN/IPsec policy | Không cần BSP target | Môi trường Linux thử cách ly; kernel/module/driver target kiểm tra sau |
| OTA job, manifest/signature, downloader, maintenance và rollback logic | Không | FakeUpdateBackend với slot giả lập; VM khi cần kiểm boot/update end-to-end |
| Tạo binary target bằng cross-compile | Cần compiler/sysroot tương thích target, có thể từ SDK | Luồng tích hợp board; native build trên board là lựa chọn nếu phù hợp môi trường |
| Driver/device tree, pinmux, kernel hoặc bootloader | Cần BSP khi phải sửa/build những phần này | Board package; nếu image có sẵn đã đáp ứng thì ứng dụng không bắt buộc sửa BSP |
| System OTA trên eMMC, boot trial/fallback và power-cut thật | Cần tích hợp image/layout/bootloader của board | Test update platform trên board trước phát hành |

Core và service phụ thuộc interface như SerialTransport, InterfaceResolver, ClockSource, NetworkBackend và UpdateBackend. Mock và Linux/board adapter cùng tuân thủ contract; không đưa dependency ESP-IDF hoặc SDK hãng vào domain/control/protocol core.

Có hai luồng công việc: luồng phần mềm S bắt đầu ngay trên Linux host; luồng board B bắt đầu khi có board/image mục tiêu. B1 xác minh ABI/toolchain và port adapter trước deploy; B2 kiểm IO/network/IPsec trong thời gian tích hợp; B3 nghiệm thu OTA/boot/recovery và tải thật trước release. Công việc host không chờ hoàn tất PL01/PL02/RL01 của mọi board. Kết quả mock/VM được ghi riêng, không thay HIL hoặc khả năng recovery trên eMMC thật.

### 2.4 Môi trường mô phỏng QEMU

QEMU là nền kiểm thử tích hợp của luồng S, bổ sung cho native build và unit test. Chọn `qemu-system-aarch64` với machine `virt` làm board ảo ARM64. `virt` là nền generic, có virtio/PCI, UART, RTC và các thiết bị ảo; không đại diện cho SoC/carrier TL536 [R15].

Guest cần kernel/rootfs có driver dành cho QEMU `virt`; dùng image Linux thử nghiệm hoặc tự build image generic. Binary ứng dụng được build bằng toolchain ARM64 generic tương thích guest, hoặc build trong guest. Không cần SDK/BSP Tronlong ở bước này. Không giả định full image/kernel/device tree TL536 có thể boot trên `virt`; CPU cùng kiến trúc không làm hai board tương thích [R16].

#### 2.4.1 Cấu hình board ảo tham chiếu

| Hạng mục | Cấu hình thử ban đầu |
| --- | --- |
| CPU và RAM | ARM64 CPU model được phiên bản QEMU đã khóa hỗ trợ, 2–4 vCPU, RAM 1–2 GB; đây là cấu hình lab, không là benchmark TL536 |
| Hệ điều hành | Linux ARM64 có các thư viện/runtime ứng dụng, virtio-net/block và module XFRM/IPsec cần thử |
| Ethernet | Hai virtio NIC tương ứng WAN và LAN; profile mở rộng kiểm tra thêm cổng |
| RS485 logic | Một, hai, ba hoặc nhiều PTY bus độc lập trong guest, nối simulator RTU/IEC 62056 qua test harness |
| Storage | Disk image riêng mỗi run; profile OTA có slot A/B, persistent data và boot-state phù hợp backend |
| Hardware profile | Profile riêng như `qemu-arm64-lab`, dùng ID port và selector của board ảo; không dùng nguyên mapping physical của TL536 |
| Peer thử | Simulator meter/inverter/PCS, MQTT broker, Modbus/IEC104 master và IPsec peer trong lab cách ly |
| Tái lập | Ghi phiên bản QEMU, versioned machine khi dùng, CPU model, image/build hash, profile/config và scenario/seed |

QEMU `virt` có số UART PL011 hữu hạn; không tạo N RS485 chỉ bằng cách lặp tùy ý `-serial`. Ma trận N bus sử dụng PTY/test transport hoặc adapter serial ảo có contract riêng. Chạy được frame RTU trên PTY xác minh protocol/scheduler, không xác minh DE/RE, isolation, turnaround hoặc timing điện. Test direction backend phải được khai báo simulated; production adapter không được âm thầm bỏ kiểm tra RS485 ioctl khi driver báo không hỗ trợ.

#### 2.4.2 Topology mạng thử

Tạo hai segment cách ly: WAN nối IPsec peer/update server/Cloud fixture; LAN nối simulator thiết bị và SCADA fixture. Có thể nối các guest qua network backend socket hoặc dùng TAP/bridge trong môi trường lab Linux; QEMU hỗ trợ nhiều NIC và các backend mạng này [R17].

User-mode networking dùng cho truy cập Web hoặc smoke test đơn giản khi phù hợp. Các bài WAN/LAN routing, NAT/ESP/NAT-T, ACL và không rò plaintext cần topology cho phép quan sát packet hai phía; ưu tiên mạng ảo Ethernet được điều khiển thay vì suy kết quả từ port forwarding. Không tự bridge LAN lab vào mạng công trình hoặc đổi firewall/default route của máy người dùng.

Giả lập Wi-Fi/4G ở cấp link/route, độ trễ, mất packet, NAT và trạng thái backend. Driver radio, SIM/modem, RF loss thật và RTC/watchdog của board được thử ở luồng B. Với IPsec, chạy strongSwan/kernel dataplane thật trong guest nếu image có đủ module; tính năng này không chỉ là stub trạng thái connected.

#### 2.4.3 Hai mức kiểm thử OTA

| Mức | Phương pháp | Bằng chứng thu được |
| --- | --- | --- |
| OTA logic | FakeUpdateBackend trên host hoặc trong guest, slot thử bằng file/thư mục | Job, chữ ký, compatibility, lỗi truyền gói và tải lại từ đầu, maintenance, migration và state machine |
| OTA boot end-to-end trong QEMU | Bootloader cho board ảo, disk có slot group, boot state lưu bền và health service | Cài inactive slot, thực sự boot A/B, confirm, boot-attempt failure và trở về last-good qua reboot |

Đánh giá U-Boot trên QEMU ARM `virt` hoặc backend bootloader phù hợp lab. U-Boot có hỗ trợ QEMU ARM và cơ chế boot-count/fallback khi được cấu hình; integration phải kiểm boot state vẫn còn sau khi tắt/mở lại VM [R18][R19].

Không cố định kernel/rootfs boot argument vào slot A trong bài thử A/B rồi coi thay metadata là đã chuyển slot. Direct kernel boot phù hợp smoke test ứng dụng; bài OTA boot cần đường boot thực sự dùng trạng thái A/B. Test helper `qemu-test` của RAUC có chế độ dùng dummy slots và GRUB mock, giới hạn một boot cycle; không lấy kết quả đó thay cho bài reboot/rollback end-to-end [R20].

Fault injection gồm process crash, link down, disk full/IO fault, image/manifest hỏng và trial không confirm. Dừng/reset VM kiểm chứng recovery phần mềm trong mô hình disk/cache đã chọn; không chứng minh độ bền eMMC hoặc mất nguồn vật lý của board.

#### 2.4.4 Thứ tự dựng lab và tiêu chí đạt

1. Boot Linux ARM64 `virt`, lưu image/version manifest và chạy ứng dụng ARM64 tối thiểu.
2. Nạp hardware config của lab; xác minh profile 1/2/3 serial và 1/2/4 Ethernet bằng cùng application artifact khi ABI không đổi.
3. Nối simulator thiết bị; kiểm luồng point → site → Web/MQTT/Modbus/IEC104 và control feedback.
4. Nối peer IPsec, chạy WAN/LAN/ACL/NAT/failover và capture chống rò plaintext.
5. Hoàn thiện OTA logic rồi dựng image/bootloader A/B của lab; ghi evidence từng run.
6. Đưa script build/run/scenario và report vào CI phù hợp thời lượng; test nhanh native vẫn chạy riêng.

Gate của lab là boot lặp lại được, capabilities đúng config, protocol/master fixture đạt, control arbitration hoạt động và OTA end-to-end có bằng chứng reboot/rollback. Giữ kết quả QEMU riêng với HIL; CPU latency, crypto throughput, bus timing, thermal, GPIO và flash reliability trên board chỉ công bố sau đo target. Môi trường QEMU và image lab là đầu ra cần tạo, chưa được cài/chạy chỉ vì có tài liệu này.

### 2.5 Quy trình phát triển QEMU đến deploy board thật

Phát triển trên host/QEMU, sau đó build/deploy và nghiệm thu trên board là quy trình chính của dự án. Source, domain model, schema, profile thiết bị và test scenario dùng chung. Build target, hardware/update-platform config, driver/backend và system image được quản lý theo môi trường.

#### 2.5.1 Phần dùng chung và phần theo target

| Thành phần | Host và QEMU | Board thật |
| --- | --- | --- |
| Source core/control, protocol, API/UI, schema và scenario | Chung codebase, dependency lock và commit | Cùng codebase; lỗi nghiệp vụ được sửa và regression trên các môi trường |
| Application binary | Host native hoặc binary ARM64 hợp guest | Build với target ABI/sysroot phù hợp; chỉ tái dùng binary khi đã kiểm đầy đủ tính tương thích |
| Hardware config | Port ID ánh xạ PTY, virtio NIC và tài nguyên lab | Port ID ánh xạ UART/Ethernet/RTC/watchdog/IO đã xác minh trên board |
| Platform adapter | Mock hoặc Linux adapter phù hợp lab | Adapter thật đã hỗ trợ; bổ sung adapter/driver khi cần |
| Kernel/rootfs/bootloader | Dành cho board QEMU `virt` | Dành cho SoC/carrier và image đang triển khai |
| OTA bundle | Compatible/layout/boot backend của lab | Compatible/layout/boot backend của board, ký và kiểm chứng riêng |
| Credential/identity | Identity và key test riêng | Identity/credential được provision riêng; không copy secret từ lab |

ABI check gồm kiến trúc/bitness, instruction baseline, libc, dynamic loader, libstdc++/runtime dependency và API kernel cần dùng. Cùng ARM64 chưa đủ để kết luận binary tương thích. Native build x86_64 không phải artifact để chạy trên ARM64. Mặc định build lại ứng dụng cho board từ cùng commit; việc dùng chung binary chỉ là tối ưu sau xác minh.

#### 2.5.2 Các bước và điều kiện chuyển bước

| Bước | Thực hiện | Điều kiện đạt và bằng chứng |
| --- | --- | --- |
| W1 Dựng nền phần mềm | CMake/native CI, domain/config schema, interface/mock và regression Aster | Unit/golden/config/fault test đạt; core không phụ thuộc SDK hãng |
| W2 Chạy ứng dụng trong QEMU | Boot guest ARM64, deploy app, dùng hardware profile lab và simulator | Runtime/Manager/Connector khởi động; luồng đọc → snapshot → API/UI/northbound hoạt động |
| W3 Test tích hợp và lỗi trên QEMU | Các profile N cổng, control scenario, WAN/LAN/IPsec, reconnect, history và OTA logic | Report có source/image/config hash, test case và kết quả; test mock và boot end-to-end được phân biệt |
| W4 Chuẩn bị target build | Ghi nhận Linux/ABI/dependency, inventory và cách quản lý service của board; tạo target preset và hardware profile | Build được artifact target, validate config và dependency trước start; SDK/sysroot tương thích dùng tại bước này nếu cross-build |
| W5 Deploy bản tối thiểu lên board bench | Chạy trên Linux đã hoạt động của board, cài app/config/service bằng đường dev phù hợp như SSH/SCP | Version/build/profile đúng, service start/stop/restart và diagnostic hoạt động; control/output ở chế độ chưa cho phép phát lệnh |
| W6 HIL trên board | Kiểm từng IO/bus/network/time/watchdog, sau đó cùng simulator/master và thiết bị thật | Read/quality/sign/unit đúng; kiểm control trên bench, timing/load/failover và fault recovery; bằng chứng theo model/firmware |
| W7 Tích hợp system OTA của board | Hoàn thiện layout/boot state/recovery, tạo bundle đúng board rồi thử install/boot/confirm/rollback | OTA fault matrix trên target đạt, data/profile/credential giữ đúng; có đường recovery đã chạy thực |
| W8 Pilot và release | Shadow công trình, control giới hạn, soak và phát hành theo nhóm | Gate pilot đạt; artifact ký, manifest, evidence và hướng dẫn vận hành/recovery đầy đủ |

W1–W3 chạy lặp trong suốt phát triển. W4/W5 bắt đầu sớm khi có bản tối thiểu và board sẵn sàng; không chờ hoàn thiện mọi chức năng trên QEMU mới thử target. Từng chức năng mới qua software test rồi HIL tương ứng trước enable trong release.

Deploy ứng dụng development và cập nhật system image là hai bước khác nhau. Có thể thử application trên Linux đang chạy của board mà chưa sửa BSP nếu driver/API/dependency đã đáp ứng. Cài bundle OTA hệ thống chỉ thực hiện sau khi update platform, bootloader, layout và recovery của board đã sẵn sàng; không ghi image QEMU lên eMMC board.

#### 2.5.3 Trình tự HIL và vòng sửa lỗi

HIL bắt đầu bằng inventory/startup và chế độ giám sát. Kiểm từng RS485, Ethernet WAN/LAN, RTC, watchdog, modem/Wi-Fi và IO có mặt; xác minh baud/parity/DE/RE, quality và dấu/đơn vị trước thử điều khiển. Sau đó mới chạy các case đồng thời, network failover/IPsec, SCADA command, control fail-safe và OTA.

Chạy lại cùng scenario/contract đã dùng ở QEMU trên board khi khả thi; thời gian đáp ứng và ngưỡng hiệu năng dùng tiêu chí target, không so trực tiếp với tốc độ CPU emulation. Chọn thêm case dành cho driver, GPIO, eMMC/nguồn và nhiệt độ mà simulator không kiểm chứng được.

Lỗi logic/schema/protocol được bổ sung regression rồi sửa core hoặc adapter sở hữu; lỗi driver/resolver/ABI được sửa trong lớp tương ứng. Tuning timing là policy có version theo board/thiết bị khi cần. Không giải quyết khác biệt số cổng bằng nhánh hard-code model trong business logic. Sau sửa chạy lại test bị ảnh hưởng trên host/QEMU và HIL target; không coi bản sửa trên board là nhánh firmware độc lập.

#### 2.5.4 Artifact và trạng thái nghiệm thu

Mỗi build ghi commit, dependency/toolchain/sysroot manifest, target/ABI, app hash, schema/profile version và test results. Mỗi lần deploy thêm board identity, hardware config hash, image/kernel version và update platform/layout. Tách trạng thái host-pass, QEMU-pass, board-software-pass, HIL-pass và pilot-accepted.

Mốc đầu tiên của quy trình là ứng dụng tối thiểu chạy trong QEMU ARM64 với hardware profile lab, đọc simulator và xuất được dữ liệu qua API. Mốc chuyển board là cùng commit được build/deploy đúng ABI, nạp hardware profile thật và đọc được một thiết bị bench qua cổng thật. OTA A/B, control và tải toàn hệ thống tiếp tục có gate riêng; hai mốc đầu không được dùng thay cho nghiệm thu release.

## 3 Kiến trúc ứng dụng

### 3.1 Dịch vụ và quyền sở hữu

| Thành phần | Trách nhiệm | Quyền sở hữu |
| --- | --- | --- |
| `sbk-edge-runtime` | Polling, decode, snapshot, tổng hợp site, thuật toán và thực thi điều khiển | Transport thiết bị, bus, kết nối southbound và runtime control state |
| `sbk-edge-manager` | Web API, tài khoản, cấu hình, lịch sử, backup/restore và chẩn đoán | Cấu hình persistent và database lịch sử |
| `sbk-edge-connector` | MQTT, IEC104, Modbus TCP server, telemetry và lệnh từ xa | Phiên northbound, adapter contract và outbox |
| `sbk-edge-net-agent` | Áp dụng cấu hình WAN/LAN, uplink, route, firewall và điều phối VPN | Policy mạng cấp sản phẩm; quyền hệ thống giới hạn |
| strongSwan `charon` | Thương lượng IKE và quản lý IPsec SA | Phiên IPsec và trạng thái mật mã trong kernel |
| `sbk-edge-update-agent` và backend updater | Download/staging, kiểm tra tương thích, điều phối maintenance, install và boot confirmation | Một OTA job đang cài, trạng thái cập nhật và backend RAUC hoặc adapter được nghiệm thu |
| Init/supervisor | Lifecycle tiến trình và watchdog | Startup/shutdown, readiness và giám sát tiến độ thực |

Ba dịch vụ đầu là ứng dụng nghiệp vụ. Net-agent, update-agent và strongSwan chạy riêng với quyền cần thiết; Web và runtime không có quyền ghi image hoặc tùy ý thay mạng. Platform bootstrap parse, validate và resolve hardware config, rồi cấp view HardwareRegistry immutable cho từng dịch vụ với cùng profile hash/generation. IPC phát hiện generation không khớp; không có danh sách cổng riêng trong từng service.

```mermaid
flowchart TB
    FIELD[Meter Inverter PCS Sensor]
    RT[sbk-edge-runtime]
    MG[sbk-edge-manager]
    CN[sbk-edge-connector]
    UI[Web UI]
    NA[sbk-edge-net-agent]
    VPN[strongSwan IPsec]
    LAN[Ethernet LAN]
    UP[Ethernet WAN Wi-Fi STA 4G]
    HQ[Cloud SCADA VPN trung tâm]

    FIELD <-->|RS485 hoặc LAN| RT
    MG -->|Cấu hình revision| RT
    RT -->|Snapshot sự kiện| MG
    RT -->|Snapshot trạng thái| CN
    CN -->|Yêu cầu có hạn dùng| RT
    UI <--> MG
    MG -->|Yêu cầu cấu hình mạng| NA
    NA --> LAN
    NA --> UP
    NA -->|VICI local| VPN
    VPN --> UP
    UP <--> HQ
    CN <--> HQ
```

### 3.2 Công nghệ

Lựa chọn công nghệ lõi được chốt ở mục 19. Tóm tắt: C++20/CMake/Ninja, Boost.Asio, Drogon, Vue 3/TypeScript/Vite, cấu hình bằng file JSON có schema/version, ZeroMQ/cppzmq mang Protobuf qua transport IPC trên Unix domain socket và SQLite WAL cho history/event/audit/outbox.

Protocol dùng libmodbus, lib60870-C và libmosquitto. Mạng dùng backend NetworkManager/ModemManager, nftables và strongSwan; OTA dùng RAUC, libcurl và OpenSSL. Hardware và lifecycle vẫn đi qua adapter để thay backend theo board mà giữ core.

Native build, simulator và QEMU ARM64 là nền phát triển đầu tiên. Buildroot là công cụ tạo image nhúng/lab do dự án quản lý, systemd là supervisor mặc định của image đó; board dùng Linux/init khác được tích hợp qua contract đã xác minh. Không bắt buộc hoàn tất image hoặc SDK target để bắt đầu viết phần mềm.

### 3.3 Các bất biến

1. Mỗi RS485 bus có đúng một owner. Web, Cloud, scan và control không mở transport riêng để truy cập cùng bus.
2. Manager là nguồn cấu hình persistent duy nhất. Runtime dùng bản cấu hình immutable đã validate.
3. Tách revision đã lưu và revision đã áp dụng. UI phải hiển thị pending/failed nếu apply chưa hoàn thành.
4. Cấu hình được validate trước transaction; chỉ publish sau commit. Thay topology đang điều khiển phải có quy trình chuyển trạng thái an toàn.
5. Snapshot có boot ID, sequence, thời gian lấy mẫu, quality và age. Consumer phát hiện được mẫu cũ hoặc thiếu sequence.
6. Lệnh có command ID, nguồn, thời hạn, config revision và identity generation của thiết bị. Không replay lệnh hết hạn sau reconnect hoặc reboot.
7. Hàng đợi bounded. Consumer chậm không chặn vòng điều khiển; telemetry có chính sách gộp/bỏ mẫu và counter rõ ràng.
8. Runtime giữ cấu hình hợp lệ gần nhất khi Manager/Connector dừng. Sau reboot chỉ cho phép điều khiển khi đã kiểm lại cấu hình, topology, input và feedback cần thiết.
9. Lỗi VPN/Cloud/Web không làm mất quyền truy cập thiết bị tại chỗ của Runtime.
10. Số bus, cổng mạng và capability lấy từ hardware config đã xác minh. Không dùng array kích thước hai, switch theo model board hoặc danh sách cổng lặp lại ở UI/Cloud.
11. Hardware config không chứa lệnh shell hay tên thư viện tùy ý. Adapter chỉ được chọn từ registry đã đóng gói và được cho phép trong image.
12. Chỉ update-agent/backend updater được ghi slot cập nhật. Luồng Web, MQTT và Cloud tạo cùng một loại OTA job, không có đường ghi image riêng.

### 3.4 File cấu hình phần cứng đa board

#### 3.4.1 Các lớp cấu hình

| Lớp | Nội dung | Owner và vòng đời |
| --- | --- | --- |
| BSP và device tree | Driver, pinmux, clock, PHY, UART/GPIO và tài nguyên kernel | Board package; thay qua image tương thích |
| `hardware.json` | Model/revision, danh sách tài nguyên, ID logic, selector/device path, adapter và giới hạn capability | Provision theo board; đọc lúc boot; thay đổi topology qua maintenance và restart |
| Device profile package | Register/point mapping của thiết bị ngoài board, model/firmware hỗ trợ và capability | Package version hóa; profile dữ liệu P1, tách khỏi hardware config và logic ghi đã nghiệm thu |
| Cấu hình công trình bằng file JSON | Vai trò WAN/LAN, IP/DHCP, bus baudrate/parity, device binding, APN, VPN và control policy | ConfigService/Manager là writer duy nhất, có revision và commit file nguyên tử |
| Update platform config | Backend bootloader, slot mapping, layout ID và trust store OTA | Đóng gói theo board, có kiểm soát phiên bản; chỉ updater được dùng |

Chọn JSON UTF-8 cho hardware config P0 và định nghĩa JSON Schema version 1. Đường dẫn mặc định dự kiến là `/etc/sbk-edge/hardware.json`; entrypoint có thể chọn một file qua tham số `--hardware-config`. Mỗi lần boot chỉ có một file active, không merge ngầm nhiều bản. Đường dẫn này là thiết kế triển khai, chưa phải file runtime đã tạo.

Ứng dụng suy ra số cổng bằng số phần tử trong danh sách. Không lưu thêm `rs485_count` hoặc `ethernet_count` để tránh hai nguồn dữ liệu. ID như `rs485_1`, `eth_1` ổn định và không phụ thuộc thứ tự phần tử, số tty hoặc interface index.

Đổi số cổng hoặc ánh xạ trong phạm vi adapter/ABI đã hỗ trợ không yêu cầu build lại ứng dụng. Đổi CPU ABI, driver, device tree, bootloader hoặc adapter chưa có vẫn cần board package/image phù hợp; file ứng dụng không tạo được phần cứng hoặc driver còn thiếu.

#### 3.4.2 Ví dụ hardware config

Ví dụ dưới khai báo ba RS485 và hai Ethernet để minh họa cùng ứng dụng có thể chạy với số bus khác mẫu TL536. Các alias `/dev/sbk-edge/...` và `of_path` chỉ là giá trị minh họa, phải thay bằng ánh xạ đã xác minh trên board; BSP hoặc resolver tạo alias nếu image chưa có.

```json
{
  "schema_version": 1,
  "profile_id": "example-arm64-3rs485-2eth",
  "profile_revision": 1,
  "board": {
    "model": "example-industrial-gateway",
    "revision": "1.0",
    "update_platform_id": "example-arm64-emmc-ab-v1"
  },
  "rs485_ports": [
    {
      "id": "rs485_1",
      "device": "/dev/sbk-edge/rs485-1",
      "adapter": "linux_termios",
      "required": true,
      "direction": {"backend": "kernel_rs485", "rts_active_high": true}
    },
    {
      "id": "rs485_2",
      "device": "/dev/sbk-edge/rs485-2",
      "adapter": "linux_termios",
      "required": true,
      "direction": {"backend": "kernel_rs485", "rts_active_high": true}
    },
    {
      "id": "rs485_3",
      "device": "/dev/sbk-edge/rs485-3",
      "adapter": "linux_termios",
      "required": true,
      "direction": {"backend": "kernel_rs485", "rts_active_high": false}
    }
  ],
  "ethernet_ports": [
    {"id": "eth_1", "match": {"of_path": "/soc/example-gmac0"}, "required": true},
    {"id": "eth_2", "match": {"of_path": "/soc/example-gmac1"}, "required": true}
  ],
  "wifi": {"present": true, "adapter": "linux_wifi", "allowed_modes": ["sta", "ap"]},
  "bluetooth": {"present": true, "adapter": "bluez"},
  "cellular": {"present": true, "adapter": "modem_manager", "required": false},
  "rtc": {"present": true, "device": "/dev/rtc0"},
  "watchdog": {"present": true, "device": "/dev/watchdog0"},
  "digital_inputs": [],
  "digital_outputs": [],
  "analog_inputs": [],
  "can_ports": [],
  "resource_limits": {
    "max_configured_devices": 300,
    "max_tcp_connections": 64,
    "max_pending_control_requests": 256
  }
}
```

Tên adapter và các giới hạn trong ví dụ là contract dự kiến, không khẳng định BSP đã có các thành phần đó hoặc board đã đạt tải 300 thiết bị. Backend modem có thể thay bằng backend khác đã đăng ký. Capability thực tế là giao của hardware config, adapter/driver đã kiểm tra và ngân sách vận hành; không suy ra khả năng AP+STA đồng thời chỉ từ việc cho phép hai mode.

Schema P0 dự trù collection DI/DO/AI/CAN có thể rỗng như ví dụ. Mỗi phần tử cần ID, selector/adapter, direction/range/polarity và required/optional phù hợp loại cổng; adapter và driver được triển khai theo phần cứng công trình. Output bổ sung trạng thái khởi tạo/an toàn, timeout và ownership. Khai báo CAN không tự có driver protocol BMS/CANopen; từng protocol cần profile và HIL riêng. Các phần mở rộng này lấy từ đối chiếu sản phẩm ở mục 17.

Vai trò WAN/LAN thuộc cấu hình công trình. Biểu diễn JSON của phần cấu hình do Manager sở hữu có thể như sau; file cấu hình là nguồn persistent chính của ConfigService, không giữ thêm một bản cấu hình authoritative trong SQLite:

```json
{
  "network_bindings": [
    {"port_id": "eth_1", "role": "wan", "ipv4": {"method": "dhcp"}},
    {
      "port_id": "eth_2",
      "role": "lan",
      "ipv4": {"method": "static", "address": "192.168.50.1/24"},
      "dhcp_server_enabled": false
    }
  ],
  "serial_bindings": [
    {"port_id": "rs485_1", "baudrate": 9600, "data_bits": 8, "parity": "N", "stop_bits": 1},
    {"port_id": "rs485_2", "baudrate": 19200, "data_bits": 8, "parity": "E", "stop_bits": 1},
    {"port_id": "rs485_3", "baudrate": 9600, "data_bits": 8, "parity": "N", "stop_bits": 2}
  ]
}
```

#### 3.4.3 Khởi tạo và kiểm tra

Luồng startup: đọc file có giới hạn byte → kiểm schema/version → kiểm semantic → đối chiếu board identity được provision → resolve tài nguyên thật → kiểm xung đột → tạo HardwareRegistry → tạo worker/service theo danh sách → publish capabilities và trạng thái.

- Từ chối ID trùng, nhiều ID cùng mở một UART, selector Ethernet mơ hồ, adapter không hỗ trợ, role tham chiếu cổng không tồn tại và giới hạn vượt ngân sách hỗ trợ.
- Kiểm tra các giá trị direction, GPIO, tốc độ, parity và capability tại adapter trước khi mở bus. Không tự chọn UART khác khi mapping sai.
- Tài nguyên `required` thiếu hoặc resolve sai chặn dịch vụ phụ thuộc và điều khiển không đủ điều kiện; đưa hệ thống về chế độ chẩn đoán local khi khả thi. Không thay bằng topology mặc định rồi tiếp tục điều khiển.
- Tài nguyên optional mất được báo unavailable; tính năng liên quan tắt theo policy. Phân biệt Wi-Fi không có với Wi-Fi đang disable hoặc đang lỗi.
- Config công trình tham chiếu port ID không tồn tại phải bị reject. Nếu lỗi xuất hiện sau cập nhật profile, chặn apply/control liên quan và giữ đường recovery.
- Runtime tạo một owner/queue/context cho mỗi RS485 đã enable. UI sinh danh sách cổng và trạng thái từ API capabilities, không có tab hoặc enum chỉ dành cho cổng 1/2.
- Bộ nhớ và worker cấp theo inventory trong trần đã validate; không cấp phát không giới hạn theo file đầu vào.

#### 3.4.4 Quản lý thay đổi hardware config

Hardware config được provision bởi factory/installer có quyền và khóa quyền ghi trong vận hành thông thường. Model/compatibility tự khai báo trong file không đủ để cho phép OTA: cần đối chiếu với board identity và update-platform record đã provision riêng, được bảo vệ khỏi API thông thường.

P0 thay hardware topology qua maintenance: validate file candidate, kiểm tra toàn bộ binding, đưa điều khiển về trạng thái được xác nhận an toàn, lưu bản cũ, chuyển active config nguyên tử rồi restart. Ghi profile revision/hash vào diagnostic và OTA evidence. Không hot-reload UART/Ethernet đang dùng cho control.

OTA hệ thống bảo toàn cấu hình riêng của board; không ghi đè bằng file hardware mặc định của model khác. Nếu release cần schema/profile mới, staging phải giữ được cặp software/profile hợp lệ cho cả boot mới và rollback; chi tiết tại mục 13.

#### 3.4.5 Ma trận profile tối thiểu

| Profile thử | RS485 | Ethernet | Cấu hình vai trò và điều kiện đạt |
| --- | --- | --- | --- |
| Compact | 1 | 1 | Ethernet LAN, WAN qua Wi-Fi/4G nếu có; thiếu WAN thì báo local-only rõ ràng |
| Reference | 2 | 2 | Một Ethernet WAN, một Ethernet LAN, giữ yêu cầu mẫu ban đầu |
| Extended | 3 | 4 | Một WAN, các cổng còn lại gán LAN hoặc disabled theo config; không tự bridge |

Chạy cả ba profile trên cùng application artifact khi cùng ABI và tập adapter, không sửa source hoặc rebuild vì số cổng. Fixture xác minh topology không thay cho HIL driver/IO; báo cáo chỉ ghi HIL cho board/cổng đã thực sự chạy. Nhiều cổng LAN độc lập phải có subnet/policy riêng; bridge/VLAN chỉ có khi khai báo rõ và backend hỗ trợ. P0 vẫn một uplink Ethernet chính; multi-WAN Ethernet là scope riêng.

## 4 Thiết kế WAN LAN và uplink

### 4.1 Vai trò các interface

| Interface logic | Vai trò | Cấu hình ban đầu |
| --- | --- | --- |
| `wan` | Vai trò gán cho Ethernet `port_id` được chọn | DHCP client hoặc static; có thể cấp default route |
| `lan` | Vai trò gán cho một hoặc nhiều Ethernet `port_id` | IP static theo segment; không học default route từ LAN |
| `wifi_sta` | Uplink dự phòng hoặc đường kết nối được chọn | Ưu tiên sau Ethernet WAN, trước 4G theo policy |
| `wifi_ap` | Commissioning tại chỗ nếu phần cứng hỗ trợ | Bật theo policy; không mặc nhiên bridge với LAN |
| `cellular` | Uplink 4G | APN/SIM theo cấu hình; tự phục hồi có backoff |
| `ipsec_site` | Mạng logic đến trung tâm | Chỉ route các mạng đích đã cấu hình |

Danh sách cổng lấy từ `hardware.json`; bảng trên mô tả vai trò logic, không quy định số Ethernet vật lý. Mẫu hai cổng dùng một WAN và một LAN. Board một cổng có thể dùng cổng đó làm LAN và Wi-Fi/4G làm WAN; không tự gán một cổng làm cả WAN và LAN. VLAN chỉ áp dụng khi được cấu hình và BSP đã hỗ trợ.

Ánh xạ interface dựa trên vị trí phần cứng/device path hoặc thuộc tính ổn định được BSP hỗ trợ. Không dựa duy nhất vào thứ tự `eth0`/`eth1` hoặc USB enumeration.

WAN và LAN không bridge. DHCP server LAN tắt mặc định; chỉ bật khi gateway được giao quyền cấp địa chỉ trong công trình. DHCP client chỉ chạy trên interface được cho phép. Từ chối cấu hình subnet chồng lấn WAN/LAN/VPN hoặc đưa ra quy trình xử lý riêng nếu công trình bắt buộc dùng địa chỉ trùng.

### 4.2 Ma trận lưu lượng

| Nguồn và đích | Policy P0 |
| --- | --- |
| Runtime đến thiết bị LAN | Cho phép theo device config và protocol cần dùng |
| Máy kỹ thuật LAN đến Web gateway | Cho phép sau đăng nhập; HTTPS trong image sản phẩm |
| Internet/WAN đến Web, SSH, Modbus, IEC104 của gateway | Chặn mặc định; chỉ ngoại lệ quản trị được cấu hình rõ |
| Gateway đến dịch vụ Cloud công cộng | Theo policy kết nối trực tiếp bằng TLS hoặc đi VPN |
| Gateway đến mạng trung tâm được bảo vệ | Bắt buộc qua IPsec; chặn gửi không mã hóa khi tunnel chưa sẵn sàng |
| Trung tâm qua VPN đến gateway | Chỉ địa chỉ/dịch vụ được cho phép; quyền nghiệp vụ vẫn kiểm tra tại API |
| Trung tâm qua VPN đến thiết bị LAN | Tắt mặc định; mở theo từng thiết bị, dịch vụ và chế độ bảo trì |
| Thiết bị LAN ra Internet | Tắt mặc định; nếu bật phải có allowlist và NAT theo policy |
| Thiết bị LAN đến mạng trung tâm qua VPN | Chỉ các subnet/host và cổng được cấu hình |

Truy cập trực tiếp thiết bị qua VPN có thể bỏ qua arbitration của Runtime. Quy trình bảo trì phải xác định quyền ghi và cách phối hợp/dừng điều khiển trước khi mở đường này; firewall theo cổng TCP không đủ để phân biệt mọi lệnh đọc/ghi Modbus.

### 4.3 Định tuyến và firewall

- Net-agent sở hữu policy và route ứng dụng; chọn một backend cấu hình mạng cho mỗi image. Không để nhiều daemon đồng thời áp DHCP, DNS, route hoặc firewall.
- Chọn một backend firewall, ưu tiên nftables khi BSP hỗ trợ; không để các chương trình độc lập tạo bộ rule chồng chéo.
- IP forwarding chỉ bật khi có luồng LAN đến VPN hoặc luồng chuyển tiếp được cho phép. INPUT và FORWARD có allowlist riêng.
- Mạng được bảo vệ bởi VPN có rule chặn độc lập khi SA/route VPN biến mất, kể cả trong boot, restart daemon và đổi uplink. Không rơi về default route WAN dưới dạng plaintext.
- NAT Internet, nếu bật, chỉ áp trên uplink đang sử dụng. Lưu lượng LAN đến mạng VPN được miễn SNAT/MASQUERADE thông thường; NAT đặc biệt chỉ có khi đã thống nhất địa chỉ với trung tâm.
- Thiết bị LAN cần gateway/route trả về mạng trung tâm qua sbk-edge-linux. Kiểm tra cả chiều đi và chiều về; chỉ báo tunnel up không chứng minh thiết bị truy cập được [R10].
- Peer IPsec, DNS và các endpoint bootstrap phải có đường underlay phù hợp; tránh route endpoint VPN trở lại chính tunnel.
- IPv6 hoặc có policy firewall/routing tương đương, hoặc được tắt có chủ đích ở image P0. Không để IPv6 tạo đường vòng ngoài policy IPv4.

### 4.4 Chuyển uplink

Thứ tự đề xuất: Ethernet WAN → Wi-Fi STA → 4G, có thể đổi theo công trình. Health check tách link, địa chỉ IP, gateway, DNS và khả năng tiếp cận dịch vụ. Dùng hysteresis để tránh chuyển qua lại khi đường truyền chập chờn.

Khi chuyển uplink, giữ LAN và kết nối thiết bị ổn định; cập nhật route/DNS, thông báo thay đổi cho VPN, rồi tái lập MQTT/SCADA cần thiết. Đo riêng thời gian phát hiện lỗi, thời gian có uplink mới, thời gian VPN dùng được và thời gian ứng dụng phục hồi. Không coi phiên TCP cũ được bảo toàn sau khi thay địa chỉ mạng.

## 5 Tích hợp VPN IPsec

### 5.1 Phạm vi P0 và công nghệ

P0 có một VPN công trình đến trung tâm, dùng IKEv2 và IPsec ESP tunnel mode. Board chủ động thiết lập tunnel ra peer trung tâm, phù hợp trường hợp WAN sau NAT hoặc 4G sau CGNAT khi mạng cho phép lưu lượng cần thiết. Khả năng nhiều peer, peer dự phòng và full tunnel là phần mở rộng sau khi nghiệm thu luồng đầu tiên.

Chọn strongSwan làm ứng viên triển khai; khóa phiên bản và plugin theo BSP đã kiểm thử. Dùng `charon` cho IKE, điều khiển/quan sát qua VICI hoặc `swanctl`. VICI chỉ được truy cập local bởi thành phần được cấp quyền; không expose socket hoặc lệnh shell tổng quát qua Web [R6].

### 5.2 Chế độ routing

Ưu tiên route-based IPsec qua XFRM interface nếu kernel, iproute2 và peer contract phù hợp. XFRM interface là cơ chế local; traffic selector vẫn phải thống nhất với đầu trung tâm. Nếu image không hỗ trợ, đánh giá policy-based với cùng yêu cầu ACL và chống gửi plaintext. strongSwan ghi nhận hỗ trợ XFRM interface từ kernel 4.19 và iproute2 5.1.0; BSP 5.10 vẫn phải kiểm tra cấu hình và công cụ thật [R7].

P0 dùng split tunnel theo mạng đích được bảo vệ. Traffic selector không mặc nhiên là `0.0.0.0/0`; route, selector, source address của lưu lượng phát từ gateway và đường trả về phải được kiểm thử cùng nhau. Cơ chế auto-install route của strongSwan phải được chốt để tránh hai bên cùng quản lý route.

### 5.3 Xác thực và quản lý khóa

- Ưu tiên chứng thư X.509 riêng từng gateway. PSK chỉ là phương án tương thích khi đầu trung tâm yêu cầu; PSK phải riêng theo gateway/công trình.
- Cấu hình lưu local/remote identity, CA tin cậy và tham chiếu credential. Chốt proposal IKE/ESP, PFS, lifetime và rekey theo peer thật; không tự hạ thuật toán để kết nối thành công.
- Private key và PSK không xuất hiện trong GET API, log, gói chẩn đoán hoặc backup thông thường. Credential được lưu với quyền truy cập hạn chế và có quy trình cấp mới/thu hồi.
- Manager truyền yêu cầu cấu hình có cấu trúc; agent validate và sinh cấu hình. Không nối input Web thành lệnh shell.
- Kiểm tra thời gian RTC/NTP trước xác thực chứng thư. Có trạng thái time-invalid và đường bootstrap cần thiết; không bỏ kiểm tra chứng thư khi giờ sai.
- Chốt chính sách hết hạn, đổi CA, CRL/OCSP hoặc cơ chế thu hồi tương thích điều kiện offline. Đổi credential cần có phương án khôi phục khi phiên mới không kết nối được.

### 5.4 NAT và chuyển uplink

Cho phép IKE UDP 500 và NAT-T UDP 4500 theo peer/uplink; ESP là IP protocol 50 khi không đóng gói UDP. NAT-T giúp truyền ESP qua NAT; vẫn phải thử mạng 4G thực tế và firewall trung gian [R8].

MOBIKE được thử khi cả hai đầu hỗ trợ để cập nhật địa chỉ/interface. Nếu peer không hỗ trợ hoặc chuyển đường thất bại, tái thiết lập tunnel có backoff. Không cam kết chuyển đường không gián đoạn trước thử nghiệm peer thật [R9].

### 5.5 Kernel và package

Kiểm tra XFRM user interface, ESP, thuật toán mật mã đã chọn, policy routing và Netfilter; bổ sung XFRM interface nếu dùng route-based. Xác minh bằng kernel config và kết nối thật, không chỉ kiểm tra phiên bản kernel. Crypto acceleration là khả năng cần benchmark, không dùng thông số NPU để suy ra tốc độ IPsec [R11].

Tạo package strongSwan/plugin và cấu hình init tương ứng. Agent theo dõi IKE SA, CHILD SA, route, byte counter, trạng thái rekey và probe ứng dụng; không suy ra VPN hoạt động chỉ từ việc daemon đang chạy.

### 5.6 Web và vận hành

| Nhóm | Trường hoặc chức năng |
| --- | --- |
| Kết nối | Enable, tên kết nối, peer FQDN/IP, local/remote identity |
| Routing | Local subnet/host, remote subnet/host, dịch vụ được phép và policy khi VPN mất |
| Credential | Chọn credential, import certificate/CA qua luồng có phân quyền, cảnh báo hết hạn |
| Trạng thái | Uplink, IKE/CHILD SA, địa chỉ hiện tại, lần kết nối/rekey, byte counter và probe |
| Điều khiển | Connect/disconnect/reconnect theo quyền; hiển thị lý do lỗi đã loại secret |
| Chẩn đoán | Snapshot route/firewall/VPN có giới hạn và đã loại thông tin nhạy cảm |

Thay cấu hình mạng/VPN từ xa phải có bước áp dụng có thời hạn và xác nhận truy cập trở lại; hết hạn thì phục hồi cấu hình quản trị trước đó. Thao tác apply có định danh và trạng thái để xử lý reboot/lỗi giữa chừng. Không dùng cơ chế tự rollback này để vô hiệu hóa policy bảo vệ đang có mà không kiểm tra.

### 5.7 Thông số cần chốt với đầu trung tâm

| Thông số | Cần xác định |
| --- | --- |
| Peer | Sản phẩm/version phía trung tâm, FQDN/IP, một hay nhiều endpoint |
| Xác thực | Certificate hoặc PSK, CA, identity, quy trình cấp và thu hồi |
| Địa chỉ | Mỗi site có LAN riêng; remote networks; xử lý subnet trùng nếu có |
| Selector và routing | Gateway-only hay LAN-to-site, source IP, route trả về, split/full tunnel |
| Truy cập | Host/cổng từ trung tâm đến gateway/LAN, quyền ghi và chế độ bảo trì |
| Proposal | IKE/ESP/PFS, lifetime, rekey, fragmentation và MOBIKE |
| Uplink | NAT/CGNAT, khả năng dùng UDP 500/4500, chi phí và giới hạn 4G |
| Vận hành | DPD/liveness, mục tiêu phục hồi, thay credential và tunnel dự phòng |

Các thông số trên là đầu vào cho cấu hình triển khai, không ngăn việc phát triển adapter và bench VPN bằng peer thử nghiệm.

## 6 Thu thập thiết bị và mô hình dữ liệu

### 6.1 Polling

- Runtime duyệt danh sách RS485 đã enable trong HardwareRegistry để tạo worker/context riêng cho từng bus; không có số bus cố định trong source. Toàn bộ giao dịch trên mỗi bus được serialize.
- TCP quản lý connection theo endpoint và khả năng nhiều Unit ID; endpoint lỗi không làm nghẽn thiết bị khác.
- Tách nhóm poll: PCC/control feedback, telemetry thông thường, identity/chẩn đoán và scan.
- Scan có deadline, cancel và ngân sách bus; chỉ thực hiện probe đã kiểm tra không thay đổi thiết bị.
- Bus budget gồm thời gian truyền request/response, khoảng nghỉ, turnaround, response delay, write/readback và timeout. Không công bố số thiết bị theo CPU đơn thuần.

### 6.2 Point và capacity

Giữ semantic của PointId, đơn vị, chiều công suất, quality và instance. Bổ sung version schema, timestamp lấy mẫu/nhận, boot ID, sequence và identity generation. Tổng hợp site chỉ nhận canonical point; không đọc register hay UUID Cloud trực tiếp.

Mở rộng capacity theo các mức 60 → 100 → 200/300 thiết bị cấu hình. Mỗi mức có kịch bản tải riêng, gồm số endpoint, số point, chu kỳ poll và tỷ lệ lỗi. Không coi mức 300 thiết bị cấu hình đồng nghĩa 300 thiết bị RS485 được đọc mỗi giây.

Audit array, kiểu đếm/index, giới hạn message, snapshot copy, lease, lịch và payload Cloud trước khi mở capacity. Dữ liệu có thể cấp phát theo cấu hình nhưng hot path vẫn có trần tài nguyên.

### 6.3 Profile ưu tiên

G0 chốt nhóm đầu gồm đồng hồ PCC, inverter Solar và PCS/BESS đang có thiết bị để thử. Port các profile còn lại theo nhu cầu triển khai. Mỗi profile theo dõi riêng: source ported, golden pass, protocol bench pass, thiết bị/firmware HIL pass và control enabled.

### 6.4 Ma trận protocol southbound cần chốt

Aster tham chiếu hỗ trợ Modbus RTU/TCP và IEC 62056-21. Vì mục tiêu có tính kế thừa, ma trận Linux phải liệt kê rõ IEC 62056-21 và các profile công tơ liên quan thay vì mặc nhiên gộp tất cả thiết bị serial vào Modbus. Căn cứ: [Aster README](D:/Project/codex_aster_v2/README.md).

| Protocol | Vai trò và điều kiện triển khai |
| --- | --- |
| Modbus RTU | Master/client qua từng RS485 bus được bind; một owner mỗi bus |
| Modbus TCP | Client theo endpoint/Unit ID; endpoint sharing và connection budget có kiểm thử |
| IEC 62056-21 | Reader/session riêng cho công tơ được chọn; baud/parity/handshake và lịch đọc theo profile thật |
| CAN/BMS protocol | Theo module/profile được chọn; không suy ra hỗ trợ BMS chỉ vì có SocketCAN/CAN port |
| Serial hoặc protocol bổ sung | Chỉ bật adapter đã đăng ký, có tài liệu và fixture/HIL tương ứng |

Một physical bus không được có nhiều service cùng mở để chạy protocol khác nhau. Thay protocol/binding dùng maintenance và restart owner khi cần; trộn nhiều kiểu session trên cùng bus chỉ có khi scheduler/adapter hỗ trợ rõ. Mỗi release ghi những profile/protocol đã hỗ trợ và những phần còn chờ thiết bị để HIL.

## 7 Điều khiển năng lượng

### 7.1 Phạm vi

P0 bao gồm tổng hợp PCC/PV/PCS, chống phát ngược, Solar ceiling, BESS allocation, giới hạn SOC/BMS, lịch/TOU và arbitration nguồn lệnh theo nhóm thiết bị được chọn. Master/slave và generator interlock được đưa vào nghiệm thu nếu topology công trình đầu tiên yêu cầu.

### 7.2 Quy trình port và nghiệm thu

1. Tách lõi tính toán khỏi FreeRTOS, ESP error, timer, NVS và transport.
2. Chạy bộ golden/scenario hiện có với cùng input và time source giả lập trên host.
3. So sánh quyết định ESP32/Linux, làm rõ sai khác số học và thời gian.
4. Chạy shadow trên input thật, chỉ ghi quyết định, không phát lệnh.
5. Chạy điều khiển trên bench với giới hạn công suất và kịch bản lỗi.
6. Pilot tại công trình theo phạm vi đã nghiệm thu.

### 7.3 Điều kiện an toàn

- Tách desired, accepted, dispatched, readback-verified và effect-observed. UI/Cloud không báo applied ngay khi enqueue thành công.
- Input stale, thiếu PCC/capability, lỗi BMS hoặc mất owner kích hoạt policy đã xác định; không tăng nguy cơ theo dữ liệu không hợp lệ.
- Phân biệt lỗi toàn bộ PCC với mất một meter hoặc mất một nhánh.
- Chuyển chiều sạc/xả qua trạng thái 0 được xác nhận khi thiết bị yêu cầu.
- Lệnh có hạn dùng; mất kết nối không kích hoạt lại target cũ khi hết hạn.
- Scheduler và deadline dùng monotonic clock; UTC dành cho lịch, timestamp và báo cáo. Kiểm tra nhảy giờ, RTC sai và đồng bộ lại NTP.
- Khi tiến trình/board chết, dùng timeout an toàn trong thiết bị hoặc liên động phần cứng theo yêu cầu. Watchdog reboot không tự bảo đảm setpoint đã về an toàn.
- Đánh giá Linux-RT, CPU affinity hoặc bộ giám sát phụ sau khi đo latency. RISC-V trên TL536 là tùy chọn riêng, không trở thành phụ thuộc bắt buộc của sản phẩm đa board.

## 8 Cấu hình lịch sử Cloud và Web

### 8.1 Cấu hình và recovery

Cấu hình có schema version, revision, validation, transaction và migration. Mỗi thay đổi nhiều phần phải có quy trình recovery xác định. Cấu hình mạng/VPN bổ sung trạng thái staged/applied/confirmed; thay đổi nghiệp vụ có applied revision riêng.

Theo yêu cầu người dùng ngày 24/11/2026, cấu hình persistent lưu bằng **file JSON UTF-8 dễ đọc/quản lý**, không lưu cấu hình gốc trong SQLite. Hardware config, cấu hình công trình, device profile và update-platform config giữ các lớp/owner riêng ở mục 3.4. Manager là writer duy nhất của cấu hình công trình; file sinh cho NetworkManager/strongSwan là kết quả apply, không tạo nguồn desired thứ hai.

Định hướng PL06: tách file theo nhóm chức năng và commit một generation đầy đủ qua manifest/active pointer dạng file. Một commit nhiều file không được chỉ rename từng file rồi coi là transaction. File tạm và file đích ở cùng filesystem; ghi đủ dữ liệu, sync file, publish bằng rename và sync directory trước khi xác nhận saved. Generation và secret dependency phải bền vững trước khi active pointer tham chiếu tới chúng. Chi tiết thứ tự sync/lỗi thuộc contract PL06, chưa triển khai.

Ngày 24/11/2026, sau publication G0.3, người dùng duyệt bước thiết kế kế tiếp **PL06.1**. [Contract file config](docs/architecture/file-config-contract.md) và [kế hoạch PL06](docs/development/pl06-file-config-plan.md) chốt generation/binding/CAS, commit indeterminate/reconcile, saved/applied/confirmed, reset intent/epoch và các gate OTA. Chưa tạo source/schema/file runtime; scope source đề xuất kế tiếp là PL06.2 file store + Linux adapter, cần duyệt đúng phạm vi trước triển khai.

Cập nhật bàn giao 25/11/2026: người dùng đã duyệt và **PL06.2 file store + Linux adapter hoàn thành CP2 native**. [Technical](docs/development/file-config-store.md)/[nghiệm thu](docs/releases/pl06.2-file-config-native.md) ghi Debug 441/441, Release/ASan component 55/55, nonroot/foreign UID và source manifest. Không đổi dependency/pin, hardware loader/IPC/Runtime source hoặc mở production; Config owner/business schema/apply/reset còn các scope PL06.3–5. Chưa commit/push PL06.2.

Ngày 25/11/2026: [contract Config owner](docs/architecture/config-owner-contract.md)/[plan PL06.3](docs/development/pl06.3-config-owner-plan.md) tách A schema/typed validator site/network và B owner trong Manager; **A/B đã được duyệt/triển khai, hoàn thành CP2 native**. A có port binding theo inventory, bounded parser/normalization/diagnostics; B có audited file config, bounded writer/authority/views và apply receipt model. [Technical owner](docs/development/config-owner.md)/[report B](docs/releases/pl06.3b-config-owner-native.md) ghi API/kết quả thực tế; chưa field network apply/production/IPsec gate.

Sau addendum, người dùng duyệt source trọn [B1–B3 mục 2–7](docs/development/pl06.3b-config-owner-plan.md). Metadata 2/explicit upgrade có reader-floor admission, retention/operation-info, worker/completion/view/envelope budget và receipt/confirmation model đã triển khai. CP2 full Debug **544/544**, Release/ASan **35 owner +57 storage**, TSan **35 owner**, process/nonroot đạt. Config vẫn bằng file; không auto-upgrade hoặc bật store 2 nếu rollback/recovery readers chưa hỗ trợ. PL06 chưa commit/push/CI mới. Tiếp theo cụ thể hóa factory reset PL06.4, giữ một hàm reset và nút giữ 10 giây tích hợp trên board sau.

Cập nhật PL06.4 ngày25/11/2026: người dùng đã duyệt source trọn [C1–C3 mục2–6](docs/development/pl06.4-factory-reset-plan.md), hoàn thành native theo [technical](docs/development/factory-reset.md)/[report](docs/releases/pl06.4-factory-reset-native.md). Một API, trusted classification/catalog/defaults, reset intent/store3/epoch, all-binding purge và recovery có evidence file backend +lab participants. Debug599 trước publication fix +final owner56/process/reuse541, Release/ASan56 owner+90 storage, TSan56/nonroot/cohort B đạt. Chưa real owner purge/GPIO10s/boot A/B/production hoặc commit/push PL06. Tiếp theo contract Manager config IPC PL06.5 và plan source riêng.

Ngày26/11/2026: người dùng duyệt bước thiết kế PL06.5. [Contract Manager config IPC](docs/architecture/manager-config-ipc-contract.md) v0.1 và [source plan D1–D4](docs/development/pl06.5-manager-config-ipc-plan.md) chốt family riêng/common+Runtime read-v1 không đổi, role/projection, một ZAP broker/context và process byte ledger, reliable delivery cache/receipt, reconnect/freshness và frequent-OTA compatibility. Runtime baseline là site observer; required slots manager.site/net_agent.network giữ đúng ownership, chưa devices/control applier. CP0 chỉ Markdown, không proto/source/test/build mới; source D1–D4 mục2–6 cần duyệt sau plan. Chưa commit/push/CI/board hoặc production.

Sau CP0, người dùng duyệt toàn bộ source D1–D4. [Technical Manager config IPC](docs/development/manager-config-ipc.md) mô tả cách Runtime observer và network participant lab trao đổi với Manager qua IPC, dùng cấu hình file làm nguồn. Net-agent thật, điều khiển thiết bị, OTA và chạy trên board thuộc các mốc triển khai tiếp theo.

Mỗi generation mang schema version, revision, nội dung cấu hình và metadata thay đổi đã loại secret; giữ bản tốt đã xác nhận với giới hạn số bản/dung lượng. Sau commit mới publish immutable snapshot; lỗi ở bước publish/sync phải được reconcile, không suy ra commit chắc chắn chưa xảy ra rồi ghi đè. Không ghi lại cấu hình mỗi heartbeat hoặc khi nội dung không đổi. Saved không đồng nghĩa applied.

Người vận hành có thể đọc/backup và sửa candidate JSON qua quy trình import/reload được validate, hoặc maintenance đã dừng writer. Không sửa trực tiếp generation active khi Manager đang chạy hoặc tự apply mọi thay đổi từ file watcher. Secret/private key nằm trong file riêng có ACL phù hợp; JSON thông thường chỉ tham chiếu secret, export/GET không trả secret. Khởi động gặp file lỗi không tự ghi default đè dữ liệu.

Backup có metadata board/capability và bản xem trước khác biệt. Restore kiểm tra ID, topology, schema, capacity và network conflict trước commit. Không sao chép Cloud identity/private key hoặc VPN credential giữa gateway theo mặc định. Runtime lease, target hết hạn và safety latch không được khôi phục như cấu hình thông thường.

### 8.2 Lịch sử và outbox

| Dữ liệu | Policy ban đầu để benchmark |
| --- | --- |
| Point quan trọng tốc độ cao | Danh sách chọn lọc; retention ngắn theo quota |
| Telemetry theo phút | Giá trị/quality và aggregate phù hợp; retention theo dung lượng thực |
| Điện năng theo ngày | Giữ dài hơn; kiểm tra tính liên tục và rollover |
| Sự kiện | Chuyển trạng thái, mức độ, nguyên nhân; debounce/rate limit |
| Thay đổi cấu hình | Actor/source, revision và diff đã loại secret |
| MQTT outbox | Quota riêng, checkpoint theo ACK, retry/backoff và thống kê bỏ dữ liệu |

Ví dụ dung lượng: 300 thiết bị × 100 point × một mẫu/10 giây = 3.000 point/giây. Nếu giả định 24 byte/point thì dữ liệu thô khoảng 6,22 GB/ngày theo đơn vị thập phân, chưa có index. Phải benchmark payload thực, batching và compression trước khi chốt retention.

Tách quota file cấu hình, history, outbox và log để history đầy không làm mất khả năng lưu cấu hình. History/event/audit/outbox dùng SQLite WAL và chế độ đồng bộ phù hợp cho transaction quan trọng; file cấu hình dùng commit file/generation nguyên tử ở mục 8.1. Cả hai đường persistence vẫn thử power-cut với eMMC thật [R4]. Writer lưu trữ chạy ngoài vòng điều khiển.

### 8.3 Cloud và SCADA

- Giữ UUID, field name, đơn vị và command contract hiện có cho phần tương thích; thay đổi cần version và xác nhận backend.
- Tách gửi lại telemetry khỏi thực thi command. MQTT có thể giao trùng, nên cần identity/sequence và xử lý idempotent ở nơi phù hợp.
- Payload có giới hạn theo cả gateway và backend. Tăng fleet cần pagination/batching/packet metadata tương thích, không chỉ tăng buffer.
- Chốt trạng thái response command với backend; không tự bật lại đường response đang tắt ở baseline ESP32.
- IEC104 và Modbus TCP server đọc snapshot, chuyển yêu cầu control qua Runtime; không mở transport southbound riêng.
- Dịch vụ northbound bind trên interface/zone được cho phép. VPN không thay thế xác thực, phân quyền ứng dụng hoặc TLS cần thiết.

### 8.4 Web và bảo mật sản phẩm

Tái sử dụng Vue UI cho dashboard, thiết bị, điều khiển và lịch; bổ sung WAN/LAN, VPN, tài nguyên Linux, outbox và recovery. API có version, validation, giới hạn truy vấn và pagination.

P0 có credential riêng từng gateway, role User/Installer/Developer hoặc mapping được chốt, HTTPS cho quản trị, session lifecycle và audit thao tác nhạy cảm. Mọi API ghi kiểm tra quyền ở backend. UI hiển thị revision, dữ liệu stale và trạng thái thực thi rõ ràng.

Bảo vệ phần mềm trên board theo mục 21 và [đặc tả production security](docs/architecture/production-security.md): deploy binary/artifact cần chạy, tách source/debug khỏi board, least privilege, verified boot và mã hóa lưu trữ tùy threat model. Chữ ký OTA, Secure Boot và storage encryption có mục đích khác nhau; không cam kết giữ kín logic trước người có full root/kernel.

### 8.5 Đặc tả northbound và tương thích

Modbus TCP Server và IEC 60870-5-104 Server là hai adapter northbound độc lập của Connector, có enable/bind/config/profile riêng. Cả hai đọc canonical snapshot và gửi control intent qua Runtime; không tạo transport southbound. Đồng thời phục vụ nhiều client không làm phát sinh nhiều owner điều khiển.

| Nội dung | Modbus TCP Server | IEC104 Server |
| --- | --- | --- |
| Endpoint | Interface/zone, địa chỉ listen, TCP port, Unit ID đến profile và client limit | Interface/zone, TCP port, Common Address, master/connection limit và chế độ nhóm kết nối |
| Mapping | PDU address, function code, kiểu dữ liệu, scale, byte/word order, vùng đọc/ghi và version | Type ID, IOA, COT, scale/unit, timestamp/quality và version |
| Telemetry | Snapshot nhất quán trong request; block quality/age hoặc invalid sentinel theo contract | General Interrogation, periodic/spontaneous theo contract; time-tag và quality đúng dữ liệu |
| Command | Function/vùng/giá trị cho phép; tính nguyên tử của write nhiều register; exception rõ | Direct execute hoặc select/execute theo profile; confirmation/termination, timeout và reject reason |
| Nguồn lệnh | ACL/connection/profile policy và control authority trong Runtime | Master/connection/profile policy và control authority trong Runtime |
| Lịch sử | Truy cập lịch sử chỉ có khi map quy định; không đổi nghĩa register current | Archive/replay có policy riêng, giữ sample timestamp/quality và phân biệt current với history |

Mapping theo profile có version; dự kiến dùng package/file riêng cho Modbus và IEC104, có schema, validation và hash. File khai báo mapping gọi encoder/command handler đã đăng ký, không cho phép mã tùy ý hoặc tự mở quyền ghi ngoài capability. Model dữ liệu của các protocol được đối chiếu với [Modbus specification](https://www.modbus.org/modbus-specifications) và [lib60870 user guide](https://github.com/mz-automation/lib60870/blob/master/user_guide.adoc).

Baseline Aster có các profile `solarbk.legacy-v1`, `evn.legacy-v1`, `evn.2026-v1`. Các phiên bản không được dùng chung map chỉ vì cùng nhãn EVN. Ví dụ source tham chiếu mô tả lệnh IEC104 legacy IOA 12 là %, IOA 13 là kW; profile 2026 dùng IOA 12 là kW, IOA 13 là %. Phải kiểm chứng profile, đơn vị và chiều công suất bằng golden/master thật trước enable write. Nguồn: [Aster IEC104](D:/Project/codex_aster_v2/docs/components/edge_iec104/README.md), [Aster Modbus server](D:/Project/codex_aster_v2/docs/components/edge_modbus_server/README.md).

Tăng capacity fleet Linux không tự mở rộng address space/layout của profile legacy. Chốt rõ số thiết bị xuất được, thứ tự slot ổn định, xử lý thiết bị không nằm trong map và profile mới nếu cần mở rộng. Không renumber register/IOA đã phát hành hoặc âm thầm đổi đơn vị. API/diagnostic báo được profile/version active và coverage của mapping.

Arbitration cần một bảng được chốt cho Web, MQTT, Modbus, IEC104, lịch, external master và safety constraint: ai được đổi mode/target, độ ưu tiên, phạm vi thiết bị/zone, TTL, preemption, cleanup và điều kiện resume. Không dùng policy last-write-wins ngầm. Xác nhận protocol đã nhận yêu cầu phải được tách với write/readback/effect trên thiết bị.

Raw Modbus/IEC104 không tự thừa hưởng Web session/role. Phân quyền theo nguồn kết nối, vùng mạng/VPN và handler đã cho phép; nếu cần bảo mật ở lớp protocol thì đánh giá stack và peer đích riêng. P0 giữ các endpoint trong LAN/VPN/ACL theo thiết kế mạng.

Lịch sử IEC104 có quota, retention, checkpoint/outcome và ngân sách replay độc lập với MQTT outbox. Aster tham chiếu hiện có archive 10 ngày; Linux chốt retention theo contract công trình và dung lượng. Không coi cơ chế ACK/outcome của IEC104 như MQTT PUBACK. Sau reconnect/reboot, không replay control command; telemetry replay có duplicate policy, sample identity/timestamp và giới hạn tốc độ để không nghẽn dữ liệu hiện tại hoặc control.

NB03 hiện là item tích hợp tổng quát. Khi chốt profile/master đích phải tách phần mapping, command state, archive/replay và interoperability thành item đủ nhỏ, cập nhật effort theo phạm vi thực; 8 SP hiện tại không được hiểu là cam kết hoàn thiện mọi profile và mọi chế độ protocol.

## 9 Phần kế thừa và cấu trúc source

### 9.1 Chiến lược kế thừa

| Thành phần Aster | Cách sử dụng |
| --- | --- |
| Point catalog và contract điều khiển | Giữ semantic, tách khỏi header/service phụ thuộc ESP |
| Register map và profile | Port cùng golden vector; không thay scale, dấu hoặc sentinel tùy tiện |
| Thuật toán thuần tính toán | Dùng lại có kiểm thử đối chiếu |
| DeviceManager/service | Thiết kế worker và lifecycle Linux, giữ ownership transport |
| NVS/config codec | Kế thừa semantic/schema phù hợp, thay persistence backend |
| MQTT adapter | Kế thừa contract sau xác nhận baseline/backend |
| Web | Tái sử dụng màn hình và logic phù hợp, viết adapter API Linux |
| FreeRTOS, heap capability, OTA ESP | Thay bằng Linux platform, storage và updater |
| Control Lab và simulator | Dùng làm regression và bench qua protocol production |

Lập manifest dependency và hồ sơ phân phối. Đối chiếu phạm vi license hiện có, gồm libmodbus và lib60870, với sản phẩm Linux và cách đóng gói trước phát hành.

### 9.2 Cấu trúc chuẩn

```text
code_linux_v2/
  .github/workflows/    workflow CI khi được triển khai
  apps/                 runtime, manager, connector, net-agent, update-agent
  libs/                 domain, config, profiles, control, transport, protocols,
                        IPC, storage, observability và security
  platform/             Linux/mock adapters, resolver và HardwareRegistry
  board_profiles/       hardware/update platform profile theo board, QEMU ARM64
  configs/              lab fixture hợp lệ và ví dụ cấu hình công trình
  schemas/              hardware/config JSON Schema, IPC Protobuf và API contract
  web_ui/               Vue và adapter Linux
  cmake/                build/dependency modules và target toolchains
  packaging/            Buildroot external tree, init, firewall, strongSwan, updater
  tests/                unit, golden, integration, scenario, QEMU, HIL, e2e, fixture
  tools/                simulator peers, QEMU lab và diagnostic tools
  docs/                 architecture, protocol, development, operation, release
```

Đã dựng thư mục và README mô tả trách nhiệm theo yêu cầu ngày 23/11/2026. Cây chi tiết, quy ước public header/implementation, hướng dependency và phân tách config/schema ở [repository layout](docs/development/repository-layout.md). Các file source/build/schema/workflow và thư mục implementation chi tiết chỉ tạo khi triển khai phần tương ứng đã được duyệt; không suy tính năng đã có từ tên thư mục.

Đường dẫn trong source và script build không phụ thuộc máy Windows hiện tại. Chọn Linux host/WSL/VM phù hợp để native-build ứng dụng và chạy CI trước. Pipeline native không phụ thuộc SDK hãng; khi thêm target, bổ sung preset/toolchain/sysroot tương thích và lưu manifest riêng cho target đó.

## 10 Lộ trình phát triển

Khung kế hoạch cơ sở là 28–32 tuần với hai kỹ sư phát triển và hỗ trợ phần cứng/QA theo đợt. Chuỗi giai đoạn dưới đây chiếm khoảng 28–30 tuần; phần còn lại dành cho phụ thuộc BSP, peer VPN hoặc tích hợp. Tiến độ bao gồm hardware config đa board và OTA end-to-end; cập nhật sau G0 theo thiết bị thật, phạm vi profile và nhân lực. Backlog mở rộng từ nghiên cứu thị trường ở mục 17 được ước lượng riêng; không coi toàn bộ P1/P2 mới đã nằm trong khung thời gian cơ sở.

| Giai đoạn | Thời lượng | Công việc chính | Điều kiện hoàn thành |
| --- | --- | --- | --- |
| G0 Thiết kế và nền phát triển phần mềm | 2 tuần | Baseline Aster, domain/config/hardware schema, protocol/control contract, CMake native/CI và OTA backend contract | Repository native-build được trên Linux host, schema/profile fixture, mock boundary và backlog triển khai; không yêu cầu SDK/BSP target |
| G1 Nền ứng dụng trên host | 3 tuần | Hardware loader/mock resolver, service lifecycle, IPC, config transaction, API, OTA state machine và QEMU ARM64 smoke image | Host và guest ARM64 chạy profile lab; restart consumer không dừng Runtime; OTA logic qua test backend, boot A/B end-to-end theo gate riêng |
| G2 Giám sát thiết bị | 3 tuần | N bus RTU từ config, TCP pool, scheduler, canonical point, profile ưu tiên và Web động | Luồng simulator đến Web, golden và transport fault đạt; tích hợp thiết bị thật khi luồng B sẵn sàng, ghi HIL riêng |
| G3 Điều khiển tại chỗ | 3 tuần | Site, anti-export, BESS, TOU, arbitration, readback/effect và shadow | Scenario và bench đạt cho topology/profile đã chọn |
| G4 WAN LAN và IPsec | 3 tuần | Net-agent, firewall, route, credential, VPN UI, NAT-T và failover | Peer thật liên thông hai chiều; VPN down không rò plaintext; LAN/control không gián đoạn |
| G5 Cloud và SCADA | 2 tuần | MQTT contract, provisioning, outbox; IEC104/Modbus theo công trình | Backend/master xác nhận, reconnect và command expiry đạt |
| G6 Vận hành và lịch sử | 3 tuần | History, alarm, backup/restore, diagnostic, role và commissioning | Quota, quyền, restore và truy vấn không ảnh hưởng control |
| G7a Hoàn thiện OTA | 3 tuần | Server/job contract, nhận gói qua HTTPS và Web local, maintenance, install, credential, migration và OTA lab A/B | Job/boot/rollback end-to-end có evidence QEMU; platform tham chiếu có gate HIL riêng, software/profile/data khớp |
| G7b Độ bền và phát hành | 3 tuần | OTA fault matrix, power-cut, watchdog, stress, security và ma trận board | Có evidence phát hành, chống gửi sai board và image recovery dùng được |
| G8 Pilot | 3–5 tuần | Shadow, control giới hạn, theo dõi dài ngày và sửa lỗi | Đạt gate công trình, đóng lỗi và bàn giao vận hành |

G0/G1 ưu tiên phần mềm trên host và không bị chặn bởi SDK/BSP. Thiết kế mạng/VPN và OTA bắt đầu sớm qua contract/mock; G4 và G7a/G7b nghiệm thu các backend thật. Khi board/image mục tiêu sẵn sàng, luồng B chốt layout/bootloader và cross-build trước cài đặt thực tế, kiểm IO/driver trước HIL; không mặc nhiên giữ các chi tiết phân vùng của TL536 cho board khác.

| Mốc | Thời điểm tham chiếu | Bàn giao |
| --- | --- | --- |
| M0 | Hết tuần 2 | Native build/CI, baseline, domain/hardware schema, platform/protocol/OTA contract và fixture |
| M1 | Hết tuần 8 | Giám sát simulator với port inventory từ config, Web cơ bản và evidence OTA logic; tình trạng board/HIL báo riêng |
| M2 | Hết tuần 11 | Điều khiển local trên bench cho nhóm thiết bị được chọn |
| M3 | Hết tuần 16 | WAN/LAN/IPsec và tích hợp Cloud/SCADA theo phạm vi |
| M4 | Hết tuần 25 | Bản ứng viên phát hành, qua ma trận đa profile và OTA fault test trên bench |
| M5 | Tuần 28–32 | Bản pilot được nghiệm thu và hồ sơ vận hành |

### 10.1 Rà các mốc lớn sau lưu trữ Horus A2 r29

Ngày 24/12/2026. Chốt lưu trữ Horus r29 trong phạm vi bench gồm history
và outbox trên SD, journal trên eMMC, gửi bù MQTT qua LAN và phục hồi
sau unmount/mount qua COM9. Ca rút/gắn SD vật lý chờ hiện trường. OP01,
NB01 và NB02 vẫn theo tiêu chí đầy đủ ở mục 11.
[Biên bản và ca HIL SD](build/evidence/horus-r29-sd-board/report.md#chốt-lưu-trữ-bench-a2-r29).

| Nhóm còn mở | Việc cần chốt |
| --- | --- |
| G7a · OTA trên Horus sau khi A2 r29 đã confirm | Chuỗi OTA/B8 dựng trong VMware đã qua cài gói B ký, confirm B generation 4 và hết hai vé về A generation 3, giữ 256 mẫu IEC104 và B8. COM9 chỉ đọc xác nhận p10 Horus còn đủ hai archive B0/B1. Cần đường thu hồi B0 qua OTA owner đã kiểm trên Horus trước khi cài gói B. [Hồ sơ VMware và COM9](build/evidence/horus-r29-signed-root-rollback/report.md) |
| PL10/G4 · WAN/IPsec trên Horus | Backend Ethernet vật lý đã đóng gói, rollback WAN qua HTTPS đã đạt trên VMware. Cần mạng thử riêng cho RJ45 1 và giữ RJ45 2 quản trị HTTPS để kiểm đổi cấu hình và rollback đúng nhánh trên board. [Hồ sơ r28](build/evidence/horus-r28-wan-physical-vmware/report.md) |
| G2–G3 · Thiết bị và điều khiển | Hoàn tất HIL RS485 theo tải/profile, thử meter/inverter/PCS thật và đo write/readback. Nghiệm thu anti-export, Solar ceiling, BESS/TOU và fail-safe trên bench trước pilot. [Thiết bị](docs/development/dv01-mx02-mx05-closure-checkpoints.md) · [CT03](docs/development/ct03-anti-export-solar-ceiling-plan.md) |
| G5–G6 · Cloud, SCADA và vận hành | Chốt provisioning và contract với backend MQTT, IEC104/Modbus với master công trình. Hoàn tất backup/restore qua ConfigOwner, quyền và commissioning, retention/quota theo tải đích và lưu bền cảnh báo theo phạm vi đã chọn. [Tiêu chí mục 11](#11-danh-sách-công-việc) |
| G7b–G8 · Phát hành và pilot | Hoàn thành power-cut, watchdog, storage fault và factory recovery trên target, OTA fault matrix với backend phát hành, soak 72 giờ và pilot. Gate footprint giữ 256.000.000 byte flash và 256 MiB RAM. [Ma trận mục 12](#12-ma-trận-kiểm-thử-và-tiêu-chí-phát-hành) |

Ưu tiên khi làm từ xa là kiểm đường bảo trì archive cho Horus, giữ B1 và B8.
Ca WAN vật lý và tháo/gắn SD chờ điều kiện tại hiện trường.

## 11 Danh sách công việc

Đợt G0.1 đã triển khai phần native/baseline/schema của PL03/PL04/PL07/PL08; trạng thái và phần còn lại ở mục 20.8. Không coi các story đã hoàn tất toàn bộ chỉ vì phần native pass; các item chưa bắt đầu vẫn ở trạng thái Sắp làm. Tổng 49 item có 329 SP gợi ý, tương đương khoảng 1.316 giờ làm việc hiệu quả theo quy ước 1 SP khoảng 4 giờ. Ước lượng chưa tính thời gian chờ thiết bị/peer/hiện trường; backlog MX ở mục 17.5 được ước lượng riêng. Item vượt 8 SP phải tách trước triển khai; bug phát sinh được tạo item riêng.

Vai trò: LX = Linux/C++; INT = tích hợp thiết bị; FE = Web; NET = mạng/VPN; HW = phần cứng; QA = kiểm thử; PO = người phụ trách sản phẩm. Một người có thể đảm nhiệm nhiều vai trò.

Gạch ngang riêng giá trị ở cột ID khi hạng mục đã đạt tiêu chí trong phạm vi được ghi ở [SESSION.md](SESSION.md), ví dụ `~~PL05~~`. Các hạng mục mới hoàn thành một phần hoặc còn thiếu nghiệm thu board, HIL hay production giữ nguyên ID.

PL01 đã chốt hồ sơ ABI/toolchain/image Horus R1 eMMC LAB ngày 10/12/2026.
Manifest, checksum, hướng dẫn build/nạp và các phép kiểm còn chờ board
được tổng hợp trong [biên bản sau CP2](docs/development/horus-r1-app-vmware.md#rà-roadmap-sau-cp2).

PL03 đã chốt baseline/golden P0 ngày 11/12/2026, gồm ba profile thiết bị,
map northbound kế thừa, kết quả native/ARM64 và danh sách HIL.
[Ma trận và bằng chứng PL03](docs/development/aster-baseline.md#pl03--ma-trận-baseline-p0).

PL04 đã chốt native build/lifecycle và preset `horus-r1-lab-release`.
CP3 đã kiểm build từ cây trống, staging, native Debug/Release/sanitizer
và QEMU ARM64 dùng SDK/rootfs R1. [Biên bản CP3](docs/development/horus-r1-app-vmware.md#nghiệm-thu-cp3-ngày-11122026).

PL10 đã chốt phần mềm lab/native ngày 10/12/2026: profile matrix, Web/HTTPS,
phân quyền và TSan theo [biên bản](docs/development/pl10-tsan-closeout.md).
Gói đọc cổng Horus R1 ARM64 đã qua CP0–CP2 trên VMware.
ID PL10 giữ mở để nghiệm thu board/HIL và deployment target.
[Kết quả và gói bench](docs/development/horus-r1-app-vmware.md#kết-quả-pl10-arm64-trên-ubuntu-vmware).

Horus R1 `full-gpt-r2` đã boot A/p5 và B/p7, tự rollback B → B → A và
gắn lại `/data` ext4 `rw` từ p8 trên board thật ngày 11/12/2026. PL02
đã kiểm ping gateway trên hai interface Ethernet và RTC giữ giờ qua mất
nguồn. Còn hồ sơ ánh xạ jack, RS485 và watchdog. PL10 chờ đối chiếu
trạng thái cổng thật, quyền HTTPS và phục hồi Runtime qua Web khi truy
cập từ máy tính vào IP LAN của board. API bench đã được kiểm qua
loopback. HTTPS LAN đã đạt trên Ubuntu VMware. Còn đóng gói bản
Manager ARM64 đã cập nhật và nghiệm thu đường truy cập trực tiếp
trên Horus. [Kết quả HTTPS LAN](build/evidence/pl10-https-lan-vmware-20261215-r1/report.md).
[Biên bản và checklist Horus](docs/boards/sbk-edge-horus/compact-ab.md#bàn-giao-một-lượt-kiểm-horus).

| ID | Epic | Loại | Công việc và mục đích | Tiêu chí hoàn thành | Vai trò | SP |
| --- | --- | --- | --- | --- | --- | --- |
| ~~PL01~~ | Nền tảng | Spike/research | Xác minh ABI/toolchain/image khi bắt đầu tích hợp board; không chặn phát triển host | Manifest target có version/hash, hướng dẫn deploy/build và blocker | LX/HW | 3 |
| PL02 | Nền tảng | Spike/research | Kiểm tra RS485/WAN/LAN/RTC/watchdog ở luồng B trước HIL | Ma trận thiết bị thật và log cho từng IO, tách kết quả mock | LX/HW | 5 |
| ~~PL03~~ | Nền tảng | Spike/research | Đóng baseline Aster và ma trận chức năng/profile P0 | Snapshot nguồn, golden set và danh sách HIL cần làm | LX/INT/PO | 3 |
| ~~PL04~~ | Nền tảng | Story back-end | Dựng native build/lifecycle trước; bổ sung target preset trong luồng B | Host build và restart/stop có test; cross-build được xác nhận khi target có sẵn | LX | 8 |
| ~~PL05~~ | Nền tảng | Story back-end | Xây IPC có version, deadline và queue bounded | Test reconnect, message sai/quá lớn và consumer chậm đạt | LX | 5 |
| ~~PL06~~ | Nền tảng | Story back-end | Xây owner cấu hình file JSON với atomic commit/recovery, revision và applied state | Round-trip, CAS conflict, commit/apply lỗi có kết quả xác định | LX | 8 |
| ~~PL07~~ | Nền tảng | Story back-end | Thiết lập CI, dependency lock và manifest artifact | Build/test tự động, version và checksum truy vết được | LX/QA | 5 |
| ~~PL08~~ | Phần cứng cấu hình | Story back-end | Định nghĩa hardware JSON Schema, loader và validator | Parse/version/semantic/resource limit, duplicate ID và config hỏng được kiểm tra | LX | 5 |
| ~~PL09~~ | Phần cứng cấu hình | Story back-end | Xây resolver và HardwareRegistry cùng generation | Mapping tài nguyên ổn định, required/optional, binding và IPC generation đạt | LX/NET | 8 |
| PL10 | Phần cứng cấu hình | Story tích hợp thiết bị – nền tảng | Xây profile matrix và UI capabilities động | Cùng app artifact chạy profile 1/2/3 RS485, 1/2/4 Ethernet không rebuild; phân biệt fixture/HIL | LX/FE/QA | 5 |
| DV01 | Thiết bị | Story tích hợp thiết bị – nền tảng | Xây transport N RS485 theo inventory | Mỗi bus một owner; profile 1/2/3 bus đồng thời, timeout/reconnect/parity đạt | LX/INT | 8 |
| ~~DV02~~ | Thiết bị | Story back-end | Xây TCP pool và scheduler theo ngân sách | Endpoint blackhole không chặn fleet; control có deadline | LX | 8 |
| ~~DV03~~ | Thiết bị | Story back-end | Port point model, quality và snapshot | Golden data, stale/partial và sequence/reboot đạt | LX/INT | 5 |
| DV04 | Thiết bị | Story tích hợp thiết bị – nền tảng | Port nhóm profile meter/inverter ưu tiên | Golden và HIL đúng model/firmware được ghi nhận | INT | 8 |
| DV05 | Thiết bị | Story tích hợp thiết bị – nền tảng | Port nhóm PCS/BESS ưu tiên và feedback | Capability, write/readback và lỗi thiết bị đạt trên bench | INT/LX | 8 |
| ~~DV06~~ | Thiết bị | Story back-end | Audit và mở capacity theo mức tải | Không còn trần cũ gây sai; báo cáo 60/100/200/300 theo topology | LX/QA | 5 |
| ~~CT01~~ | Điều khiển | Story back-end | Port site aggregation và core evaluator | Golden/scenario so với baseline có sai khác được giải thích | LX | 8 |
| ~~CT02~~ | Điều khiển | Story back-end | Xây executor, arbitration và hạn dùng lệnh | Lệnh trùng/cũ/hết hạn và đổi identity bị xử lý đúng | LX | 8 |
| CT03 | Điều khiển | Story tích hợp thiết bị – nền tảng | Nghiệm thu anti-export và Solar ceiling | Shadow và bench tải biến động đạt gate đã chốt | LX/INT/QA | 8 |
| CT04 | Điều khiển | Story tích hợp thiết bị – nền tảng | Nghiệm thu BESS, TOU và SOC/BMS constraint | Đổi chiều, mất feedback, owner loss và lịch đạt | LX/INT/QA | 8 |
| NT01 | Mạng | Spike/research | Chốt topology WAN/LAN và peer VPN | IP plan, ACL, auth, selector, return route và peer test được xác định | NET/PO | 3 |
| ~~NT02~~ | Mạng | Story back-end | Xây net-agent và backend WAN/LAN | Mapping bền vững; DHCP/static, DNS, conflict và apply recovery đạt | NET/LX | 8 |
| ~~NT03~~ | Mạng | Story back-end | Xây firewall, forwarding và NAT theo zone | Ma trận allow/deny và chặn plaintext được kiểm bằng capture | NET/QA | 8 |
| NT04 | Mạng | Story tích hợp thiết bị – nền tảng | Tích hợp Wi-Fi STA/AP và 4G theo module | Reconnect và uplink selection đạt trên module thật | NET/INT | 8 |
| ~~NT05~~ | Mạng | Story back-end | Hoàn thiện failover và trạng thái mạng | **Đã chốt Story back-end ngày 25/12/2026 trên Ubuntu VMware.** `UplinkFailoverController` + `UplinkSwitchCoordinator` trong `apps/net-agent` phân loại 5 lớp health (link/IPv4/gateway/DNS/service), hysteresis lỗi/phục hồi + cooldown chống flap, ưu tiên cấu hình, đóng VPN guard trước khi đổi route, vô hiệu phiên TCP cũ theo `uplink_epoch`, bảo toàn LAN/polling (`lan_reset_count == 0`), đo 4 giai đoạn (`detect`, `uplink_switch`, `vpn_ready`, `app_recover`) và xuất JSON trạng thái. Đạt Debug/ASan/Release (**6/6** `nt05`, **46/46** hồi quy `net_agent`) và TSan (**6/6**, 0 race). Module Wi-Fi/4G thật thuộc `NT04`, peer VPN thật thuộc `VP04`. [Đặc tả](docs/development/nt05-uplink-failover.md) · [Bằng chứng](build/evidence/nt05-failover-vmware/report.md). | NET/QA | 5 |
| VP01 | VPN | Spike/research | Chạy PoC strongSwan trên BSP và peer thử | Kernel/package/route/SA hoạt động hoặc có blocker và hướng xử lý | NET/LX | 5 |
| ~~VP02~~ | VPN | Story back-end | Tạo adapter cấu hình và lifecycle IPsec | Load/enable/disable/reconnect có validation và rollback | NET/LX | 8 |
| ~~VP03~~ | VPN | Story back-end | Xây credential lifecycle và phân quyền VICI | **Đã chốt Story back-end ngày 25/12/2026 trên Ubuntu VMware** (kết hợp QEMU strongSwan `VP03.3A`/`3B.2` và `VP03.4` CP0–CP2). Hoàn thiện `CredentialStore` v2 (migration tường minh v1→v2, `staged → trial → active`/`previous`, remote CA/strict CRL, revocation tombstone bền, `binding_digest`), `CredentialOwner` (`CredentialBundleSource` zeroized qua ZeroMQ/CURVE thật chặn `network_owner` chỉ cho `credential_consumer` + `ResetParticipant` `vpn.credentials`), và `IpsecCredentialCoordinator` (đóng guard, reconcile epoch, veto stale binding, rollback có điều kiện). Đạt Debug/ASan/Release (`6/6` `vp03`, `31/31` hồi quy `VP03.1+VP03.2`, `46/46` `net_agent`) và TSan (`6/6`, 0 race). Nghiệm thu Horus/peer công trình thuộc `VP01`/`VP04`, UI thuộc `VP05`. [Store & Owner](docs/development/vp03-credential-store.md) · [Kế hoạch VP03.4](docs/development/vp03-credential-activation-plan.md) · [Bằng chứng](build/evidence/vp03-closeout-vmware/report.md). | NET/LX | 5 |
| VP04 | VPN | Story tích hợp thiết bị – nền tảng | Thử NAT-T, rekey và đổi uplink với peer | Đi hai chiều; SA lỗi/rekey/4G/peer down có evidence | NET/QA | 8 |
| VP05 | VPN | Story front-end | Xây màn hình VPN và WAN/LAN | Config/status/error, quyền và apply confirmation có test. Đã dựng ứng dụng Vue 3 + TypeScript + Vite và bộ test tự động trên host (26/12/2026); còn nối route HTTP mới và kiểm E2E trên Horus LAN. Xem [web_ui/README.md](web_ui/README.md) và [bằng chứng](build/evidence/web-ui-stage3a/report.md). | FE/NET | 5 |
| NB01 | Kết nối | Story tích hợp thiết bị – nền tảng | Tích hợp provisioning và MQTT/TLS | Backend xác nhận identity, payload và lifecycle | LX/INT | 8 |
| NB02 | Kết nối | Story back-end | Xây outbox bền vững và retry | **Đã đóng phần mềm outbox bền vững, retry/backoff, ACK/duplicate/quota/reboot và cách ly control command trên Ubuntu VMware (26/12/2026); đối chiếu backend production thuộc `NB01`, rút/cắm SD vật lý và power-cut thuộc HIL/`RL03`.** `TelemetryOutbox::put_record`/`stream_stats` chặn control command (`control_forbidden`) và thống kê drop/duplicate; `OutboxRetryDispatcher` 1 in-flight/stream, khớp PUBACK `packet_id`, backoff kẹp trần, ACK timeout, rate limit replay. Đạt Debug/ASan/TSan/Release **7/7** `nb02` (0 race), `storage-feed` và `op01`. ACK, duplicate, quota, reboot và offline/reconnect đạt trên host/VMware (cổng mount ext4 thật dùng test double). [Đặc tả](docs/development/nb02-outbox-acceptance.md), [bằng chứng](build/evidence/nb02-outbox-vmware/report.md). | LX/QA | 8 |
| NB03 | Kết nối | Story tích hợp thiết bị – nền tảng | Tích hợp IEC104/Modbus server theo contract | Master thật xác nhận telemetry/quality/control và bind zone | LX/INT | 8 |
| OP01 | Vận hành | Story back-end | Xây history writer, aggregate và retention | **Đã đóng phần mềm, retention/full-disk recovery, reboot acceptance và benchmark storage trên Ubuntu VMware (26/12/2026); rút/cắm SD vật lý và power-cut thuộc HIL/`RL03`.** `HistoryStore::stats()`/`checkpoint()`, `enforce_age_retention` và `append_with_retention` có trần batch, fail-closed, không vượt cửa sổ batch mới. Đạt Debug/ASan/TSan/Release **9/9** `op01` và hồi quy `storage-feed`; benchmark 30.000 series ≈ 73 B/dòng phút (≈ 3,1 GB/ngày, 7 ngày ≈ 22 GB vượt trần store ≈ 4 GiB, cần quyết định). Benchmark storage, quota/full disk và reboot đạt trên host/VMware. [Đặc tả](docs/development/op01-history-acceptance.md), [bằng chứng](build/evidence/op01-history-vmware/report.md). | LX/QA | 8 |
| ~~OP02~~ | Vận hành | Story back-end | Xây journal, cảnh báo và diagnostic export | Event storm bounded, trace revision, không lộ secret | LX | 5 |
| OP03 | Vận hành | Story back-end và Web | Backup/restore qua ConfigOwner và Web HTTPS LAN 443 đã kiểm với launcher production tách UID trên Ubuntu VMware. Scope v1 phục hồi site và storage. | Admin, preview/validate, từ chối sai board/schema, giữ network và phục hồi khi ghi gián đoạn. [Biên nhận launcher](build/evidence/op03-production-launcher-vmware/receipt.md). | LX/QA | 8 |
| OP04 | Vận hành | Story full-stack | Xây account/session/role và HTTPS | **Đã đóng phần mềm back-end trên Ubuntu VMware (25/12/2026).** `SessionAccess` đủ 10 quyền với `role_allows_access` fail-closed (`admin/operator/viewer/restricted`), đổi mật khẩu tự thân và `admin_*` (reset, khóa, đổi role) với PBKDF2 ngoài mutex, `credential_version` chống TOCTOU, chặn admin active cuối, audit có trần không rò secret, và `validate_tls_keypair_pem`. Đạt Debug/ASan/TSan/Release **8/8** `op04`, **8/8** `web_auth`, **4/4** `mx10` (0 race). Web UI, route Drogon mới và HIL thuộc mốc riêng. [Đặc tả](docs/development/op04-web-auth-matrix.md) · [Bằng chứng](build/evidence/op04-web-auth-vmware/report.md). Kiểm quyền từng API ghi, session expiry và đổi credential | LX/FE/QA | 8 |
| OP05 | Vận hành | Story front-end | Port dashboard, device/control/history UI | End-to-end với API Linux, stale/applied state và pagination đạt. Đã dựng ứng dụng Vue 3 + TypeScript + Vite và bộ test tự động trên host (26/12/2026); còn nối route HTTP mới và kiểm E2E trên Horus LAN. Xem [web_ui/README.md](web_ui/README.md) và [bằng chứng](build/evidence/web-ui-stage3a/report.md). | FE | 8 |
| OP06 | Vận hành | Story full-stack | Xây commissioning và scan có giới hạn | **Đã đóng phần mềm back-end trên Ubuntu VMware (25/12/2026).** `BoundedScanner` (`sbk::edge::commissioning`) quét qua `ScanProbeBackend` của bus owner với rate-limit monotonic, timeout từng probe, trần thời lượng, cancel tức thời bằng `stop_token`, chặn rỗng/vượt `max_targets`/trùng endpoint; `CommissioningEngine::set_bindings` chặn trùng `device_id`/endpoint, `bus_id` lạ và vượt capacity theo giao dịch fail-closed. Đạt Debug/ASan/TSan/Release **6/6** (0 race). Web UI wizard (`FE`) và kiểm thử thiết bị thật/HIL thuộc mốc riêng. [Đặc tả](docs/development/op06-mx01-commissioning.md) · [Bằng chứng](build/evidence/op06-mx01-commissioning-vmware/report.md). Cancel/rate limit, trùng ID/endpoint và đủ capacity được xử lý | LX/FE | 8 |
| RL01 | Phát hành | Spike/research | Thiết kế UpdateBackend/slot contract sớm; chốt bootloader/layout thực ở luồng B trước OTA board | Mock contract và data/profile policy sẵn sàng; update platform được xác minh riêng trên target | LX/HW | 5 |
| RL02 | Phát hành | Story back-end | Tạo update-agent/state machine với test backend, rồi adapter cài đặt thật | **Đã đóng phần mềm state machine & test backend trên Ubuntu VMware (25/12/2026); boot confirmation thật trên Horus thuộc HIL.** `OtaStateMachine` (`sbk::edge::update_state`) đơn chủ sở hữu với idempotency, chặn hủy sau khi bắt đầu cài, health gate khoan dung offline hiện trường/WAN, rollback khi hết lần boot thử hoặc bootloader fallback, và JSON + SHA-256 qua reboot. Đạt Debug/ASan/TSan/Release **9/9** `rl02` cùng hồi quy OTA (0 race). [Đặc tả](docs/development/rl02-ota-state-machine.md) · [Bằng chứng](build/evidence/rl02-state-machine-vmware/report.md). Prototype host G1 có trial/last-good/health/rollback logic; boot confirmation thật chỉ ghi đạt sau HIL | LX/QA | 8 |
| RL03 | Phát hành | Story tích hợp thiết bị – nền tảng | Thử power-cut, watchdog và storage fault | Có log recovery và không phục hồi lệnh đã hết hạn | LX/HW/QA | 8 |
| RL04 | Phát hành | Story tích hợp thiết bị – nền tảng | Chạy stress/soak gồm IPsec và toàn bộ nghiệp vụ | 72 giờ bench đạt, không leak/queue tăng vô hạn hoặc deadline lỗi chưa giải thích | QA/LX/NET | 8 |
| RL05 | Phát hành | Story tích hợp thiết bị – nền tảng | Pilot và đóng gói tài liệu vận hành | Gate công trình đạt, image/checksum/recovery và lỗi tồn được bàn giao | INT/QA/PO | 8 |
| ~~RL06~~ | OTA | Story back-end | Xây downloader, staging, quota và dọn gói dở | **Đã chốt Story back-end ngày 25/12/2026 trên Ubuntu VMware** (kết hợp bằng chứng HTTPS/Web local T04/T15 QEMU ARM64 của `RL10` LAB). `ArtifactStaging` + `ota_ingress` kiểm chặn quá cỡ/quota/free-space reserve trước khi ghi byte, xác minh job+SHA-256, báo `transfer_interrupted` khi đứt truyền và thử lại từ byte 0 không resume ngầm, dọn `incoming`/`discarded` bảo toàn `ready`/`owner.lock`. Đạt Debug/ASan/Release (**4/4** `rl06`, **61/61** `ota_staging` + `ota_release` + `ota_deployment`) và TSan (**35/35** `rl06` + `ota_staging`, 0 race). Backend phát hành production và Horus thật thuộc `RL10`. [Đối chiếu RL06](docs/development/rl06-ota-staging-acceptance.md) · [Bằng chứng](build/evidence/rl06-staging-vmware/report.md). | LX/QA | 8 |
| RL07 | OTA | Story full-stack | Xây job API/UI và maintenance handshake với Runtime | **Đã đóng phần mềm back-end job API, persistence nguyên tử qua reboot và maintenance handshake trên Ubuntu VMware (26/12/2026); Web UI và route HTTP thuộc FE.** `OtaJobService` (`sbk::edge::update_state`) ghi `ota_job_state.json` trước khi trả thành công, handshake fail-closed, hủy an toàn, truy vấn không bị chặn; Debug/ASan/TSan/Release **15/15** `rl07` (0 race). [Đặc tả](docs/development/rl07-ota-job-service.md) · [Bằng chứng](build/evidence/rl07-job-service-vmware/report.md). Một install owner, idempotency, deferred/cancel và truy vấn sau reboot đúng stage | LX/FE | 5 |
| ~~RL08~~ | OTA | Story back-end | Xây release manifest, compatibility và signing policy | **Đã chốt Story back-end ngày 25/12/2026 trên Ubuntu VMware.** `libs/update/release_manifest` + `signing_policy` kiểm từ chối sai board/ABI/layout/hardware schema/data owner, tách kênh `dev`/`lab`/`release` (chặn khóa dev/lab trên production, cấm private key trên gateway), key rotation (`active`/`overlap`/`retiring`/`revoked` + thu hồi theo key_id/SPKI SHA-256), xác minh OpenSSL ECDSA/RSA-PSS và anti-downgrade `VersionPolicy`. Đạt Debug/ASan/TSan/Release (**3/3** `rl08`, **30/30** `ota_release` + `ota_deployment`). HSM/KMS phát hành và keyring trên Horus thuộc phạm vi triển khai đích. [Đặc tả](docs/development/rl08-release-signing-policy.md) · [Bằng chứng](build/evidence/rl08-signing-policy-vmware/report.md). | LX/QA | 5 |
| ~~RL09~~ | OTA | Story back-end | Xây migration và bảo toàn hardware config/data/credential qua slot | Cặp software/profile/data hợp lệ sau confirm/rollback; không ghi đè identity/secret | LX/QA | 8 |
| RL10 | OTA | Story tích hợp thiết bị – nền tảng | Chạy OTA fault matrix và xác nhận backend phát hành | OTA-T01 đến OTA-T16 có evidence; server nhận confirmed/rollback idempotent | LX/HW/QA | 5 |

RL09 đã nghiệm thu phạm vi back-end trên QEMU ARM64 trong Ubuntu VMware
ngày 09/12/2026. [Bảng đối chiếu tiêu chí và bằng chứng RL09](docs/development/rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware).

RL10 đã chốt phần LAB trên Ubuntu VMware ngày 10/12/2026 sau khi rà đủ
OTA-T01–T16. RL10 toàn phần còn mở cho backend phát hành và board/HIL,
gồm factory recovery của T16. [Ma trận và bằng chứng RL10 LAB](docs/development/rl10-ota-transfer-interruption-plan.md#nghiệm-thu-rl10-lab-trên-ubuntu-vmware).

RL10 áp dụng chính sách lỗi truyền gói và tải lại từ đầu đã duyệt.
CP2 LAB cho HTTPS và Web local đã đạt trên QEMU ARM64 trong Ubuntu VMware
ngày 09/12/2026. OTA-T15 LAB đã đạt mất WAN, reboot và gửi trùng qua
staging trên VMware. Checkpoint native bổ sung xác minh chữ ký, chuyển CA
LAB, phục hồi process nhận gói và tranh quyền staging. T04 reboot giữa
lúc truyền đạt LAB cho cả HTTPS và Web local. T10 đạt LAB qua CLI Root,
gồm cài một lần từ HTTPS và hủy khi đang ghi từ Web. T11 đạt LAB với
Runtime, gồm deferred khi transport còn lệnh và cài sau ACK. T14 đạt
LAB đọc receipt `installed`, `confirmed`, `rolled_back` qua Web. T07 đạt
ca Runtime treo trên QEMU. T08 đạt LAB trên QEMU cho WAN, Cloud, IPsec
và peer Modbus tùy chọn. RL10 còn mở cho các ca còn lại trong ma trận,
backend phát hành và board/HIL.
[Kết quả và bằng chứng RL10](docs/development/rl10-ota-transfer-interruption-plan.md#đối-chiếu-ma-trận-đóng-rl10).

Nhóm bắt đầu trong hai tuần đầu là PL03, PL04 native, thiết kế PL05/PL06/PL08 và platform/control/protocol/OTA contract. G1 triển khai PL08/PL09 với fixture/mock, IPC/config/API và RL02 test backend. PL01/PL02 cùng phần bootloader/layout thật của RL01 chuyển sang luồng B khi có target; không là dependency chặn nhóm phần mềm.

## 12 Ma trận kiểm thử và tiêu chí phát hành

### 12.1 Phương pháp chung

Kiểm thử từ core/golden → simulator qua protocol production → HIL bench → shadow → control có giới hạn → pilot. Evidence ghi source snapshot, image/config, board/module, thiết bị/firmware, topology, kịch bản, kết quả và log.

| Nhóm | Ca kiểm thử bắt buộc | Điều kiện đạt |
| --- | --- | --- |
| Profile | Word order, scale, dấu, invalid, boundary, partial và variant | Khớp golden; HIL đúng model trước enable control |
| RS485 | N bus theo inventory, profile 1/2/3, timeout, sai parity, thiết bị trả muộn và write/readback | Mỗi bus một owner; lỗi có quality; deadline đo được |
| TCP fleet | Nhiều endpoint/Unit ID, blackhole, reconnect và server đầy client | Cách ly lỗi, connection bounded, không starvation |
| Runtime | Kill/restart Manager/Connector, IPC đứt, message cũ | Local control tiếp tục với policy hợp lệ |
| Điều khiển | Mất PCC, stale data, load step, BMS limit, TOU, đổi chiều và owner loss | Hành vi khớp policy và feedback; không replay target cũ |
| Mạng | WAN DHCP/static, LAN conflict, DNS sai, Wi-Fi/4G reconnect | LAN ổn định và trạng thái từng tầng phản ánh đúng |
| Storage | Full disk, quota, lỗi IO, reboot lúc commit/checkpoint | Config recovery nhất quán; control không bị chặn bởi writer |
| Thời gian | RTC mất pin/sai giờ, NTP jump, đổi ngày/múi giờ | Deadline monotonic; schedule và certificate có trạng thái hợp lệ |
| Update | Bundle sai/chưa ký, mất nguồn, image không boot và data migration | Không boot image sai; rollback/recovery có bằng chứng |
| Security | Role, secret, API sai input, VICI access, WAN scan, backup/diagnostic | Quyền và zone đúng; không lộ credential |

### 12.2 Ma trận IPsec

| ID | Kịch bản | Điều kiện đạt |
| --- | --- | --- |
| VPN-T01 | Kết nối IKE/CHILD SA đúng credential, selector và proposal | Gateway và mạng trung tâm đi hai chiều theo ACL |
| VPN-T02 | Sai peer ID, CA, certificate/PSK, hết hạn hoặc time-invalid | Từ chối rõ nguyên nhân; không fallback plaintext hoặc bỏ xác thực |
| VPN-T03 | WAN sau NAT và 4G CGNAT | Tunnel dùng được với mạng thử; đo reconnect và keepalive |
| VPN-T04 | Rekey IKE/CHILD SA dưới tải telemetry/control | Không mất local control; thời gian gián đoạn ứng dụng được đo |
| VPN-T05 | Peer tắt/blackhole, UDP 500/4500 bị chặn | Trạng thái lỗi đúng, retry bounded và không rò mạng được bảo vệ |
| VPN-T06 | WAN → Wi-Fi → 4G và chuyển trở lại | MOBIKE hoặc tái lập theo peer; LAN/control ổn định |
| VPN-T07 | Tunnel down, route bị xóa, charon/agent restart và boot chưa có VPN | Packet capture không thấy payload được bảo vệ đi plaintext trên uplink |
| VPN-T08 | MTU/PMTU, packet lớn, ICMP liên quan và ứng dụng TCP | Không có tunnel up nhưng truyền dữ liệu bị blackhole; MTU/MSS policy có số đo |
| VPN-T09 | LAN host không có default gateway qua sbk-edge-linux | Route trả về được xử lý rõ hoặc từ chối cấu hình chưa đủ điều kiện |
| VPN-T10 | Mạng LAN/VPN/WAN trùng subnet | Validator phát hiện; không cài route gây mất quản trị |
| VPN-T11 | Remote truy cập gateway/LAN ngoài ACL | Bị chặn; quyền API vẫn áp dụng khi truy cập qua VPN |
| VPN-T12 | Đổi cấu hình VPN/network từ xa làm mất truy cập | Hết hạn xác nhận thì phục hồi; reboot giữa apply có recovery |
| VPN-T13 | Đổi credential, reboot và update/rollback | Credential không bị mất/lộ; cấu hình và phiên bản tương thích |
| VPN-T14 | Tunnel tải cao cùng polling, control, Web và ghi storage | CPU/RAM/thermal/latency đạt ngân sách đã chốt |

### 12.3 Ma trận hardware config

| ID | Kịch bản | Điều kiện đạt |
| --- | --- | --- |
| HW-T01 | Profile 1/2/3 RS485 và 1/2/4 Ethernet | Cùng artifact/ABI tạo đúng số tài nguyên; không rebuild theo số cổng |
| HW-T02 | Đổi thứ tự phần tử, tty index và Ethernet enumeration | Port ID/binding giữ đúng thiết bị; selector mơ hồ bị reject |
| HW-T03 | JSON hỏng, schema/version lạ, file quá lớn hoặc thiếu | Lỗi rõ ràng; không tự dùng topology mặc định để điều khiển |
| HW-T04 | ID trùng, hai UART ID cùng physical path, selector trùng | Validator/resolver từ chối trước mở transport |
| HW-T05 | Thiếu tài nguyên required hoặc optional | Required chặn dịch vụ liên quan; optional unavailable không bị báo available |
| HW-T06 | Binding công trình trỏ cổng không có hoặc adapter không được phép | Reject candidate; không gọi shell/load thư viện tùy ý |
| HW-T07 | Đổi hardware config khi control đang chạy | Chỉ qua maintenance/restart; generation nhất quán và không mở hai owner |
| HW-T08 | Profile vượt RAM/worker/connection budget | Reject có lý do, không cấp phát không giới hạn |
| HW-T09 | Board một Ethernet hoặc không có uplink phù hợp | Vai trò theo cấu hình; báo local-only/khả năng thiếu, không tự bridge WAN/LAN |
| HW-T10 | System OTA/rollback cùng hardware profile/schema | Profile riêng được bảo toàn hoặc đổi generation đúng cặp software, identity không bị ghi đè |

### 12.4 Ma trận OTA

| ID | Kịch bản | Điều kiện đạt |
| --- | --- | --- |
| OTA-T01 | System update A sang B và B sang A | Cài đúng inactive slot, boot trial và confirmed đúng job/release |
| OTA-T02 | Bundle chưa ký, bị sửa, hash sai hoặc signed bởi dev key | Production từ chối trước khi cho slot mới boot |
| OTA-T03 | Bundle đúng chữ ký nhưng sai board/ABI/layout/profile/schema | Reject preflight; không đổi active/boot slot |
| OTA-T04 | Đứt kết nối hoặc reboot giữa lúc tải HTTPS hay upload qua Web local | Báo lỗi truyền, dọn gói dở, giữ slot hiện hành. Lần thử mới bắt đầu từ byte 0 |
| OTA-T05 | Tải toàn gói từ server không có Range, nội dung đổi hoặc URL/token hết hạn | Mỗi lần tải dùng định danh/kích thước/hash của job. Nội dung sai hoặc URL/token hết hạn báo lỗi rõ; lần thử lại tải toàn gói |
| OTA-T06 | Mất nguồn lúc download, verify, install, đổi boot state, trial và confirm | Sau boot có slot cũ hoặc mới hợp lệ/recovery; không báo confirmed sai |
| OTA-T07 | Image mới không boot, service treo hoặc thiếu driver required | Hết attempt/deadline thì về last-good; báo lý do khi online |
| OTA-T08 | WAN/VPN/Cloud hoặc thiết bị hiện trường offline sau boot | Không đánh dấu image lỗi chỉ vì phụ thuộc ngoài; local health vẫn được kiểm tra |
| OTA-T09 | Staging/data đầy, image quá lớn hoặc lỗi IO | Preflight/install thất bại có mã lỗi; slot active và data không bị ghi nhầm |
| OTA-T10 | Hai job đồng thời, request trùng và cancel trong từng stage | Một install owner; idempotent; không kill backend ở bước không được hủy |
| OTA-T11 | Runtime không xác nhận maintenance hoặc còn lệnh pending | Job deferred; không reboot ngoài gate; lệnh hết hạn không replay |
| OTA-T12 | Software rollback sau migration/profile update | Schema/profile/data đúng generation; cấu hình cũ phục hồi nhất quán |
| OTA-T13 | Credential/trust-store rotation, policy downgrade và last-good | Khóa đúng được chấp nhận; rollback trial hợp lệ; không lộ/mất Cloud/VPN identity |
| OTA-T14 | Tải HTTPS từ server và upload qua Web local | Hai đường dùng cùng validation/install pipeline. Sau khi bắt đầu cài hoặc boot thử, đứt kết nối nguồn không dừng OTA; Web local đọc lại được kết quả của job |
| OTA-T15 | Mất mạng khi báo installed/confirmed/rollback | Job bền vững và server nhận kết quả đúng sau retry/reboot |
| OTA-T16 | Cả hai slot lỗi hoặc cấu hình hardware không dùng được | Đường factory recovery đã thử; không phụ thuộc Cloud/VPN đang chạy |

### 12.5 Chỉ tiêu cần đo và chốt ở G0 đến G2

- Đo riêng thời gian tính toán, queue bus, giao dịch write/readback và hiệu ứng thiết bị. Chu kỳ tính toán dự kiến 100–200 ms chỉ được chốt sau benchmark; không suy ra tốc độ phản ứng toàn hệ thống từ con số này.
- Có báo cáo tải 60 thiết bị làm baseline trước khi mở các mức lớn hơn. Báo cáo gồm point count, poll interval, endpoint, baudrate, timeout, Web, Cloud, history và trạng thái IPsec.
- Ngân sách tài nguyên ban đầu giữ tối thiểu 25% RAM còn khả dụng tại tải nghiệm thu; kiểm cả RSS từng tiến trình, page cache, file descriptor và queue. Điều chỉnh theo board thực tế.
- Mục tiêu thử ban đầu cho VPN là dùng lại được trong 60 giây sau khi uplink dự phòng đã có IP, DNS và đường tới peer. Ghi riêng thời gian tạo uplink 4G; điều chỉnh mục tiêu theo peer/mạng thật.
- Thử tối thiểu 100 chu kỳ mất nguồn có phân bố trên commit config, ghi history và update. Tập ca phải chứng minh trạng thái cũ hoặc mới hợp lệ, không chỉ boot thành công.
- Soak bench tối thiểu 72 giờ; pilot tối thiểu 7 ngày liên tục. Không có crash/deadline lỗi chưa giải thích, tăng tài nguyên không giới hạn hoặc rò plaintext.
- Thông lượng VPN và trần fleet chỉ được công bố sau benchmark đúng board, cipher, packet size và tải nghiệp vụ đồng thời.

### 12.6 Hồ sơ phát hành

Image/app bundle, manifest dependency và BSP, checksum/chữ ký, hardware config/schema/hash, update platform/layout, cấu hình công trình mặc định, schema/migration version, báo cáo test, port/profile/HIL matrix, OTA job evidence, hướng dẫn cài đặt, recovery, vận hành WAN/LAN/IPsec và danh sách lỗi còn mở.

### 12.7 Ma trận northbound

| ID | Kịch bản | Gate nghiệm thu |
| --- | --- | --- |
| NB-T01 | Register/IOA mapping, đơn vị, signedness, endian và boundary | Golden đúng profile; request đọc không trộn nhiều thế hệ snapshot |
| NB-T02 | Chuyển profile legacy và 2026 | Không nhầm IOA kW/% hoặc control semantic; profile/version được báo rõ |
| NB-T03 | Point stale/unavailable/invalid và thời gian chưa hợp lệ | Quality/sentinel/time-tag đúng contract; không ép GOOD để vượt test |
| NB-T04 | GI/periodic/spontaneous, reconnect và queue chậm | Trình tự/confirmation đúng profile/master; queue bounded và ưu tiên đúng |
| NB-T05 | Nhiều master/client gửi lệnh cùng lúc | Arbitration/owner/TTL rõ; command bị reject hoặc preempt có trạng thái đúng |
| NB-T06 | Lệnh trùng, hết hạn, disconnect hoặc reboot giữa xử lý | Không phát lại lệnh cũ; kết quả accepted tách applied/readback/effect |
| NB-T07 | Ghi vùng không cho phép, write nhiều register thiếu hoặc request hỏng | Reject/exception rõ; không apply một phần khi contract yêu cầu nguyên tử |
| NB-T08 | Archive/replay, mất nguồn lúc lưu outcome, quota và data gap | History giữ timestamp/quality; duplicate policy rõ; không replay control |
| NB-T09 | Client ngoài ACL hoặc đổi WAN/LAN/VPN policy | Endpoint và command access đúng zone; không tự mở ra WAN |
| NB-T10 | Fleet vượt sức chứa map legacy hoặc đổi thứ tự thiết bị | Không renumber âm thầm; coverage/overflow có chẩn đoán và contract rõ |

## 13 Thiết kế OTA phục hồi và đổi board

### 13.1 Phạm vi và thành phần

OTA là một luồng sản phẩm từ server đến xác nhận sau boot. Thiết kế contract, update platform config, layout và recovery ở G0; tạo luồng thử end-to-end ở G1; hoàn thiện và chạy fault matrix ở G7a/G7b. Không đợi viết xong nghiệp vụ mới bổ sung bootloader hoặc phân vùng.

| Thành phần | Trách nhiệm |
| --- | --- |
| Dịch vụ phát hành phía server | Lưu bundle/metadata có chữ ký, cấp URL và quyền tải, phân phối theo board/channel/version, nhận kết quả |
| Manager/Web/Connector | Kiểm quyền yêu cầu, tạo job và hiển thị tiến trình; không trực tiếp ghi slot |
| `sbk-edge-update-agent` | Một owner cho job, download/staging, preflight, maintenance handshake, gọi backend, lưu trạng thái và báo kết quả |
| Backend updater | RAUC được ưu tiên đánh giá; xác minh/cài bundle qua API phù hợp, mapping slot và bootloader adapter đã nghiệm thu |
| Bootloader | Chọn slot trial, đếm lần boot, fallback về last-good khi trial không được xác nhận |
| Boot health service | Kiểm tra các gate local, xác nhận slot hoặc yêu cầu rollback; không chỉ kiểm tra PID/process alive |

RAUC cần tích hợp cùng layout, boot-state backend và init; API ứng dụng ưu tiên D-Bus nếu backend RAUC đã chọn. RAUC không tự quy hoạch phân vùng cho sản phẩm. G0 chốt interface UpdateBackend và state machine độc lập board; luồng B xác minh RAUC hoặc backend phù hợp, update-platform config và bootloader trước system OTA thật. Board tiếp theo qua cùng contract test rồi HIL riêng [R5][R13].

Prototype G1 dùng FakeUpdateBackend, slot là thư mục/file thử trong workspace test riêng và boot state giả lập để test job, signature, compatibility, retry, health và rollback logic. Prototype không ghi block device, boot partition hoặc bootloader của máy phát triển. Test trên VM có thể bổ sung chứng cứ boot/update trong VM; kết quả đó vẫn chưa xác nhận A/B hoặc power-cut trên board.

### 13.2 Loại gói và tương thích

| Loại cập nhật | Phạm vi |
| --- | --- |
| System bundle P0 | Rootfs cùng ứng dụng, Web, thư viện và kernel/device tree liên quan theo slot group; cập nhật nguyên bộ tương thích |
| Hardware profile | Tài nguyên riêng của board; bảo toàn theo mặc định. Thay đổi chỉ qua gói/profile được xác minh và có rollback profile tương ứng |
| App-only P1 | Chỉ bổ sung nếu cần; phải có app slot/version và rollback nguyên tử, không chép file rời lên ứng dụng đang chạy |
| Bootloader | Không nằm trong OTA thường lệ P0; cần thiết kế cập nhật an toàn và recovery riêng trước khi cho phép |

Manifest ký cùng nội dung phải mang hoặc ràng buộc được release ID/version, channel, loại gói, update-compatible/platform ID, ABI, hardware revision/profile/schema hỗ trợ, layout version, minimum updater, image size/hash và ràng buộc data schema. `compatible` của backend không thay cho toàn bộ kiểm tra semantic của sản phẩm.

Đối chiếu manifest với board identity và update-platform record đã provision, hardware profile active và khả năng backend thực tế. Không tin tên file, URL, hoặc trường model do người gọi API tự gửi. Bundle đúng chữ ký nhưng sai board, ABI, layout hoặc schema vẫn bị reject.

Cùng application artifact có thể chạy trên nhiều board có ABI/adapter tương thích nhờ hardware config. System bundle vẫn có thể khác do kernel, device tree và bootloader. Không dùng một full image cho mọi board chỉ vì chúng đều chạy Linux.

### 13.3 Layout và cấu hình updater

Layout mục tiêu gồm bootloader/boot state, hai slot group A/B và vùng data persistent. Nếu kernel/DTB nằm ngoài rootfs thì phải cập nhật/chọn đúng cặp với rootfs trong cùng slot group. Giữ đường recovery độc lập để phục hồi khi cả hai slot không dùng được.

| Vùng | Yêu cầu |
| --- | --- |
| Slot A và B | Mỗi slot đủ kích thước image lớn nhất có dự phòng; chỉ ghi slot không hoạt động |
| Boot state | Boot name, trial/attempt counter và last-good có cơ chế lưu chịu mất nguồn theo bootloader |
| Data | Cấu hình công trình, credential, outbox/history và board identity; không format lại khi OTA |
| OTA staging | Quota riêng, đủ chỗ cho bundle/metadata; không chiếm hết vùng cấu hình |
| Recovery | Image/cổng nạp và hướng dẫn đã thử trên đúng board; không phụ thuộc VPN đang hoạt động |

Update platform config theo board mô tả backend, platform/layout ID, slot selector ổn định, boot name và trust store. Device path/phân vùng chỉ nằm trong cấu hình platform được bảo vệ, không nằm trong request Web/Cloud hoặc nguồn download. Hardware config tham chiếu platform ID; không được tùy ý đổi slot target để ghi sang data hoặc bootloader.

G0 định nghĩa slot/layout contract và ràng buộc dung lượng; số/kích thước partition thực được chốt trong luồng B sau đo rootfs/eMMC và trước đóng gói/cài system bundle. Đổi layout đang triển khai là migration riêng, không phải OTA rootfs thông thường. Board thiếu A/B phải có phương án recovery thay thế được thử mất nguồn; chỉ đánh dấu OTA-supported khi đã đạt contract phục hồi.

### 13.4 Phân phối và tải bundle

- P0 hỗ trợ tải HTTPS theo release metadata và upload bundle từ Web LAN/VPN; đường USB/offline có thể dùng cùng validation pipeline.
- MQTT chỉ thông báo release/job/URL và nhận trạng thái nếu backend cần. Không tái sử dụng OTA chunk protocol ESP32 như cơ chế cài Linux mặc định.
- URL/token có quyền hạn và thời hạn; kiểm TLS, timeout, redirect policy, size limit, free-space và quota trước tải. Token không đi vào log hoặc diagnostic.
- Download có thể chạy khi Runtime đang điều khiển, với giới hạn CPU/IO/network; install/reboot cần maintenance gate.
- Nếu HTTPS tải xuống hoặc Web local upload bị ngắt giữa chừng, hết thời hạn hoặc bị gián đoạn khi reboot, updater ghi lỗi truyền và dọn gói chưa hoàn tất trước khi nhận lần thử mới. Mỗi lần thử lấy toàn gói từ byte 0, gắn với release ID, hash và kích thước dự kiến của job. Không nối dữ liệu từ lần trước.
- Cả hai đường phải qua xác minh toàn bộ hash/chữ ký, tương thích và maintenance gate trước cài. Khi đã bắt đầu cài hoặc boot thử, updater tiếp tục theo trạng thái bền vững và kiểm tra tại chỗ dù mất kết nối nguồn. Kết quả vẫn đọc được qua Web local sau reconnect; báo cáo từ xa thực hiện khi kết nối lại theo contract backend.
- Chỉ một job được install tại một thời điểm. Request lặp có idempotency key; phân biệt pending, deferred, rejected và failed. Cleanup file tạm không xóa bundle đang cài hoặc bản recovery cần giữ.

### 13.5 State machine và maintenance

```mermaid
flowchart LR
    I[Idle] --> O[Offered]
    O --> D[Downloading]
    D --> V[Verified]
    V --> P[Preflight passed]
    P --> M[Waiting maintenance]
    M --> W[Installing inactive slot]
    W --> R[Pending reboot]
    R --> T[Boot trial]
    T --> C[Confirmed]
    T --> B[Rollback]
    B --> F[Reported]
    C --> F
```

Mỗi bước có job ID, thời gian, tiến độ có nghĩa, mã lỗi và dữ liệu recovery. Download/verify lỗi không chuyển boot slot; install lỗi không đánh dấu slot mới bootable. Metadata job cập nhật bền vững theo ranh giới bước, không ghi database ở từng packet.

Preflight kiểm tra board/manifest, storage, updater/bootloader, hardware/data schema, credential, trạng thái update khác và policy phiên bản. Sau đó Manager yêu cầu Runtime chuyển sang trạng thái bảo trì: ngừng nhận lệnh mới, xử lý pending, áp dụng policy an toàn và xác nhận feedback cần thiết. Chỉ cho cài/reboot khi gate đạt và nằm trong update window. Nếu thiết bị không xác nhận trạng thái an toàn, job ở deferred và báo nguyên nhân.

Service shutdown theo dependency; checkpoint cần thiết trước reboot. Runtime không tự khôi phục target manual/lease đã hết hạn sau boot. Nếu command remote đang chờ, trạng thái phải thể hiện deferred/cancelled theo contract thay vì tự phát lại.

Hủy job được phép khi download hoặc trước bước không thể hủy an toàn. Khi backend đã ghi slot, API không kill updater tùy ý; hoàn tất hoặc dừng theo contract backend. Watchdog tiếp tục kiểm tra tiến độ thật, không được tắt vô thời hạn để che install bị treo.

### 13.6 Boot trial và rollback

Bootloader được cấu hình số lần thử hữu hạn và cơ chế last-good. Giá trị tham chiếu để thử là ba lần boot; boot health deadline được đo/chốt theo board, không chờ vô hạn. Watchdog giúp thoát boot treo để bootloader có thể tiêu thụ attempt và fallback.

Health gate local gồm mount/data writable theo policy, đọc hardware config và resolve tài nguyên required, kiểm cấu hình nghiệp vụ/schema, service readiness/IPC generation, runtime heartbeat và khả năng mở bus/interface cần thiết. Thiết bị hiện trường offline hoặc WAN/VPN/Cloud đang lỗi bên ngoài không tự động làm image bị đánh dấu hỏng. Ngược lại, image mới mất driver/capability required so với inventory đã provision phải làm health gate fail.

Chỉ mark-good sau khi gate local ổn định trong cửa sổ kiểm tra; kết quả gửi server có thể retry sau. Nếu gate fail hoặc boot hết attempt, quay về last-good và báo release thất bại khi kết nối trở lại. Health confirmation và backend marking phải khớp job/slot đang trial, không xác nhận nhầm job cũ [R13].

### 13.7 Hardware config dữ liệu và credential khi rollback

- Giữ hardware profile/identity riêng của board qua system OTA. Rootfs template không tự thay file active bằng profile mặc định của release.
- P0 ưu tiên schema hardware ổn định và khả năng đọc N/N-1. Nếu bắt buộc đổi schema/profile không tương thích, staging giữ generation cũ và mới, chọn đúng generation theo software slot; rollback khôi phục cặp software/profile hợp lệ.
- Cấu hình công trình và database cũng phải tương thích phiên bản rollback hoặc có snapshot/migration khôi phục đã thử. Không phá hủy schema dùng chung trước khi slot mới được xác nhận.
- History/outbox được version hóa và có policy xử lý writer mới/reader cũ; không format data để vượt qua lỗi migration.
- Cloud identity, VPN credential và device identity không bị nhân bản sang gateway khác hoặc mất khi đổi slot. Thay trust store/credential có giai đoạn chồng lấn tương thích và phương án phục hồi.
- Hardware config lỗi được xử lý bằng profile đã xác minh tương thích software đang boot hoặc recovery; không silent fallback sang cấu hình board khác.

Quy hoạch lưu trữ dự kiến tách file của board khỏi rootfs đang thay thế:

| Đường dẫn logic | Nội dung và cách dùng |
| --- | --- |
| `/data/sbk-edge/board/identity.json` | Identity provision theo board, bảo vệ quyền ghi và không thay bằng dữ liệu trong bundle |
| `/data/sbk-edge/board/profiles/<revision>/hardware.json` | Các generation hardware config đã validate, giữ generation cũ khi còn cần rollback |
| `/data/sbk-edge/update/generations/<id>/bindings.json` | Ràng buộc release/slot với hardware revision và data schema tương thích |
| `/etc/sbk-edge/hardware.json` | View chỉ đọc của generation được chọn cho slot đang boot; bootstrap bind mount hoặc tạo ánh xạ tương đương trước khi start dịch vụ |
| `/data/sbk-edge/ota/` | Job metadata/staging có quota, tách policy dọn dẹp khỏi cấu hình board |

Updater ghi hoàn tất metadata generation trước khi chuyển boot target. Bootstrap chọn generation từ release/slot thực đang boot, không dùng một con trỏ hardware active toàn cục vừa bị phiên bản mới ghi đè. G0/G1 chốt contract lưu nguyên tử và kiểm tra lỗi trên host; luồng B kiểm chứng primitive/filesystem và mất nguồn trên target. Bản backup thông thường có thể chứa hardware descriptor đã loại dữ liệu nhạy cảm để tham khảo, nhưng restore không được thay identity/profile của board đích nếu không qua quy trình provisioning.

### 13.8 Chữ ký và chính sách phát hành

Signing key release nằm ở môi trường ký phía phát hành, không nằm trên gateway hoặc repo source. Tách key phát triển và production; gateway production chỉ tin trust store được phép. Có quy trình rotate/revoke key và cập nhật trust store trước khi bỏ key cũ [R14].

Chính sách version chặn downgrade không được phép, đồng thời cho boot về đúng last-good trong transaction đang trial. Không nâng minimum-version theo cách làm mất đường rollback trước confirm. Chống rollback phần cứng/secure boot là khả năng BSP riêng; chữ ký bundle không tự chứng minh chuỗi boot đã được bảo vệ.

Triển khai theo nhóm pilot rồi mới mở rộng fleet; server có thể dừng phân phối release lỗi. Chốt backend phát hành và authentication API ở G0/G5; việc thiếu server production không ngăn bench bằng server thử với cùng contract.

### 13.9 API UI và evidence

API đề xuất có tạo/list/get job, upload, schedule, cancel theo stage và truy vấn current/last-good/candidate version. Mọi đường tạo job cùng kiểm quyền và dùng update-agent; request không nhận device path, shell command hoặc tùy chọn bỏ xác minh.

Web hiển thị release/board tương thích, kích thước, stage/progress, lý do deferred, update window, yêu cầu reboot, boot trial/rollback và kết quả cuối. Lưu job trước reboot để UI/Cloud truy vấn tiếp sau reconnect. Kết quả `downloaded`, `installed` và `confirmed` là ba trạng thái khác nhau.

Evidence mỗi lượt gồm job/release ID, manifest và bundle hash, software/BSP version, board identity, hardware profile revision/hash, update platform/layout, slot trước/sau, health checks, migration và nguyên nhân rollback đã loại secret. Bundle có tên dự kiến `sbk-edge-linux_<version>_<compatible>_<build>.raucb` khi backend là RAUC.

### 13.10 Thêm board mới

Trong cùng ABI/tập adapter, thêm hardware profile và binding công trình để thay số/ánh xạ cổng mà giữ application binary. Nếu khác driver/ABI/layout, bổ sung board package và system bundle đúng platform; domain/profile thuật toán giữ semantic.

Board mới phải qua schema/resolver test, port-count matrix, HIL IO/network/IPsec và OTA fault matrix. Tiêu chí chấp nhận gồm boot đúng hardware config sau update và quay lại đúng software/profile khi rollback. Chưa qua update/recovery thì capability OTA chưa được công bố hỗ trợ.

## 14 Mở rộng sau bản đầu tiên

| Ưu tiên | Chức năng | Điều kiện bắt đầu |
| --- | --- | --- |
| P1.1 | Multi-zone với PCC, PV/BESS và budget riêng | Single-zone và ranh giới topology đã nghiệm thu |
| P1.2 | Fleet lớn và nhiều gateway phối hợp | Có benchmark capacity và contract master/slave |
| P1.3 | Lịch sử dài, báo cáo và cảnh báo nâng cao | Có dung lượng ghi thực tế và quota production |
| P1.4 | Nhiều tunnel/peer VPN dự phòng | Một peer đã đạt ma trận IPsec và có nhu cầu trung tâm |
| P1.5 | Commissioning bằng Bluetooth và cấu hình theo mẫu | Có module/BlueZ và contract ứng dụng kỹ thuật |
| P1.6 | Profile thiết bị dạng dữ liệu, IO/CAN và commissioning report | Schema/capability P0 có sẵn; golden/HIL cho profile và output được chọn |
| P1.7 | Q/PF tại PCC và phối hợp giới hạn P/Q | Có meter/inverter hỗ trợ, quy ước dấu, capability curve và yêu cầu công trình |
| P1.8 | Cảnh báo có lifecycle, phân tích lệch PV và demand theo cửa sổ | Dữ liệu/rated power/tariff metadata có quality, benchmark và kiểm thử sai số |
| P1.9 | Quản lý fleet/template/drift và connector OPC UA/BACnet theo nhu cầu | Có backend/SCADA đích và contract quyền, schema, certificate |
| P2.1 | Dự báo PV/tải và tối ưu BESS theo biểu giá | Dữ liệu đủ chất lượng và có bộ đo hiệu quả |
| P2.2 | Phát hiện bất thường và suy giảm hiệu suất | Có lịch sử và ground truth cho đánh giá |
| P2.3 | Giám sát phụ/RT core cho chức năng cần deadline chặt | Đo được yêu cầu Linux chưa đáp ứng và có thiết kế liên động |
| P2.4 | Demand response, load shedding và microgrid/islanding | Có thiết kế điện, grid-forming/protection/synchronization và HIL độc lập |
| P2.5 | Rule engine/extension như Node-RED khi có nhu cầu | Sandbox/quota/ACL; lệnh đi qua control arbitration, không mở transport riêng |

Thuật toán tối ưu chỉ đề xuất kế hoạch/setpoint trong giới hạn an toàn. Ràng buộc PCC, SOC/BMS và thiết bị luôn có quyền ưu tiên.

## 15 Rủi ro và quyết định cần chốt

| Rủi ro hoặc quyết định | Cách xử lý | Thời điểm |
| --- | --- | --- |
| Board thực tế khác TL536 | Hardware JSON Schema/resolver, số cổng theo inventory và update platform riêng; giữ app artifact khi cùng ABI/adapter | G0/G1 |
| BSP khó build lại hoặc thiếu bản vá | Đánh giá source/toolchain/support; chọn baseline production có phương án bảo trì | G0 |
| Peer IPsec chưa xác định | Dùng peer bench, chốt interoperability trước hoàn thiện G4 | G0/G4 |
| LAN nhiều công trình trùng địa chỉ | Quy hoạch subnet theo site; NAT/namespace đặc biệt là scope riêng | G0 |
| Thiết bị không hỗ trợ timeout an toàn | Chọn policy vận hành và liên động phần cứng phù hợp | G0/G3 |
| 37 profile có mức HIL khác nhau | Chọn nhóm ưu tiên và giữ matrix đúng model/firmware | G0/G2 |
| Backend không nhận payload fleet lớn | Chốt batching/contract và thử tải sớm | G2/G5 |
| eMMC không đủ dung lượng/độ bền | Benchmark lượng ghi, retention, quota và tùy chọn storage/PLP | G0/G6 |
| VPN chiếm CPU ảnh hưởng deadline | Benchmark cipher dưới tải tổng hợp; hạn chế throughput hoặc nâng phần cứng nếu cần | G4/G7b |
| Rollback image không tương thích hardware config/database | Cặp software/profile/schema, migration policy và thử rollback có dữ liệu thật | G0/G7a/G7b |
| Hardware file khai sai cổng hoặc compatibility | Schema/semantic/resolver, đối chiếu identity đã provision và maintenance gate | G1/G7a |
| Thiếu boot counter/fallback chịu mất nguồn | Nghiệm thu update platform/bootloader hoặc chỉ công bố recovery mode tương ứng | G0/G7b |
| Đổi mạng từ xa làm mất quản trị | Apply có thời hạn, confirm và recovery bền vững | G4 |
| Thiếu thiết bị/đầu VPN để thử | Theo dõi Chờ ngoại cảnh riêng, không tính thành HIL pass | Mỗi sprint |

## 16 Nguồn tham chiếu

### 16.1 Nguồn nội bộ

- [R1 — Aster README](D:/Project/codex_aster_v2/README.md).
- [Kiến trúc hệ thống](D:/Project/codex_aster_v2/docs/architecture/SYSTEM_ARCHITECTURE.md).
- [Trạng thái dự án Aster](D:/Project/codex_aster_v2/docs/project/session/PROJECT_SESSION.md).
- [Registry profile thực tế](D:/Project/codex_aster_v2/components/edge_monitor/profile_registry.cpp).
- [Kiến trúc điều khiển](D:/Project/codex_aster_v2/docs/control/CONTROL_ARCHITECTURE.md).
- [Aster Control Lab](D:/Project/codex_aster_v2/tools/control_lab/README.md).
- [Đặc tả EVM TL536](<D:/Linux/TL536/TLT536-EVM(Buildroot-2022.05)_V1.3/1-Specification/TLT536-EVM工业评估板规格书.pdf>), bảng phần cứng/phần mềm trang 9–11.

### 16.2 Tài liệu chính thức

- [R2 — Buildroot manual](https://buildroot.org/downloads/manual/manual.html): toolchain, init và BR2_EXTERNAL.
- [R3 — systemd service](https://www.freedesktop.org/software/systemd/man/260/systemd.service.html): readiness, restart và watchdog nếu dùng systemd.
- [R4 — SQLite PRAGMA synchronous](https://www.sqlite.org/pragma.html#pragma_synchronous): durability và trade-off với chế độ đồng bộ.
- [R5 — RAUC integration](https://rauc.readthedocs.io/en/latest/integration.html): bootloader, partition, init và boot confirmation.
- [R6 — strongSwan swanctl](https://docs.strongswan.org/docs/latest/swanctl/swanctl.html): điều khiển daemon qua VICI.
- [R7 — strongSwan route based VPN](https://docs.strongswan.org/docs/latest/features/routeBasedVpn.html): XFRM interface và route/selector.
- [R8 — strongSwan NAT Traversal](https://docs.strongswan.org/docs/latest/features/natTraversal.html): NAT-T và ESP-in-UDP.
- [R9 — strongSwan MOBIKE](https://docs.strongswan.org/docs/latest/features/mobike.html): đổi địa chỉ/interface khi peer hỗ trợ.
- [R10 — strongSwan forwarding and split tunneling](https://docs.strongswan.org/docs/latest/howtos/forwarding.html): forwarding, NAT và route trả về.
- [R11 — strongSwan Linux kernel modules](https://docs.strongswan.org/docs/latest/install/kernelModules.html): điều kiện kernel IPsec.
- [R12 — Linux RS485](https://kernel.org/doc/html/v6.14/driver-api/serial/serial-rs485.html): cấu hình RS485 trong kernel.
- [R13 — RAUC using](https://rauc.readthedocs.io/en/latest/using.html): bundle, API ứng dụng, boot confirmation và slot state.
- [R14 — RAUC advanced security](https://rauc.readthedocs.io/en/latest/advanced.html): khóa phát triển/phát hành, keyring và rotation.
- [R15 — QEMU ARM virt](https://www.qemu.org/docs/master/system/arm/virt.html): board generic, thiết bị và CPU được hỗ trợ.
- [R16 — QEMU Arm system emulator](https://www.qemu.org/docs/master/system/target-arm.html): khác biệt board model và image/kernel tương thích.
- [R17 — QEMU network emulation](https://www.qemu.org/docs/master/system/devices/net.html): nhiều NIC, socket, TAP và user-mode network.
- [R18 — U-Boot QEMU ARM](https://docs.u-boot.org/en/latest/board/emulation/qemu-arm.html): bootloader cho board ảo ARM/ARM64.
- [R19 — U-Boot boot count limit](https://docs.u-boot.org/en/latest/api/bootcount.html): boot-attempt và alternate boot khi cấu hình phù hợp.
- [R20 — RAUC QEMU test environment](https://rauc.readthedocs.io/en/latest/contributing.html): phạm vi dummy slot/mock boot và giới hạn reboot của test helper.

Nguồn web được đối chiếu ngày 22/11/2026. Khi triển khai, dùng tài liệu khớp phiên bản package/kernel đã khóa trong BSP.

## 17 Đối chiếu sản phẩm thị trường và tính năng bổ sung

### 17.1 Phạm vi nghiên cứu

Đối chiếu ngày 22/11/2026, sử dụng tài liệu chính thức của chín hãng: Huawei, SMA, meteocontrol, Solar-Log, Schneider Electric, Siemens, Victron Energy, Advantech và Teltonika Networks. Chọn ba nhóm tham chiếu: logger/PPC năng lượng, EMS/microgrid và gateway/router công nghiệp. Các nhóm phục vụ mục đích khác nhau; bảng dưới dùng để tìm khả năng hữu ích cho sbk-edge-linux, không xếp hạng hiệu năng hay coi mọi sản phẩm là đối thủ tương đương.

Cột tính năng xác nhận chỉ áp dụng sản phẩm/tài liệu được dẫn; tính năng thực tế có thể phụ thuộc model, firmware, license và thiết bị kết nối. Cột đề xuất là đánh giá thiết kế cho sbk-edge-linux. Việc một hãng có chứng nhận hoặc chức năng điện lực không đồng nghĩa sbk-edge-linux được kế thừa chứng nhận đó.

### 17.2 Khả năng được xác nhận ở các hãng

| Hãng và sản phẩm tham chiếu | Tính năng thể hiện trong tài liệu chính thức | Bài học áp dụng cho sbk-edge-linux | Nguồn |
| --- | --- | --- | --- |
| Huawei SmartLogger3000B | Deployment wizard, commissioning qua WLAN; WAN/LAN, nhiều RS485 và I/O DI/DO/AI | Chuẩn hóa trình tự lắp đặt; đưa I/O vào hardware inventory và capability | [Huawei SmartLogger3000B datasheet](https://solar.huawei.com/en-GB/download?p=%2F-%2Fmedia%2FSolar%2Fattachment%2Fpdf%2Feu%2Fdatasheet%2FSmartLogger3000B.pdf) |
| SMA Data Manager M EDMM-10 | Modbus profile người dùng có thể tạo/export; SunSpec TCP/RTU; mô hình system manager cấp trên/cấp dưới | Tách profile dữ liệu thiết bị khỏi binary; có quy trình nhập và kiểm chứng profile | [SMA operating manual, mục 8.5 và 8.6](https://files.sma.de/downloads/EDMM-10-BE-en-27.pdf) |
| meteocontrol blue'Log XC | Điều khiển P/Q tại PCC, Q hoặc cos phi cố định, đường cong Q(V)/Q(P), ramp, mô phỏng phục vụ commissioning | Dự trù mô hình P/Q và capability từ đầu; phát triển bộ kiểm chứng phản ứng tại PCC | [blue'Log XC](https://www.meteocontrol.com/en/products/on-site/bluelog-x-series-xm-xc/bluelog-xc), [Power control workflow](https://help-center.meteocontrol.com/en/blue-log-xm-xc/latest/power-control) |
| Solar-Log Base và WEB Enerest | So sánh inverter theo công suất chuẩn hóa kWp và lệch ở MPPT; ưu tiên/document lệnh feed-in từ nhiều nguồn | Phân tích hiệu suất theo nhóm tương đương; hiển thị nguồn lệnh thắng và lý do | [Solar-Log monitoring](https://www.solar-log.com/en/products-solutions/monitoring-solar-log-web-eneresttm), [Feed-in management](https://www.solar-log.com/en/products-solutions/feed-in-management) |
| Schneider Electric EcoStruxure Microgrid Operation | Topological engine, load sharing, quản lý DER, load shedding, black start và phối hợp relay bảo vệ | Mô hình điện rõ ràng trước điều phối; microgrid là nhánh sản phẩm cần thiết kế điện riêng | [Schneider Microgrid data processing](https://productinfo.se.com/esxp_digital_apps_iec/mg/English/BM_ESXP_DG_Microgrid_IEC_0001122076.xml/%24/ESXP_DG_MG_SD_Processing_0001125595) |
| Siemens Microgrid Solutions | Islanding/blackout detection, black start, tái đồng bộ lưới, quản lý demand và nguồn/lưu trữ | Phân biệt EMS nối lưới với microgrid có chuyển trạng thái và bảo vệ | [Siemens Microgrid Solutions](https://www.siemens.com/en-us/products/russelectric/microgrid-solutions/) |
| Victron GX, VRM và Dynamic ESS | Remote console, cảnh báo tùy chỉnh; lập lịch pin dựa giá điện, dự báo PV/tải và chi phí chu kỳ pin | Cảnh báo có cấu hình; tối ưu kinh tế tính cả hao mòn, có lịch và fallback local | [VRM features](https://www.victronenergy.com/media/pg/VRM_Portal_manual/en/introduction.html), [Dynamic ESS introduction](https://www.victronenergy.com/media/pg/Dynamic_ESS/en/introduction.html) |
| Advantech EdgeLink và EdgeHub | Device template người dùng, OPC UA/BACnet server; dispatch project/config và firmware theo nhóm | Quản lý profile và project có version; thêm connector theo thị trường và job cấu hình fleet | [Device Template](https://learn.advantech.com/EdgeLink/DeviceTemplate/), [OPC UA](https://learn.advantech.com/EdgeLink/protocol/OPC_UA/), [BACnet](https://learn.advantech.com/EdgeLink/protocol/BACnetServer/), [EdgeHub project OTA](https://learn.advantech.com/EdgeHub/Device_Management/EdgeLink/) |
| Teltonika RMS | Theo dõi health/interface/SIM và lưu lượng; cập nhật, cấu hình, backup và quản lý tác vụ nhiều thiết bị | Quan sát chi phí 4G, configuration drift và trạng thái job theo từng gateway | [RMS monitoring](https://wiki.teltonika-networks.com/view/RMS_Management_menu), [RMS actions](https://wiki.teltonika-networks.com/view/RMS_Actions_menu), [RMS feature overview](https://www.teltonika-networks.com/blog/managing-your-fleet-your-way-rms-packages-explained) |

### 17.3 Khoảng trống so với kế hoạch cơ sở

Hardware config đa board, WAN/LAN, IPsec, OTA A/B, store-and-forward, local control, Web, backup/restore và network failover đã có trong kế hoạch cơ sở. Nghiên cứu này bổ sung yêu cầu cụ thể hoặc khả năng mới ở các hàng dưới; không tính lại các chức năng cơ sở như phát hiện mới.

| ID | Khả năng cần bổ sung hoặc làm rõ | Trạng thái trong kế hoạch cơ sở | Ưu tiên và đầu ra |
| --- | --- | --- | --- |
| GAP01 | Commissioning wizard và báo cáo nghiệm thu | OP06 mới mô tả scan/thêm thiết bị | P0 mở rộng trình tự hardware → mạng/giờ → bus → identity → meter role/dấu/CT ratio → topology → shadow → enable control; xuất báo cáo có config/profile hash |
| GAP02 | Device profile dạng dữ liệu | P0 đã chốt contract và PoC gói profile Modbus chỉ đọc qua MX02. | P1 còn nhập/xuất gói, xác thực nguồn phát hành, tích hợp Manager/Runtime, preview Web và hồi quy triển khai. [Ước lượng 9–14 ngày công](docs/development/mx02-read-profile-package-plan.md#ước-lượng-triển-khai-sau-poc). |
| GAP03 | DI/DO/AI/CAN theo hardware config | Có GPIO/relay trong platform và một số interlock; inventory chưa đầy đủ | P0 reserve schema/ownership; P1 adapter theo board, debounce, scale, output safe state, pulse counter và protocol CAN theo nhu cầu |
| GAP04 | Điều khiển Q/PF tại PCC | Chủ yếu P, anti-export và BESS; chưa có epic Q/PF riêng | P0 giữ contract P/Q/capability; P1 setpoint Q/PF sau spike; Q(V)/Q(P) khi công trình yêu cầu |
| GAP05 | Lifecycle cảnh báo | OP02 có journal, debounce và rate limit | P0 thêm ngưỡng/hysteresis/delay, active/cleared/ack, source/quality; P1 escalation, maintenance suppression và notification connector |
| GAP06 | Sơ đồ điện và topology validation | Có multi-zone/binding nhưng chưa có sơ đồ nghiệp vụ rõ | P1 sơ đồ một sợi từ topology canonical, phân biệt PCC/nhánh/PV/PCS/meter, chống cộng trùng |
| GAP07 | Phân tích hiệu suất PV có giải thích | Có history và phát hiện bất thường tổng quát P2 | P1 rule cơ bản: kW/kWp theo nhóm, lệch inverter/MPPT, availability; loại trừ curtailment/stale và nhóm khác điều kiện |
| GAP08 | Quản lý fleet và configuration drift | OTA rollout đã có; chưa có desired/reported config cho nhiều gateway | P0 xuất inventory/version/hash; P1 template có override site, job theo gateway, drift/diff, canary và rollout stop condition |
| GAP09 | Hỗ trợ kỹ thuật có thời hạn | Có VPN, account và diagnostic export | P0 giữ ACL local/VPN; P1 phiên support được cấp quyền, TTL/revoke, audit và quyền đọc mặc định |
| GAP10 | OPC UA và BACnet | Chưa có; northbound hiện MQTT/IEC104/Modbus/HTTP | P1 theo dự án: bắt đầu OPC UA đọc snapshot; BACnet cho tích hợp hệ quản lý tòa nhà; write đi qua Runtime |
| GAP11 | Demand theo cửa sổ và energy ledger | Có Peak Shaving, TOU và history | P1 demand window cấu hình, energy source/quality, battery throughput/loss ước tính; báo cáo đối chiếu dữ liệu meter |
| GAP12 | Tối ưu kinh tế BESS có battery wear/reserve | Dự báo và tối ưu biểu giá đã có P2 | P2 thêm cycle cost, reserve SOC, import/export price và quality/expiry của forecast; luôn có fallback local |
| GAP13 | Demand response, cắt tải và microgrid | Có generator interlock, chưa có state machine islanding | P2 theo thiết kế điện: tải ưu tiên, start/stop generator, grid-forming, relay/synchronization, black start và HIL riêng |
| GAP14 | Extension/rule engine cho ứng dụng riêng | Chưa có runtime extension | P2 khai báo rule bounded hoặc Node-RED có sandbox; dùng intent API, không truy cập trực tiếp bus/output |
| GAP15 | Bảo trì bảo mật theo vòng đời | Có chữ ký OTA, TLS, RBAC và manifest dependency | P0 chuẩn hóa SBOM/version và credential inventory; đánh giá TPM/secure boot theo board; P1 quy trình theo dõi bản vá và rotation ở fleet |

GAP15 là kết luận thiết kế từ việc vận hành Linux/OTA đa board, không phải tuyên bố hãng nào đã đạt một tiêu chuẩn bảo mật cụ thể.

### 17.4 Thiết kế bổ sung quan trọng

#### 17.4.1 Hardware config và device profile là hai lớp khác nhau

`hardware.json` mô tả cổng và tài nguyên của gateway. Device profile mô tả cách đọc thiết bị gắn ngoài: protocol, model/firmware, register block, function code, signedness, word order, scale/unit, invalid sentinel, quality và point mapping. Cấu hình công trình chọn profile rồi bind vào port ID/endpoint.

P1 bắt đầu với profile Modbus chỉ đọc, cú pháp có giới hạn và package có version/hash. Import phải preview và test fixture; profile đã verify không bị overwrite ngầm bằng profile người dùng. Thiết bị có session/variant phức tạp tiếp tục dùng adapter C++. Ghi điều khiển cần handler/capability/readback đã nghiệm thu riêng; không cấp quyền ghi tùy ý chỉ vì file có register address. Profile mới chưa có cloud adapter được xuất qua API generic có schema, không tự gán UUID legacy.

#### 17.4.2 Commissioning là gate trước điều khiển

Wizard dùng HardwareRegistry và ConfigService hiện có, không tạo nguồn topology thứ hai. Kiểm tra ID/endpoint trùng, baudrate/parity, meter role, đơn vị, chiều công suất, CT/PT ratio, công suất định mức và tuổi dữ liệu. Các kiểm tra dấu/ratio cần phép đo tham chiếu hoặc tình huống tải đã biết; không tự suy ra wiring luôn đúng từ một mẫu số liệu.

Scan chỉ đọc và bị giới hạn; thay địa chỉ thiết bị hoặc parameter điện cần thao tác riêng có quyền. Sau cấu hình, chạy shadow và bài test theo topology, lưu config/profile/software hash, thiết bị/firmware và kết quả trước enable control. Khi thay meter, inverter hoặc binding ảnh hưởng an toàn, phần gate liên quan phải được thực hiện lại.

#### 17.4.3 Điều khiển phản kháng và I/O

Thêm Q/PF vào capability model cùng quy ước dấu, đơn vị và semantic theo profile. P/Q cùng chịu giới hạn công suất biểu kiến và capability curve thực tế; ưu tiên P hay Q là policy công trình. Input PCC cần đủ P/Q/V và quality; test setpoint, ramp, readback/effect, saturation và communication loss trước bật. Không bật chức năng chỉ vì có register Q trong tài liệu inverter.

DI/DO/AI bổ sung polarity/range, debounce/filter, quality, timeout và safe state theo board. Output có owner và feedback khi phần cứng hỗ trợ; boot/crash/maintenance phải có hành vi xác định. CAN chỉ là transport, còn BMS/CANopen hoặc protocol hãng là lớp tích hợp riêng. Những chức năng cắt máy cắt, grid-disconnection hoặc E-stop cần thiết kế phần cứng/bảo vệ phù hợp; rule Linux không được mô tả như thiết bị bảo vệ đã chứng nhận.

#### 17.4.4 Cảnh báo và hiệu suất

Cảnh báo là object có ID, source, severity, trạng thái, thời điểm, cause và acknowledgment; acknowledge không tự clear lỗi vật lý. Rule có hysteresis, on/off delay, kiểm tra data quality và suppression theo maintenance window. Notification có retry, quota và chống gửi trùng; credential thông báo không xuất hiện trong diagnostic. Đây là thiết kế chức năng sản phẩm, không thực hiện gửi email/SMS trong công việc lập kế hoạch.

Phân tích PV so sánh thiết bị cùng nhóm định hướng/điều kiện và chuẩn hóa theo công suất cấu hình có nguồn gốc. Không báo underperformance chỉ vì inverter đang bị giới hạn bởi anti-export hoặc dữ liệu thiếu. Chỉ tính chỉ số cần cảm biến bức xạ khi có sensor/metadata phù hợp; kết quả thiếu điều kiện phải là unavailable. Điện năng bị cắt giảm là ước tính nếu không có công suất khả dụng được đo; phải ghi phương pháp và độ tin cậy.

#### 17.4.5 Fleet cấu hình và hỗ trợ kỹ thuật

Gateway xuất reported software/BSP/hardware-profile/schema/config revision/hash và trạng thái chứng thư. Backend quản lý desired configuration, per-site override và diff; mỗi lần apply dùng CAS/revision để tránh ghi đè thay đổi local mới hơn. Template chỉ áp các field được phép; không sao chép hardware identity, VPN private key hoặc Cloud identity giữa gateway. Tách job configuration/project khỏi job system OTA, cùng có audit và rollback phù hợp.

Phiên support qua VPN có đích/role, mục đích, TTL, revoke và audit. Mặc định đọc API/chẩn đoán; quyền điều khiển cần kiểm tra riêng tại Runtime. Hết TTL phải ngắt cả phiên đang mở theo contract, không chỉ ẩn nút hoặc chặn kết nối mới. Giữ một đường quản trị local khi backend support không sẵn sàng.

#### 17.4.6 Demand và tối ưu năng lượng

Phân biệt giới hạn công suất tức thời với demand tính theo cửa sổ có thể cấu hình; 15 hoặc 30 phút chỉ là ví dụ kỹ thuật, không mặc định cách tính hợp đồng điện của công trình. Time alignment, mẫu thiếu, reboot và clock jump phải có policy. Ledger giữ nguồn meter/integration, quality và tính liên tục của import/export/PV/battery; throughput hoặc cycle tương đương là ước tính nếu thiếu counter thiết bị.

Tối ưu kinh tế dùng biểu giá công trình, battery cycle cost/reserve SOC và forecast có hạn dùng. Kế hoạch stale hoặc Cloud mất phải về chiến lược local đã chốt. Không coi tiết kiệm chi phí, chênh lệch meter hoặc số liệu ước tính là kết quả thanh toán khi chưa có phương pháp đối chiếu phù hợp.

### 17.5 Backlog bổ sung từ nghiên cứu

Đợt đề xuất đầu tiên gồm 10 item, 55 SP gợi ý, tương đương khoảng 220 giờ hiệu quả. Các item có loại Spike chỉ kết thúc ở thiết kế/PoC và estimate tiếp theo, không bao gồm toàn bộ tính năng sản phẩm. Phần effort ở đây là tăng thêm so với baseline 49 item; chưa cộng vào 329 SP hoặc khung 28–32 tuần. Cần phân rã và tính lại critical path khi đưa từng item vào sprint; 55 SP không đại diện chi phí của tất cả GAP01–GAP15.

| ID | Loại | Công việc bổ sung và liên kết | Tiêu chí hoàn thành | Vai trò | SP |
| --- | --- | --- | --- | --- | --- |
| MX01 | Story full-stack | Mở rộng OP06 thành commissioning wizard/report, GAP01 | **Đã đóng phần mềm back-end trên Ubuntu VMware (25/12/2026).** Preflight gate (quality `good`, không stale, xác minh đơn vị/dấu, RTT), shadow gate (đủ chu kỳ tốt liên tiếp, reset khi có chu kỳ xấu), `control_enable_eligible()` chỉ khi đủ 3 gate trên cùng `binding_digest`, đổi binding làm preflight/shadow `invalidated`, và báo cáo JSON có `report_sha256` kiểm bằng `verify_commissioning_report_hash`. Đạt Debug/ASan/TSan/Release **6/6** (0 race). Web UI wizard (`FE`/`INT`) và HIL thuộc mốc riêng. [Đặc tả](docs/development/op06-mx01-commissioning.md) · [Bằng chứng](build/evidence/op06-mx01-commissioning-vmware/report.md). Preflight, shadow gate và report có hash; đổi binding làm gate liên quan hết hiệu lực | LX/FE/INT | 8 |
| ~~MX02~~ | Spike/research | Thiết kế engine/package device profile chỉ đọc, GAP02 | [CP3 đạt 10/12/2026](docs/development/mx02-read-profile-package-plan.md#biên-bản-chốt-cp3). Schema/PoC, tương thích v1–v3 và hai ca rollback đạt native và ARM64 QEMU. Ước lượng GAP02 P1 là 9–14 ngày công. | LX/INT | 5 |
| MX03 | Story back-end | Mở rộng PL08/PL09 cho inventory DI/DO/AI/CAN, GAP03 | **Đã đóng phần mềm trên Ubuntu VMware (25/12/2026).** Schema opt-in `hardware-v2.schema.json`, `sbk::edge::io_config` (nạp v1 rỗng + v2 rỗng/có phần tử, xuất JSON capabilities), resolver fail-closed và guard `MKT-T03` (DI debounce/polarity, AI out-of-range không ép 0, DO boot/safe state/timeout, CAN protocol mismatch, chặn mock trong production) đạt Debug/ASan/Release **6/6** `mx03` + **43/43** hồi quy loader v1 (**49/49**). Driver Linux thật (`libgpiod`/IIO/SocketCAN), nối endpoint production và HIL phần cứng thuộc mốc tích hợp board riêng. [Đặc tả](docs/development/mx03-io-inventory.md) · [Bằng chứng](build/evidence/mx03-io-inventory-vmware/report.md). | LX/HW | 5 |
| ~~MX04~~ | Spike/research | Thiết kế Q/PF tại PCC và phối hợp P/Q, GAP04 | **Spike đóng ngày 25/12/2026 trên Ubuntu VMware.** Đã chốt quy ước dấu/đơn vị, rà map `PM5300`/`SG33CX`/`EH12`, đường tròn capability $P^2+Q^2 \le S_{\max}^2$ (`p_priority`/`q_priority`), ramp monotonic, cổng `readback_only` vs `effect_observed`, fallback mất dữ liệu/owner (`MKT-T04`) và PoC C++20 `reactive_pq` trong `libs/control` đạt Debug/ASan/Release **17/17** (4 `mx04` + 13 hồi quy `CT01`/`CT03`). Kế hoạch HIL 4 giai đoạn và ước lượng GAP04 P1 (**10–13 ngày công**) tại [đặc tả](docs/development/mx04-reactive-pq-design.md) · [bằng chứng](build/evidence/mx04-reactive-pq-vmware/report.md). | LX/INT | 5 |
| MX05 | Story full-stack | Mở rộng OP02 bằng alarm lifecycle và rule ngưỡng tối thiểu, GAP05 | **Đã đóng phần mềm trên Ubuntu VMware.** Lifecycle, quyền ACK, lưu bền qua restart, kho đầy và hồi quy OP02/PL10 đạt. Runtime production đọc Modbus TCP, tạo EVN và đã kiểm MX05 qua HTTPS LAN bằng ELF ARM64. Nghiệm thu firmware và dữ liệu thiết bị trên Horus theo mốc riêng. [Lưu bền](build/evidence/mx05-durable-web-vmware/final/receipt.md) · [Launcher production](build/evidence/mx05-production-vmware/report.md) · [EVN và LAN ARM64](build/evidence/mx05-evn-arm64-vmware/report.md). | LX/FE/QA | 8 |
| MX06 | Story back-end | Phân tích PV theo rule cho một nhóm inverter được chọn, GAP07 | **MX06 live LAB CP0–CP2 đạt trên Ubuntu VMware (25/12/2026).** `libs/analytics` thuần C++20, capture opt-in qua `DevicePolling`/`sbk-edge-ipc-lab` và PTY 5 Unit ID SG33CX đạt Debug 8/8, hồi quy polling probe OFF 1/1, ASan/UBSan 7/7, Release smoke 7/7. MPPT thiết bị thật, curtailment production và lưu bền thuộc phạm vi riêng trước khi đóng toàn ID. [Đặc tả](docs/development/mx06-pv-live.md) · [Bằng chứng](build/evidence/mx06-pv-live-vmware/report.md). | LX/INT/QA | 8 |
| ~~MX07~~ | Spike/research | Thiết kế fleet desired/reported, template và config job, GAP08 | **Spike đóng ngày 25/12/2026 trên Ubuntu VMware.** Đã chốt contract `reported`/`desired`, ghép template + per-site override, allowlist section + denylist identity/secret ở mọi độ sâu, drift diff, CAS chống ghi đè sửa đổi local, chặn duplicate/reordered/expired job, rollback và báo cáo idempotent sau reconnect (`MKT-T07`). PoC `sbk::edge::fleet_config` đạt Debug/ASan/Release **4/4**. Ước lượng GAP08 P1: **11–14 ngày công**. [Đặc tả & estimate](docs/development/mx07-fleet-config-design.md) · [Bằng chứng](build/evidence/mx07-fleet-config-vmware/report.md). | LX/NET | 5 |
| MX08 | Spike/research | Đánh giá OPC UA snapshot connector, GAP10 | Chọn stack/license, namespace/quality/certificate, PoC client và đánh giá tải | LX/INT | 3 |
| ~~MX09~~ | Spike/research | Thiết kế demand window và energy ledger, GAP11 | **Spike đóng ngày 25/12/2026 trên Ubuntu VMware.** Đã chốt contract cửa sổ UTC, quy tắc reboot/clock jump/gap/rollover/reset, đối chiếu counter meter PM5300 vs power integration (`MKT-T10`) và PoC C++20 `demand_ledger` trong `libs/analytics` đạt Debug/ASan/Release **13/13** (6 `mx09` + 7 hồi quy `mx06`). Ước lượng GAP11 P1: **8–10 ngày công**. [Đặc tả & estimate](docs/development/mx09-demand-energy-ledger.md) · [Bằng chứng](build/evidence/mx09-demand-ledger-vmware/report.md). | LX/INT | 3 |
| MX10 | Story full-stack | Bổ sung phiên support đọc API có TTL qua VPN, GAP09 | **Đã đóng phần mềm back-end trên Ubuntu VMware (25/12/2026).** Mở rộng `SessionAuthority` (`sbk::edge::web_auth`) với `AccessZone` (`local_lan`/`vpn`/`wan_public`), cấp phiên chỉ từ `admin` tại chỗ, phạm vi chỉ đọc (`read`/`alarm_read`, chặn mọi quyền ghi), TTL cứng chấm dứt phiên đang mở khi hết hạn, revoke tức thời, audit bounded không lộ token và giữ nguyên local access. Đạt Debug/ASan/TSan/Release **4/4** (0 race). Nối HTTP route/Web UI (`FE`) và kiểm đầu cuối trên tunnel VPN thật thuộc bước riêng trước khi đóng toàn ID. [Đặc tả](docs/development/mx10-support-session.md) · [Bằng chứng](build/evidence/mx10-support-session-vmware/report.md). | LX/FE/NET | 5 |

GAP06, GAP12–GAP15 và phần triển khai sau Spike tiếp tục được phân rã theo nhu cầu công trình. P0 cần giữ đường mở rộng trong schema/API cho I/O và P/Q; chỉ đưa chức năng điều khiển mới vào phát hành sau kiểm thử tương ứng.

### 17.6 Kiểm thử tăng thêm khi nhận tính năng

| ID | Hạng mục | Gate nghiệm thu |
| --- | --- | --- |
| MKT-T01 | Commissioning | Trùng địa chỉ, sai dấu/ratio hoặc data stale làm gate fail; config đổi khiến kết quả cũ không còn được dùng để enable control |
| MKT-T02 | Profile dữ liệu | Address/scale/word order/sentinel sai bị golden bắt; file không được thực thi code hoặc cho ghi ngoài capability |
| MKT-T03 | I/O | DI bounce, AI out-of-range, DO polarity/boot state, thiếu adapter và CAN protocol không khớp có hành vi đúng |
| MKT-T04 | Q/PF | Đúng đơn vị/dấu, giới hạn P/Q/S/capability, ramp, input loss và exact readback/effect trên thiết bị được chọn |
| MKT-T05 | Alarm | Threshold chatter, stale data, ack chưa clear, maintenance hết hạn và notification storm có test |
| MKT-T06 | PV analytics | Inverter khác công suất/nhóm, cắt giảm chủ động, mất point và lỗi MPPT giả lập không gây kết luận sai ngoài điều kiện |
| MKT-T07 | Fleet config | Local thay config khi server apply, template sai board/schema, duplicate/reordered job và offline/reconnect có kết quả xác định |
| MKT-T08 | Support session | Hết TTL/revoke ngắt phiên đang dùng; không vượt role, truy cập LAN ngoài ACL hoặc mất đường local |
| MKT-T09 | Industrial connector | Quality/timestamp/namespace/certificate, client chậm và write authorization không làm nghẽn control |
| MKT-T10 | Demand/ledger | Cửa sổ qua reboot/clock jump, mẫu thiếu, counter reset và energy integration được đối chiếu với fixture/meter |

### 17.7 Thứ tự khuyến nghị

Trước tiên hoàn thiện hardware schema có I/O mở rộng, contract device profile/P/Q, commissioning gate/report và alarm lifecycle. Đây là nền để đưa cùng ứng dụng lên nhiều board và giảm lỗi triển khai tại công trình.

Tiếp theo ưu tiên profile dữ liệu chỉ đọc, PV analytics theo rule, fleet config/drift, demand ledger và một connector công nghiệp phù hợp khách hàng đầu tiên. Giữ phần điều khiển phản kháng theo yêu cầu thiết bị/công trình thay vì bật đại trà.

Dự báo/tối ưu kinh tế, Node-RED/extension, islanding/black start và IEC61850/DNP3 là các nhánh cần đầu vào riêng. Microgrid cần grid-forming, bảo vệ và đồng bộ vật lý; extension cần sandbox và quota; giao thức mới cần master đích, stack/license và HIL. Các nhánh này được phát triển sau khi nền local control, dữ liệu và recovery đạt yêu cầu.

## 18 Các quyết định cần đặc tả trước triển khai

Khung tính năng đã bao phủ nền tảng chính. Giai đoạn tiếp theo tập trung chuyển các yêu cầu dưới đây thành contract và gate kiểm thử; phần lớn đã có owner trong backlog, nhưng chưa phải đặc tả chi tiết đã đóng băng.

| ID | Quyết định | Đầu ra phải có | Liên kết |
| --- | --- | --- | --- |
| DEC01 | Phạm vi protocol và compatibility | Matrix southbound/northbound, profile/version, mẫu thiết bị/master và HIL scope; nêu rõ IEC 62056-21 có thuộc release đầu hay không | Mục 6.4, 8.5, DV04/DV05/NB03 |
| DEC02 | Ai giữ quyền điều khiển | Bảng priority/owner/TTL/preemption/cleanup cho Web, Cloud, Modbus, IEC104, lịch và master; protection constraint không bị bypass | Mục 7, 8.5, CT02 |
| DEC03 | Hành vi khi lỗi | Fault matrix cho mất PCC/BMS/bus/mạng/storage/time và process crash; mỗi ca có detection time, action, trạng thái output và recovery gate | CT03/CT04/RL03/RL04 |
| DEC04 | Vòng đời cấu hình và factory reset | Một factory_reset(context) đã triển khai PL06.4 native model; classification/owner, intent/epoch/floor3/recovery. Identity nhà máy giữ; real owner purge và GPIO giữ10s kiểm trên board sau | PL06/OP03/RL09 |
| DEC05 | Factory provisioning và tự kiểm tra | Board identity, hardware/update profile, credential riêng; checklist serial/network/RTC/watchdog/IO, artifact/hash và báo cáo trước xuất xưởng | PL01/PL02/PL08/PL09/RL01 |
| DEC06 | Recovery khi config/kernel hoặc cả hai slot lỗi | Đường local được provision, chế độ chẩn đoán, image/cổng nạp đã thử; không phụ thuộc VPN/Cloud và không tự đổi sang topology khác | Mục 3.4, 13, RL10 |
| DEC07 | Giới hạn sản phẩm và latency | SLA theo board/topology: devices/points/bus/TCP clients, poll age, control latency, storage, power và thermal; đo khi VPN/SCADA/OTA cùng tải | DV02/DV06/RL04 |
| DEC08 | API schema và bộ nghiệm thu tích hợp | JSON Schema/IPC/OpenAPI phù hợp, mapping Golden, simulator/master thật, lỗi protocol và report lặp lại được | PL05/PL07/NB03/MX01 |

Reset cấu hình site không được âm thầm xóa board identity, trust store hoặc credential cần để recovery. Xóa/provision lại secret là quy trình có quyền riêng, được nêu rõ trong factory contract. Khi config lỗi, hệ thống chỉ dùng đường chẩn đoán/recovery đã provision và giữ output theo policy an toàn; không tự mở một dịch vụ quản trị mặc định ra WAN.

Thứ tự chốt: DEC01/DEC02 trước adapter northbound và executor; DEC03/DEC07 trước tuning và công bố capacity; DEC04/DEC05/DEC06 trước sản xuất/OTA; DEC08 đi cùng từng component. Những phần phát sinh scope mới phải được phân rã và cập nhật estimate, giữ riêng baseline với backlog mở rộng.

## 19 Lựa chọn công nghệ lõi

### 19.1 Quyết định và phạm vi

Chọn bộ công nghệ dưới đây cho thiết kế sbk-edge-linux. Mục tiêu là kế thừa logic C++ của Aster, giữ một codebase đa board, phát triển trên Linux/QEMU và kiểm soát được tài nguyên cùng vòng đời dịch vụ.

Ở lượt chọn công nghệ ban đầu chỉ cập nhật tài liệu. Sau đó người dùng đã duyệt G0.1; phần native/config được triển khai và nghiệm thu theo mục 20.8. Các đợt triển khai/PoC ngoài phạm vi đã duyệt vẫn phải trình kế hoạch và chờ xác nhận "duyệt" theo `AGENTS.md`.

### 19.2 Bộ công nghệ được chọn

| Lớp | Công nghệ chọn | Phạm vi và lý do |
| --- | --- | --- |
| Ngôn ngữ backend | C++20 | Core/control, Runtime, Manager, Connector và các agent; tái sử dụng thuật toán/profile, ownership rõ và compile cho nhiều target |
| Build | CMake, Ninja, CMakePresets, pkg-config | Native, QEMU ARM64 và board có preset/toolchain riêng; core không phụ thuộc build system của SDK hãng |
| I/O và timer | Boost.Asio, std::chrono | Socket/timer và điều phối async thuộc platform/service; control deadline dùng steady clock, blocking device IO nằm ở worker có giới hạn; ZeroMQ có owner loop riêng |
| HTTP API | Drogon | Manager phục vụ REST/HTTPS, routing/filter và static Web; có sẵn khả năng WebSocket khi cần cập nhật sự kiện [T1] |
| Web UI | Vue 3, TypeScript, Vite, Vue Router, vue-i18n | Kế thừa frontend Aster; Node chỉ cần ở môi trường build/test, artifact Web được phục vụ trên gateway |
| JSON/config | nlohmann/json và pboettch/json-schema-validator, JSON Schema Draft 7 | Hardware/profile/API JSON qua schema và semantic validator riêng; tách schema dialect khỏi `schema_version` sản phẩm [T2] |
| IPC nội bộ | ZeroMQ/libzmq, cppzmq và Protobuf proto3 | ZeroMQ vận chuyển message qua `ipc://` trên Unix domain socket; Protobuf định nghĩa payload; RPC và snapshot tách pattern, có deadline/ACK/giới hạn ở tầng ứng dụng [T3][T16][T17][T19] |
| Persistence cấu hình | File JSON UTF-8, schema/version và revision | Manager sở hữu commit file/generation nguyên tử, backup/recovery; secret ở file riêng theo ACL; không giữ bản config gốc trong SQLite |
| Persistence dữ liệu | SQLite 3 WAL | Event/audit, outbox và history tổng hợp theo quota/retention; writer theo owner và chạy ngoài control loop [T4] |
| Modbus | libmodbus upstream Linux | Southbound RTU/TCP client và northbound TCP server, bọc bằng RAII/owner/timeout; giữ mapping/profile Aster theo version [T5] |
| IEC104 | lib60870-C với Linux HAL — người dùng đã xác nhận chọn | Northbound server, GI/telemetry/command và archive adapter; kế thừa contract/golden thay vì port ESP32 HAL vào Linux [T6] |
| MQTT | libmosquitto client | MQTT/TLS trong Connector; hỗ trợ callback publish/connection, outbox bền vững vẫn do ứng dụng sở hữu [T7] |
| Mạng Ethernet/Wi-Fi/4G | NetworkManager, ModemManager, wpa_supplicant, D-Bus | Backend mặc định cho net-agent để áp profile và quan sát trạng thái; xác minh module/driver trên target [T8] |
| Bluetooth | BlueZ qua D-Bus | Commissioning khi phần cứng/profile cho phép; tách khỏi loop điều khiển |
| Firewall và routing | nftables, Linux routing/netlink, iproute2 cho công cụ chẩn đoán | Policy WAN/LAN/VPN tập trung; phân quyền route/table giữa backend để không có hai owner |
| IPsec | strongSwan IKEv2, swanctl/VICI, kernel XFRM | Một backend VPN chuẩn; net-agent điều phối lifecycle qua API local có quyền [R6][R7] |
| OTA | RAUC qua UpdateBackend, libcurl cho download | Signed system bundle, inactive install và boot health; downloader/job và maintenance thuộc update-agent [R5][R13] |
| TLS và crypto | OpenSSL 3.5 LTS; libsodium cho password/session primitives | OpenSSL cho TLS/signature/hash theo API chuẩn; libsodium Argon2id cho verifier mật khẩu, token session ngẫu nhiên và RBAC ứng dụng [T9][T10] |
| Hardware Linux | termios/RS485 ioctl, libgpiod, SocketCAN, Linux RTC/watchdog API | Adapter cho UART/GPIO/CAN/RTC/watchdog; hardware config chỉ chọn tài nguyên/adapter đã hỗ trợ |
| Supervisor | systemd cho image dự án quản lý; LifecycleBackend cho init khác | Readiness, restart, watchdog và quyền dịch vụ; giữ dependency systemd ở platform, không đưa vào domain [R3] |
| Thời gian | chrony, Linux RTC, std::chrono::steady_clock | chrony làm NTP backend, RTC cho boot/time validity, monotonic clock cho deadline [T11] |
| Logging và metric | spdlog; Prometheus text exposition qua endpoint quản trị | Log có module/device/job/revision, queue/rotation bounded; metric health, latency, queue và storage có label cardinality giới hạn |
| Kiểm thử | GoogleTest/gMock, CTest, pytest, Playwright | Unit/golden C++, integration/fault/QEMU Python và Web/API end-to-end; dùng lại vector Aster có nguồn gốc |
| Kiểm tra code | clang-format, clang-tidy; ASan/UBSan và TSan ở job phù hợp | Style/static analysis và memory/concurrency checks trên native build; không coi sanitizer host là HIL |
| Lab và image | Linux host, QEMU ARM64 `virt`, Buildroot/BR2_EXTERNAL | Native test nhanh, guest integration và image tái lập; image board có package/config/boot mapping riêng [R2][R15] |

### 19.3 Ranh giới sử dụng

#### Backend và HTTP

Drogon chỉ nằm trong Manager/Web adapter. Runtime/control không có header hay business dependency vào HTTP framework. Controller validate request, kiểm quyền rồi gửi command/config request qua contract; không chạy polling hoặc ghi thiết bị trong request handler. REST là API chính; chỉ bật WebSocket cho luồng thực sự cần và có giới hạn client/rate.

Boost.Asio phục vụ timer và các thao tác socket/async thuộc service sở hữu. Drogon có event loop riêng trong Manager; ZeroMQ có IPC owner loop riêng. Các loop giao tiếp qua mailbox bounded, không điều khiển cùng file descriptor hoặc mutable state và không dùng callback HTTP để chờ RPC đồng bộ. libmodbus/lib60870/libmosquitto được bọc theo lifecycle/threading contract riêng; không giao một context protocol cho nhiều thread cùng thao tác. Network/storage blocking được đưa ra khỏi control deadline path.

Domain dùng C++ types và error/result contract của dự án. JSON/Protobuf/HTTP types được chuyển đổi ở boundary; thư viện parser hoặc callback C không được để exception thoát qua thread/callback boundary ngoài kiểm soát.

#### Hardware JSON và IPC

JSON Schema Draft 7 là dialect P0 vì validator đã chọn hỗ trợ dialect này. Sau structural validation vẫn kiểm semantic như ID trùng, physical resource trùng, subnet/binding, capability và memory budget. Schema `default` không có nghĩa được tự thay thế file hardware lỗi; quy trình apply vẫn tuân theo mục 3.4.

Protobuf dùng cho payload IPC; field number/type/semantic đã phát hành được quản lý tương thích, tag xóa phải reserve. Khóa phiên bản `protoc` và C++ runtime cùng build. ZeroMQ cung cấp message boundary nên không tự thêm lớp framing length-prefix của Unix stream socket. Adapter giới hạn kích thước message, số part, số peer, queue và parser; kiểm quyền endpoint, deadline và backpressure. Contract pattern/reconnect ở mục 19.7. Chuyển JSON qua Protobuf không được làm mất dữ liệu unknown cần preserve trong flow read-modify-write.

#### Persistence

Manager sở hữu file cấu hình/generation và history/event/audit database; Connector sở hữu outbox database. Cấu hình gốc không lưu trong SQLite. Config commit/recovery journal và reset intent là file thuộc owner Manager; audit trong DB có thể là projection có định danh để reconcile, không trở thành nguồn cấu hình thứ hai. Mỗi database có một writer owner và checkpoint policy; reader lấy snapshot hoặc truy vấn có giới hạn. Cấu hình commit bền vững trước publish revision, runtime không chờ history writer để ra quyết định.

History SQLite được partition theo thời gian khi cần, batch ghi, aggregate và retention/quota. Định dạng raw archive bổ sung chỉ chọn sau benchmark và không tạo database nguồn song song cho cùng cấu hình. Dùng backup API/checkpoint policy phù hợp, không copy riêng file `.db` đang WAL rồi coi là backup hoàn chỉnh.

Baseline SQLite chọn bản đã vá WAL-reset, ưu tiên từ 3.51.3 trở lên hoặc bản có backport được xác minh. Trang SQLite chính thức ghi bản vá có trong 3.51.3, 3.44.6 và 3.50.7; không dùng mặc định thư viện cũ từ BSP mà bỏ qua kiểm tra này [T4]. Chế độ synchronous cho dữ liệu quan trọng và ngân sách checkpoint vẫn được thử mất nguồn trên target.

#### Protocol

libmodbus dùng backend Linux; RTU owner serialize giao dịch, TCP connection/worker có giới hạn. Northbound profile mã hóa dữ liệu từ snapshot, không mirror mutable register state làm nguồn điều khiển thứ hai.

Người dùng đã xác nhận chọn lib60870-C. Dùng Linux HAL/upstream được khóa phiên bản, giữ profile SolarBK/EVN trong tầng ứng dụng. Source ESP32 ghi nhận commercial license hiện có; đối chiếu phạm vi hợp đồng với sản phẩm Linux trong hồ sơ phát hành. Library upstream cung cấp GPL/commercial licensing; không suy ra license ESP32 tự động bao phủ mọi bản Linux [T6].

libmosquitto là client trong sản phẩm, Mosquitto broker chỉ là peer lab nếu không có yêu cầu broker local. MQTT 3.1.1 là baseline tương thích backend hiện tại; đổi lên MQTT 5 cần contract riêng. Giữ topic/payload/QoS theo profile server; không đồng nhất callback publish của mọi QoS với việc backend đã lưu dữ liệu. Outbox checkpoint theo receipt/PUBACK cần thiết của contract, không có hai tầng persistence cạnh tranh ownership.

#### Mạng thời gian và OTA

NetworkManager sở hữu link/profile, DHCP/DNS và route thuộc connection của nó; ModemManager làm việc với modem được hỗ trợ, wpa_supplicant do backend điều phối. net-agent sở hữu policy sản phẩm và vùng route/firewall dành riêng; strongSwan sở hữu IKE/SA/XFRM. Chốt auto-install route/table ID để các thành phần không ghi đè lẫn nhau. Cấu hình desired chỉ có owner Manager; config/backend OS là kết quả apply hoặc reported state.

Backend mạng mặc định có thể được thay bằng adapter đáp ứng cùng contract nếu image của board khác. Tương tự, systemd là lựa chọn image mới, không trở thành điều kiện có mặt trong control core hoặc yêu cầu phải sửa init của mọi BSP ngay từ đầu.

chrony là owner NTP mặc định. Clock coordinator chốt authority RTC/NTP/SCADA và quyền áp dụng time-sync, báo trạng thái hợp lệ/không hợp lệ; không để nhiều daemon/handler tự chỉnh clock độc lập. Control TTL và deadline vẫn dùng steady clock.

RAUC là backend system OTA được chọn; UpdateBackend giữ abstraction cho lab và board. Thiết kế dùng libcurl để tải toàn gói HTTPS vào staging với quota, deadline, định danh và TLS verification. Tải bị ngắt thì dọn gói dở và lần sau tải lại từ byte 0. Backend RAUC kiểm chữ ký/compatible cùng preflight semantic của sản phẩm; updater không tự viết lại engine ghi partition. QEMU và từng board có boot/layout config riêng, không dùng bundle lab để cập nhật board.

OpenSSL chọn dòng 3.5 LTS, khóa patch được hỗ trợ tại thời điểm build; dự án OpenSSL công bố hỗ trợ dòng này đến 08/04/2030 [T9]. Không bật PQC/cipher hoặc đổi proposal IPsec chỉ vì thư viện có tính năng mới; handshake phải khớp peer và policy đã nghiệm thu. Tham số Argon2id được đo theo RAM/time budget, giới hạn login concurrency để không ảnh hưởng control.

### 19.4 Build dependency và phiên bản

P0 quản lý dependency bằng manifest/pin/hash của source/package, CMake package/pkg-config và recipe của image. Buildroot/BR2_EXTERNAL sở hữu package/patch/runtime library trong image tự quản; khi dùng sysroot BSP, xác minh version/security fix và bổ sung recipe riêng nếu cần. Một dependency trong một image phải có owner/version/link strategy rõ, tránh đóng gói hai bản ngoài kiểm soát.

Native host, guest QEMU và target đều ghi dependency/toolchain manifest. Không dùng dependency `latest` hoặc tự download lúc service chạy. Không giả định package có sẵn trong BSP chỉ vì upstream hỗ trợ Linux/ARM.

Chốt công nghệ ở lượt này; minor/patch cụ thể được khóa trong đợt triển khai đã được duyệt sau khi kiểm compile/link, ABI và license. Hai baseline có điều kiện rõ ngay là OpenSSL 3.5 LTS và SQLite có bản vá WAL-reset. Đây chưa là chứng nhận tổ hợp phiên bản đã build/pass trên TL536.

### 19.5 Thứ tự đưa công nghệ vào dự án

1. CMake/Ninja/native preset, GoogleTest/CTest, spdlog và core types; giữ các module nhỏ có thể build độc lập.
2. nlohmann/json, JSON Schema validator, hardware profile fixture và mock/real adapter contract.
3. Boost.Asio, ZeroMQ/cppzmq/Protobuf, service lifecycle, Config owner file JSON/revision/atomic commit và API Drogon tối thiểu; SQLite cho history/event/audit/outbox triển khai theo owner và workload riêng. Kiểm owner loop, reconnect, deadline và queue trước khi nối đường điều khiển.
4. Vue UI kế thừa, simulator, libmodbus/lib60870/libmosquitto cùng golden/integration test.
5. Image QEMU, systemd/network backend, IPsec, update-agent/libcurl/RAUC và boot A/B lab.
6. Target presets, platform adapter và HIL/OTA của board thật; khóa version sau các gate phù hợp.

Mỗi đợt triển khai phải có kế hoạch code riêng nêu file/component, compatibility, test và phạm vi, rồi chờ người dùng "duyệt". Các bảng lựa chọn trên không tự là phê duyệt sửa code, tạo generated schema hoặc sửa build/dependency config.

### 19.6 Đối chiếu framework HTTP

Đánh giá cho API quản trị gateway, cấu hình, chẩn đoán và Web UI Vue; không lấy throughput HTTP thuần làm tiêu chí quyết định. Chưa có benchmark cùng workload trên host/QEMU/board, nên chưa kết luận ứng viên nào tốn ít RAM hơn hoặc có latency tốt hơn trên sản phẩm này.

| Ứng viên | Điểm phù hợp | Chi phí và giới hạn cần cân nhắc | Quyết định cho sbk-edge-linux |
| --- | --- | --- | --- |
| Drogon | Async HTTP, routing/filter, HTTPS, session và WebSocket có sẵn [T1] | Event loop Trantor riêng; cần kiểm giới hạn body/upload/client và lifecycle cùng IPC; ORM không cần cho lựa chọn SQLite owner hiện tại | Giữ làm mặc định: đủ thành phần cho Manager và hạn chế phần hạ tầng Web phải tự xây |
| Oat++ | DTO/object mapping và module sinh tài liệu OpenAPI/Swagger từ API controller [T13] | DTO/macro và object model riêng cần chuyển đổi ở boundary; vẫn cần semantic validation, quyền và transaction của sản phẩm | Ứng viên thay thế ưu tiên nếu sinh OpenAPI từ endpoint là tiêu chí cao nhất |
| Crow | Microframework có routing kiểu Flask, middleware, TLS và WebSocket [T14] | Cần đánh giá phần session, chuẩn hóa lỗi, contract API và cấu hình bảo mật theo workload của dự án | Phù hợp nếu ưu tiên API nhỏ với routing đơn giản; chưa có bằng chứng cần đổi từ Drogon |
| Boost.Beast | HTTP/WebSocket tầng thấp theo mô hình Boost.Asio [T15] | Không phải Web framework hoàn chỉnh; dự án phải bổ sung router, middleware và lifecycle HTTP ở tầng cao hơn | Phù hợp khi chủ động xây Web stack trên Asio; chi phí này chưa mang lại lợi ích cần thiết cho bản đầu |

Khuyến nghị giữ Drogon và giữ HTTP adapter độc lập với domain. Nếu cần quyết định lại, kế hoạch PoC phải được duyệt riêng, chạy cùng tập endpoint TLS/auth/config/upload và client chậm; so sánh RSS, CPU, latency p95/p99, thời gian build, dependency và độ phức tạp triển khai. Các framework không thay thế validation, RBAC hay arbitration của Runtime.

### 19.7 Thiết kế IPC với ZeroMQ

Chọn `libzmq` cùng binding C++ header-only `cppzmq`, payload Protobuf. Đây là thay đổi lựa chọn transport so với thiết kế tự viết framing Unix socket ở phiên bản 0.8; schema nghiệp vụ và ownership giữ nguyên. Chỉ dùng API ổn định cần cho ROUTER/DEALER/PUB/SUB, không phụ thuộc socket type draft. Backend P0 là `ipc://` trên Linux host, QEMU và board; không cần message broker trung tâm [T16][T17][T19].

Quyết định ngày 26/11/2026 giữ ZeroMQ + CURVE và Protobuf cho IPC giữa các service trên cùng một board. NT02 N1 dùng transport Manager IPC của PL06. Runtime tiếp tục dùng RPC query và PUB/SUB trạng thái.

| Luồng | Pattern và owner | Contract ứng dụng |
| --- | --- | --- |
| Query/config/control/job | Client DEALER đến ROUTER của service sở hữu | Request/reply bất đồng bộ, correlation ID, deadline, trạng thái rõ; mỗi client chỉ nối đúng owner, không load-balance lệnh thiết bị sang owner khác |
| Snapshot/trạng thái phục vụ UI và consumer chấp nhận mất bản trung gian | Runtime hoặc owner PUB, consumer SUB | Có publisher epoch, generation, sequence và age/quality; bootstrap/resync qua RPC, định kỳ đối chiếu để phát hiện cả trường hợp ngừng nhận |
| Audit/event/history/outbox cần bảo đảm ghi nhận | RPC tới writer owner, ACK theo mức commit đã công bố | Quota và retry có giới hạn, dùng ID/cursor để chống trùng; không lấy PUB/SUB làm đường ghi nhận duy nhất |

Các quy định thiết kế:

1. Mỗi process có context ZeroMQ riêng, IPC owner thread sở hữu các socket của nó. Những socket ROUTER/DEALER/PUB/SUB đã chọn không được gọi từ nhiều thread. Core/control trao đổi qua mailbox bounded; RPC handler không trực tiếp chờ thiết bị hoặc database [T17].
2. Endpoint nằm trong thư mục riêng dưới `/run/sbk-edge`, có owner và quyền filesystem theo service. Một endpoint có đúng một bind owner, được supervisor bảo đảm single instance; không dựa vào việc bind IPC sẽ luôn từ chối owner thứ hai. Không mở ZeroMQ TCP ra WAN/LAN trong P0. Routing ID và trường actor trong payload không tự là bằng chứng xác thực; endpoint đặc quyền phải kiểm danh tính/quyền peer ở boundary [T19].
3. Mỗi request có protocol version, request/command ID, nguồn được xác minh, hardware/config generation và deadline. Deadline monotonic giữa process phải có contract cùng host/boot ID; đổi boot/epoch phải hủy request cũ. Runtime kiểm thời hạn và revision ngay trước dispatch, kể cả message nằm trong queue ZeroMQ khi peer reconnect.
4. Phản hồi phân biệt accepted, dispatched, readback-verified và effect-observed. `send()` thành công chỉ thể hiện message đã được queue, không chứng minh peer nhận hoặc thiết bị áp dụng. Timeout sau dispatch phải thể hiện kết quả chưa xác định và cho truy vấn/reconcile; không tự phát lại lệnh chỉ vì mất reply [T20].
5. Query và thao tác idempotent có retry bounded trong deadline. Control có dedup theo command ID và trạng thái, nhưng không hứa exactly-once khi crash/mất nguồn. Sau restart/reconnect không replay lệnh control cũ; recovery đọc trạng thái và tạo quyết định mới còn hiệu lực theo arbitration.
6. PUB/SUB có thể mất message khi chưa có subscriber hoặc subscriber chậm. Consumer bootstrap/resync bằng snapshot có sequence/generation; khi thiếu dữ liệu và chưa resync phải báo stale/unavailable. Config commit/apply ACK, control và audit bền vững không dựa duy nhất vào PUB/SUB [T17].
7. Đặt HWM khác 0, hard limit payload/multipart, giới hạn peer và queue ứng dụng theo memory budget. RPC dùng send không chặn, `ROUTER_MANDATORY=1`, `IMMEDIATE=1` cho DEALER, xử lý EAGAIN/EHOSTUNREACH, timeout và linger hữu hạn. Các tùy chọn này giảm queue/drop ngoài ý muốn; ACK/deadline vẫn thuộc ứng dụng [T18].
8. ZeroMQ là IPC nội bộ; MQTT cloud vẫn dùng libmosquitto. File JSON/generation lưu cấu hình, SQLite lưu history/event/audit/outbox theo owner; ZeroMQ không được coi là durable queue. Snapshot đến Connector vẫn phải kiểm age/quality trước encode Modbus/IEC104; mất IPC không được biến dữ liệu cũ thành GOOD.

Gate nghiệm thu PL05 bổ sung: client khởi động trước server, kill/restart từng owner, reply mất sau dispatch, duplicate/expired request, đổi generation/boot epoch, subscriber khởi động muộn, queue đầy, payload/multipart quá giới hạn và peer không có quyền. Đo RAM/CPU/latency dưới tải cùng protocol; Runtime phải giữ control deadline khi Manager/Connector chậm hoặc restart. Đây là yêu cầu kiểm thử, chưa có PoC hoặc kết quả đo. Không cộng thêm story point ở lượt chọn thư viện này; rà lại effort PL05 khi kế hoạch triển khai cụ thể được lập.

### 19.8 Tài liệu công nghệ được đối chiếu

- [T1 — Drogon upstream](https://github.com/drogonframework/drogon): routing/filter, HTTPS, WebSocket, ARM và lifecycle HTTP.
- [T2 — JSON Schema validator](https://github.com/pboettch/json-schema-validator): nlohmann/json và JSON Schema Draft 7.
- [T3 — Protobuf proto3 guide](https://protobuf.dev/programming-guides/proto3/): schema, compatibility, field presence và unknown fields.
- [T4 — SQLite WAL](https://www.sqlite.org/wal.html): concurrency/checkpoint, giới hạn và bản vá WAL-reset.
- [T5 — libmodbus](https://libmodbus.org/): library Modbus Linux/RTU/TCP và tài liệu API.
- [T6 — lib60870-C upstream](https://github.com/mz-automation/lib60870): Linux support và lựa chọn license; [provenance Aster](D:/Project/codex_aster_v2/components/lib60870/UPSTREAM.md) ghi nhận license hiện có.
- [T7 — libmosquitto API](https://mosquitto.org/api/): protocol/TLS/publish/connection callbacks.
- [T8 — NetworkManager API](https://www.networkmanager.dev/docs/api/latest/): connection profiles, D-Bus và backend quản lý mạng.
- [T9 — OpenSSL 3.5 LTS](https://openssl-library.org/post/2025-04-08-openssl-35-final-release/): dòng LTS và thời hạn hỗ trợ.
- [T10 — libsodium password hashing](https://doc.libsodium.org/password_hashing/default_phf): password verifier và Argon2id.
- [T11 — chrony](https://chrony-project.org/): NTP backend và đồng bộ clock.
- [T12 — Boost.Asio overview](https://www.boost.org/doc/libs/latest/doc/html/boost_asio/overview.html): socket/timer/serial/Unix socket và mô hình async.
- [T13 — Oat++ DTO](https://oatpp.io/docs/components/dto/) và [oatpp-swagger](https://oatpp.io/docs/modules/oatpp-swagger/): object mapping và tài liệu OpenAPI/Swagger.
- [T14 — Crow](https://crowcpp.org/master/): routing, middleware, TLS và WebSocket.
- [T15 — Boost.Beast introduction](https://www.boost.org/doc/libs/latest/libs/beast/doc/html/beast/introduction.html): HTTP/WebSocket tầng thấp trên Asio.
- [T16 — ZeroMQ C++](https://zeromq.org/languages/cplusplus/): cppzmq và libzmq.
- [T17 — ZeroMQ socket](https://libzmq.readthedocs.io/en/latest/zmq_socket.html): message boundary, threading và các pattern.
- [T18 — ZeroMQ socket options](https://libzmq.readthedocs.io/en/latest/zmq_setsockopt.html): HWM, IMMEDIATE, ROUTER_MANDATORY và linger.
- [T19 — ZeroMQ IPC](https://libzmq.readthedocs.io/en/latest/zmq_ipc.html): Unix domain socket, endpoint và bind owner.
- [T20 — ZeroMQ send](https://libzmq.readthedocs.io/en/latest/zmq_send.html): queueing và ý nghĩa kết quả send.

Nguồn T1–T12 được đối chiếu ngày 22/11/2026; so sánh HTTP, ZeroMQ và xác nhận lựa chọn lib60870-C được bổ sung ngày 23/11/2026. Những công nghệ này được lựa chọn cho thiết kế; bằng chứng build/test và performance được bổ sung khi thực hiện kế hoạch đã duyệt.

## 20 Đợt triển khai tiếp theo G0.1

### 20.1 Trạng thái và mục tiêu

Trạng thái: Người dùng đã xác nhận "duyệt" ngày 23/11/2026. Đã triển khai và kiểm thử phần native G0.1; evidence ở mục 20.8. Phần này cụ thể hóa bước đầu của G0, liên quan PL03, phần native của PL04, nền CI của PL07 và phần schema/validation của PL08; chưa coi các story đó đã hoàn tất toàn bộ.

Mục tiêu: có bản chạy đầu tiên trên Linux, đọc và kiểm tra hardware config, xuất inventory theo danh sách và báo lỗi có cấu trúc. Cùng executable xử lý được profile 1/2/3 RS485 và 1/2/4 Ethernet mà không sửa code hay build lại. Đây là kiểm chứng config và nền build; khả năng resolve/mở phần cứng thật được nghiệm thu ở các đợt sau.

### 20.2 Môi trường hiện tại và chuẩn bị

Khảo sát ban đầu ngày 23/11/2026: máy phát triển chạy Windows; WSL chưa có distribution, Docker Linux engine chưa kết nối được và CMake/g++ trên PATH thuộc MSYS. Trong G0.1 đã cài Ubuntu 24.04 LTS trên WSL2 và toolchain Linux; phiên bản/kết quả thực tế ở mục 20.8 và báo cáo nghiệm thu.

Đề xuất chuẩn bị Ubuntu 24.04 LTS trên WSL2, dùng toolchain C++20, CMake/Ninja và các dependency tối thiểu của đợt này. Ubuntu có hướng dẫn cài bản này trong [tài liệu WSL chính thức](https://ubuntu.com/wsl/docs/stable/howto/install-ubuntu-wsl2/); đối chiếu lệnh cài với [Microsoft WSL](https://learn.microsoft.com/en-us/windows/wsl/basic-commands). Đây là lựa chọn môi trường phát triển, không quyết định distro/rootfs của board sản phẩm.

Phạm vi trình duyệt G0.1 gồm chuẩn bị một distro WSL2 và toolchain bên trong distro. Nếu Windows cần khởi động lại hoặc bước thiết lập cần thao tác tương tác của người dùng, báo rõ bước đó để người dùng chọn thời điểm thực hiện. Source hiện tại vẫn ở repository này; build/dependency cache đặt trong thư mục build riêng và được loại khỏi Git. Ghi version thực tế sau khi cài, tách bằng chứng Linux khỏi build MSYS/Windows.

### 20.3 Các bước và đầu ra

| Bước | Công việc | Đầu ra và điều kiện đạt |
| --- | --- | --- |
| 1 | Chuẩn bị Linux host và kiểm compiler/toolchain | Chạy được chương trình C++20 thử trong build workspace; ghi version, kiến trúc và lệnh build |
| 2 | Ghi baseline Aster ESP32 bằng khảo sát chỉ đọc | Revision/hash nguồn, ma trận phần kế thừa và các contract cần bảo toàn; không sửa repo tham chiếu |
| 3 | Tạo CMake project, module boundary, dependency pin và logging tối thiểu | Native Debug/Release build; dependency có version/hash; core không include ESP-IDF hoặc SDK hãng |
| 4 | Định nghĩa hardware schema v1, kiểu inventory và loader/validator | Tách structural/semantic validation, giới hạn đầu vào, ID ổn định và collection; bám ví dụ mục 3.4, ghi rõ phần chưa resolve tài nguyên OS |
| 5 | Tạo entrypoint kiểm cấu hình và profile lab | Dùng `--hardware-config` để chọn file, chế độ validation xuất inventory/diagnostic và exit code xác định; không mở UART hoặc đổi cấu hình mạng |
| 6 | Kiểm thử hành vi và CI Linux | Test positive/negative, cùng binary qua ma trận profile; workflow build/CTest và hướng dẫn chạy lại |

Hardware profile mô tả tài nguyên. WAN/LAN vẫn thuộc cấu hình công trình theo mục 3.4; đợt này chưa chuyển role, địa chỉ IP hoặc secret vào hardware config. Các profile lab là fixture validation có nhãn rõ, không được sử dụng như bằng chứng board thật hoặc fallback khi config vận hành hỏng.

### 20.4 Phạm vi file và component được trình duyệt

Các đường dẫn dưới đây là phạm vi file/component G0.1 đã được duyệt và triển khai trong `D:\Project\code_linux_v2`. Khung thư mục/README ở mục 20.7; source/build/schema/test được tạo sau xác nhận duyệt:

| Nhóm | Phạm vi dự kiến |
| --- | --- |
| Build/dependency | `CMakeLists.txt`, `CMakePresets.json`, `cmake/Dependencies.cmake`, `dependencies.lock.json`, `.gitignore` |
| Core/config | `libs/domain/`, `libs/config/` cùng CMake module; kiểu ID/inventory/error, loader và schema/semantic validator; nlohmann/json, JSON Schema validator và spdlog theo mục 19 |
| Entrypoint | `apps/runtime/main.cpp` và CMake module; CLI validation, chẩn đoán và exit code; chưa phải daemon polling/control hoàn chỉnh |
| Schema/fixture | `schemas/hardware.schema.json`, `configs/lab/` với profile validation 1/2/3 RS485, 1/2/4 Ethernet và fixture lỗi |
| Kiểm thử | `tests/CMakeLists.txt`, `tests/unit/config/`, `tests/fixtures/`, `tests/config_cli_test.py`; GoogleTest/CTest và Python standard library cho CLI |
| CI/tài liệu | `.github/workflows/native.yml`, `README.md`, phần baseline/trạng thái/evidence trong kế hoạch này |

Phạm vi triển khai này tập trung vào loader và validation. Resolver phần cứng thật/HardwareRegistry runtime, IPC ZeroMQ, SQLite transaction, HTTP/UI, driver protocol, cấu hình VPN và engine OTA nằm trong các đợt kế tiếp. Khi thiết kế schema cần khả năng mở rộng cho chúng, vẫn phải phân biệt trường đã được hỗ trợ với phần dự trù; không nhận config chưa hỗ trợ rồi báo hệ thống sẵn sàng.

### 20.5 Tương thích và kiểm thử nghiệm thu

Repository hiện chưa có runtime config hoặc dữ liệu sản phẩm, nên không có migration deployed data trong đợt này. Định nghĩa schema v1 cùng chính sách version/unknown field; thay đổi so với ví dụ mục 3.4 phải cập nhật tài liệu. Không chỉnh mapping/register/IOA hay contract của Aster ESP32.

Gate nghiệm thu:

- Linux Debug/Release build và CTest thành công; kết quả ghi rõ toolchain và môi trường, không suy ra QEMU/target pass.
- Cùng executable chạy các fixture 1/2/3 RS485 và 1/2/4 Ethernet; không cần sửa hoặc rebuild để đổi inventory. Đảo thứ tự collection vẫn giữ cùng identity theo port ID.
- Từ chối JSON sai, thiếu trường bắt buộc, schema version không hỗ trợ, ID/physical selector trùng, adapter không hỗ trợ, input quá lớn và resource limit không hợp lệ. Lỗi có vị trí/nguyên nhân và exit code thất bại.
- Chế độ validation phân biệt rõ config hợp lệ với tài nguyên OS đã được resolve; không báo required resource hiện hữu chỉ dựa vào chuỗi device path trong file.
- Test tập trung vào các hành vi trên và giới hạn thực tế; không bổ sung test chỉ để kiểm scaffold hoặc lặp lại cấu trúc code.
- CI job thực sự chạy chỉ được ghi nhận sau khi có run/result; workflow mới tạo hoặc chạy CTest local không đồng nghĩa GitHub CI đã pass.

### 20.6 Thứ tự sau G0.1

1. G0.2: mock resource resolver, HardwareRegistry immutable và lifecycle theo mục 23. G0.3 tiếp theo triển khai PoC ZeroMQ/cppzmq/Protobuf theo gate mục 19.7.
2. Config owner file JSON với revision/atomic commit/recovery; Drogon API tối thiểu và consumer snapshot; áp dụng các boundary đã thống nhất. Định hướng file config được cập nhật theo yêu cầu ngày 24/11/2026.
3. Modbus simulator qua transport production, polling và Web; sau đó IEC104/lib60870-C, Modbus northbound và MQTT theo contract đã đặc tả.
4. QEMU ARM64 smoke/integration, rồi network/IPsec backend và OTA test backend/boot A/B theo các gate riêng. Đặc tả UpdateBackend và policy maintenance được viết sớm trong G0/G1, không chờ đến khi hoàn thiện chức năng nghiệp vụ.
5. Khi target sẵn sàng, cross-build, resolver/driver thật, HIL và OTA board; cùng codebase và scenario.

G0.1 đã được duyệt trước khi cài môi trường và sửa các file nguồn/build/schema/test kể trên. Kết quả native ở mục 20.8; chưa commit/push thay đổi G0.1 hoặc chạy workflow trên GitHub trong lần bàn giao này.

### 20.7 Khung thư mục chuẩn đã dựng

Theo yêu cầu bổ sung của người dùng ngày 23/11/2026, đã tạo thư mục và README cho các dịch vụ, thư viện, platform Linux/mock, profile board/QEMU, config/schema, Web, build/packaging, kiểm thử, công cụ và tài liệu. Cấu trúc được trình bày ở mục 9.2 và [hướng dẫn repository layout](docs/development/repository-layout.md).

Riêng bước dựng khung ban đầu chỉ thay đổi cấu trúc/tài liệu, chưa tạo source hoặc cài môi trường ở thời điểm đó. README giữ thư mục trong Git và nêu rõ phần dự kiến triển khai. Sau khi người dùng duyệt, G0.1 được thực hiện theo mục 20.8; `AGENTS.md` vẫn giữ nguyên.

Kiểm tra bàn giao: đối chiếu các thư mục với cây đã công bố, liên kết tài liệu nội bộ và phạm vi file thay đổi. Chưa có kết quả runtime/native/CI/QEMU/HIL từ việc dựng khung này.

### 20.8 Kết quả triển khai và nghiệm thu native G0.1

Đây là kết quả lần nghiệm thu G0.1 trước đợt đổi tên. [Báo cáo G0.1 gốc](docs/releases/g0.1-native.md) giữ nguyên tên/checksum artifact cũ; tên chính thức và evidence build sau đổi tên ở mục 22 cùng [báo cáo đổi tên](docs/releases/g0.1-rename.md).

Ngày 23/11/2026 đã triển khai C++20/CMake/Ninja, lock SHA-256 cho nlohmann/json 3.12.0, json-schema-validator 2.4.0, spdlog 1.17.0 và GoogleTest 1.18.0; tạo domain inventory/diagnostic, loader/validator, schema v1 nhúng vào binary, lab/negative fixtures, CLI và workflow native CI. Baseline ESP32 được khảo sát chỉ đọc theo revision `4d4b3d4b53491dc4832737ed5e28c90ff2938316` và hash từng file; không sửa repo tham chiếu.

| Hạng mục | Kết quả thực tế |
| --- | --- |
| Linux host | Ubuntu 24.04 LTS / WSL2 x86_64; GCC/G++ 13.3.0, CMake 3.28.3, Ninja 1.11.1, Python 3.12.3 |
| Debug / Release / ASan-UBSan | Mỗi preset 46/46 mục CTest pass; 45 unit test và một nhóm CLI có 7 tình huống |
| Ma trận config | Cùng binary nhận 1/2/3 RS485 và 1/2/4 Ethernet; zero-port không tự tạo default; đảo collection không đổi ID binding |
| Negative/guard | JSON/UTF-8/trùng key, version/schema/adapter/binding, ID/selector trùng, path và resource/input limit được kiểm |
| Readiness | Output luôn `validation_scope=configuration_only`, `resources_verified=false`, `ready_for_control=false`; không mở device hoặc thay mạng |
| Native staging | Binary đã strip 1.035.784 byte cùng 3 dependency license notices; không có source ứng dụng/debug section; chạy CLI với UID 65534 đạt |
| CI / QEMU / target | Workflow đã tạo nhưng chưa hosted run; chưa chạy QEMU hoặc HIL/board |

Hướng dẫn: [build/test Linux](docs/development/linux-build.md), [hardware config v1](docs/development/hardware-config-v1.md), [baseline ESP32](docs/development/aster-baseline.md), [evidence/checksum](docs/releases/g0.1-native.md). Manifest và log cục bộ ở `build/evidence/g0.1-native-manifest.json` và `build/<preset>/ctest-final.log`, được ignore khỏi Git. Source G0.1 còn chưa commit tại thời điểm ghi evidence; manifest có hash nội dung thay vì gắn nhầm implementation mới với base commit cũ.

Chưa hoàn tất phần golden/HIL của PL03, lifecycle/target của PL04, hosted CI/release pipeline của PL07 hoặc actual resource resolution. Schema G0.1 nhận DI/DO/AI/CAN rỗng, nhận diện adapter declaration nhưng không chứng minh driver/backend hiện hữu. Các phần này không được công bố là sản phẩm production; bước đề xuất sau là G0.2 theo mục 20.6, cần kế hoạch/duyệt riêng cho phần source ngoài G0.1.

## 21 Bảo vệ mã nguồn và deploy production

### 21.1 Nguyên tắc và threat model

Board sản phẩm dự kiến chạy binary C++/runtime library và Web artifact, không cần repo Git, source nghiệp vụ hoặc toolchain. Debug symbols giữ riêng theo build ID; strip giảm thông tin debug, không mã hóa hoặc ngăn reverse engineering. Web JavaScript tải xuống được xem là người dùng có thể đọc; secret và thuật toán cần giữ kín nằm ở backend.

Người dùng Web không tự có quyền shell hoặc filesystem. Full root/kernel trên Linux thông thường hoặc quyền kiểm soát vật lý đủ mạnh có thể cho phép copy/phân tích binary và dữ liệu runtime. Cần chốt rõ đối tượng cần chống: truy cập mạng không có quyền, người vận hành, đọc storage offline hoặc chủ thiết bị có root. Không hứa bảo vệ thuật toán tuyệt đối chỉ bằng C++, strip, container hoặc chmod.

### 21.2 Các lớp bảo vệ được đề xuất

| Lớp | Hướng thiết kế | Giới hạn và điều kiện |
| --- | --- | --- |
| Source/CI/artifact | Private repository, quyền tối thiểu/MFA, debug store riêng và release install allowlist | Người được cấp quyền source vẫn có thể đọc/copy; license dependency được xử lý trong hồ sơ phân phối |
| Runtime access | Web/API có RBAC; SSH bảo trì có quyền/key/audit riêng; UID, device/socket permission và sandbox cho từng service | Sandbox giới hạn thiệt hại, không tự giấu binary trước full root/kernel |
| Boot/rootfs integrity | Chuỗi Boot ROM/bootloader/kernel/rootfs được xác minh, dm-verity root hash được neo vào chuỗi tin cậy | Tùy capability board/BSP; kiểm cả boot arguments, recovery, external boot và debug; không tự che nội dung filesystem |
| Storage confidentiality | Mã hóa vùng app/rootfs/data cần bảo vệ, key riêng thiết bị và hardware-backed key release nếu cần chống tháo đọc | Không đặt key plaintext trên cùng storage; volume mở khi chạy vẫn có rủi ro trước root/kernel toàn quyền |
| OTA | Signed RAUC bundle và boot/confirm/rollback; thêm bundle encryption khi cần bảo vệ artifact | Mã hóa bundle không tự mã hóa installed slot; anti-downgrade phối hợp security version và recovery |
| Chống clone/giữ thuật toán đặc biệt | Identity/key phần cứng, license policy; cân nhắc TEE/secure coprocessor cho phần nhỏ nếu threat model yêu cầu | Serial/MAC không phải secret; secure element giữ key không tự bảo vệ toàn bộ thuật toán; scope bổ sung cần đánh giá riêng |

### 21.3 Quy trình deploy và nghiệm thu

Quy trình: source được review → build release có manifest → stage rootfs theo allowlist → kiểm không lộ source/debug/secret ngoài phạm vi cho phép → ký/mã hóa artifact theo policy → provision identity/trust theo board → install inactive slot → boot trial/health/confirm → evidence HIL/release. Source/debug và private signing key release nằm ngoài gateway; key identity/VPN/TLS riêng của gateway được provision/bảo vệ theo chức năng.

Gate SEC01–SEC08 trong [đặc tả production security](docs/architecture/production-security.md#9-gate-kiểm-thử-đề-xuất) bao gồm artifact inspection, quyền truy cập, boot/rootfs bị sửa, đọc storage offline/clone, OTA signer/downgrade, key recovery/rotation, offline/power-cut và giới hạn trước root. Chưa có gate nào được chạy. Threat model, board capability và effort được chốt trước khi cộng hardening/secure boot/encryption vào backlog; tổng 329 SP cơ sở không tự bao phủ scope bổ sung này.

### 21.4 Ảnh hưởng đến chọn board và G0.1

Đưa Secure Boot/provisioning, kiểm soát debug/recovery, protected key store, crypto/storage performance và layout A/B vào tiêu chí chọn board ngay. Chưa khẳng định TL536 hoặc board khác có đủ khả năng. Hardware config không thay thế boot trust hoặc driver/key-store integration. QEMU kiểm được nhiều policy/boot/OTA flow; Boot ROM/fuse, khóa debug, physical extraction và key isolation phải nghiệm thu trên board thật.

G0.1 vẫn bắt đầu bằng native/domain/config và giới hạn scope đã trình. Chính sách build/deploy được thiết kế sớm; boot chain, mã hóa storage và provision khóa triển khai theo kế hoạch riêng được duyệt khi có target. Không cần chờ SDK/BSP để viết core, nhưng cần tích hợp BSP/bootloader trước khi công bố bảo vệ phần cứng production.

Ngày 23/11/2026 đã đọc thuộc tính repo qua GitHub API có xác thực: `test2012vnz/sbk_linux` có visibility `private`. Đây là snapshot quyền tại thời điểm khảo sát, không phải thay đổi quyền hoặc bảo đảm quyền về sau. Lượt bổ sung bảo mật chỉ sửa tài liệu, chưa đổi cấu hình repo/board hoặc triển khai hardening.

## 22 Tên chính thức sbk-edge-linux

Người dùng đã duyệt đổi tên ngày 23/11/2026. `sbk-edge-linux` là tên phần mềm đa board; Aster chỉ còn là tên firmware ESP32 tham chiếu hoặc tên trong evidence lịch sử trước đổi tên.

| Thành phần | Quy ước hiện tại |
| --- | --- |
| Sản phẩm | `sbk-edge-linux` |
| Project CMake | `sbk_edge_linux` |
| Library target / alias | `sbk_edge_<module>` / `sbk::edge::<module>` |
| Namespace C++ / public include | `sbk::edge` / `sbk_edge/` |
| Executable | `sbk-edge-runtime`; các service tiếp theo dùng `sbk-edge-*` |
| CMake option/macro | `SBK_EDGE_*` |
| Runtime path dự kiến | `/etc/sbk-edge/`, `/run/sbk-edge/`, `/var/lib/sbk-edge/`; data/OTA theo layout có prefix `/data/sbk-edge/` |
| Schema identifier | `https://sbk-edge-linux.invalid/schemas/hardware-v1.json` |
| Kế hoạch tổng | `KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md` |

Đợt này cập nhật CMake/namespace/include/CLI, schema metadata, path alias lab, test và tài liệu. Trường config/schema version, contract protocol và dependency pin giữ nguyên; chưa có production data cần migration. Source ESP32 và đường dẫn baseline `codex_aster_v2` không bị đổi. Tài khoản/quyền board, image, OTA và runtime driver không được triển khai thêm trong đợt đổi tên.

Giữ nguyên `docs/releases/g0.1-native.md` và manifest/checksum cũ; [báo cáo đổi tên](docs/releases/g0.1-rename.md) ghi evidence mới. Build/install mới dùng `sbk-edge-runtime` và staging riêng `build/sbk-edge-native-stage/`, tránh trộn artifact tên cũ vào package hiện tại. Cần rebuild ứng dụng sử dụng public header/namespace/target cũ; chưa phát hành ABI compatibility alias cho tên cũ.

Đã configure/build và chạy lại cả Debug, Release, ASan/UBSan: mỗi preset 46/46 mục CTest pass, gồm 45 unit test và một nhóm CLI với 8 tình huống. Kiểm tra help/version tên mới, sanitizer flags, install allowlist/strip và CLI UID 65534 đạt. Source content hash và checksum artifact sau đổi tên ở `build/evidence/sbk-edge-rename-manifest.json` cùng báo cáo trên; chưa push hoặc có hosted CI/QEMU/HIL trong đợt này.

### 22.1 Điều chỉnh public include theo yêu cầu người dùng

Người dùng điều chỉnh trong phạm vi đợt đổi tên đã duyệt: dùng `include/sbk_edge/<module>/` thay cho `include/sbk/edge/<module>/`. Namespace `sbk::edge`, library target/alias, CLI, schema và dữ liệu giữ nguyên.

Phạm vi triển khai: chuyển `diagnostic.hpp`, `hardware.hpp` của domain và `hardware_loader.hpp` của config; cập nhật các `#include` trong public config header, `apps/runtime/main.cpp`, `libs/config/src/hardware_loader.cpp` và `tests/unit/config/hardware_loader_test.cpp`. Include directory trong CMake đã trỏ tới root `include`, nên không cần thay đổi target. Đồng bộ rule/cây thư mục và hướng dẫn hiện tại; giữ nguyên báo cáo lịch sử.

Không có migration dữ liệu production; consumer C++ cần đổi public include prefix và rebuild. Kiểm chứng bằng build/CTest Debug, Release và ASan/UBSan, kiểm include không còn phụ thuộc path cũ, link tài liệu và manifest/checksum sau điều chỉnh.

Đã thực hiện: ba public header nằm ở `include/sbk_edge/{domain,config}/`, các `#include`/hướng dẫn/rule đã đồng bộ và thư mục cũ đã dọn khi rỗng. Debug, Release, ASan/UBSan đều 46/46 mục CTest pass. Release/staging có checksum giống lần trước, namespace/CLI giữ nguyên; [evidence](docs/releases/include-layout.md) và manifest `build/evidence/sbk-edge-include-layout-manifest.json` ghi nhận source/artifact hiện tại.

## 23 Đợt tiếp theo G0.2 — HardwareRegistry và runtime lab

### 23.1 Trạng thái và mục tiêu

Đã hoàn thành bước 1–6 và review R1–R4: contract, backend mock, profile/registry/status, RuntimeCore/variant, worker lifecycle và CLI lab/duration/signals. Source commit 603bb32 đã push lên repo private; native/hosted tại mốc đó đạt 227/227, xem [báo cáo chốt Git/CI](docs/releases/g0.2-github.md). Sau S1–S4 tại mục 23.13, native hiện đạt 252/252 Debug/Release/ASan; source mới chưa commit/push và chưa có hosted CI. Các số 90/166/203/215/218/227 ở từng đợt là mốc lịch sử. Liên quan PL04/PL09; PoC ZeroMQ PL05 tiếp theo ở G0.3 trước Config owner/API, giữ bộ công nghệ mục 19.

Đầu ra: cùng `sbk-edge-runtime` đọc profile lab, resolve tài nguyên mô phỏng, tạo một owner/context cho mỗi RS485 đã được chấp nhận, chạy heartbeat và dừng có kiểm soát. Registry/view có profile identity, runtime epoch/generation và lifetime rõ ràng; consumer không giữ mutable pointer vào state nội bộ.

Chế độ mới chỉ dành cho lab, phải được yêu cầu rõ và hardware config có `environment=lab`. Kết quả báo simulation/mock status riêng; `resources_verified=false` và `ready_for_control=false` tiếp tục giữ nguyên vì chưa có resolver/driver/identity production hoặc control executor.

### 23.2 Các bước và tiêu chí bàn giao

| Bước | Công việc | Kết quả cần có |
| --- | --- | --- |
| 1 | Đóng mốc G0.1 trên GitHub — đã xong | Repo private; source commit `c69af50`; run `45102295770` completed/success, Debug và Release đều pass; [evidence](docs/releases/g0.1-github.md). Không đổi visibility/tên repo |
| 2 | Đặc tả resource/registry contract — đã xong phần tài liệu | [Contract v1.3](docs/architecture/resource-registry-contract.md): declaration/resolve/status, identity, required/optional, ownership/lifetime, hash/version và ma trận RR01–RR22; cập nhật theo bước 3–5 |
| 3 | Resolver và factory mock — đã xong native | RS485/Ethernet catalog và resolver, required/conflict gate, factory/RAII/lease độc quyền, fault/deadline/cancellation; 44 test mới, tổng 90/90 trên ba preset; chưa tích hợp CLI lab hoặc runtime |
| 4 | HardwareRegistry immutable — đã xong library/native | Profile/hash, builder kiểm report/required/conflict, immutable registry/status/envelope, epoch provider, revision/freshness và lifetime/concurrency test; tổng 166/166 ba preset, [nghiệm thu](docs/releases/g0.2-step4-native.md); chưa nối vào main |
| 5 | Runtime lifecycle lab — đã xong engine/native | LabRuntime start/stop với owner/worker/observer theo inventory, required first progress trước publish, optional Degraded, queue probe bounded, heartbeat/cleanup và exception safety; tổng 203/203 ba preset, [nghiệm thu](docs/releases/g0.2-step5-native.md); chưa nối CLI main |
| 6 | CLI, regression và evidence — đã xong native P2 | Run-lab/duration/SIGINT/SIGTERM, JSONL/exit code/output bound, sửa shutdown race đã duyệt bổ sung; 218/218 Debug/Release/ASan, xem mục 23.11 |

Bước 3–4 có backend/registry, bước 5 có runtime worker/startup/heartbeat chạy thật trong native test. Giữ schema/fixture, dependency lock và CLI validation trong bước 5; checksum executable bằng bước 4. OpenSSL native 3.0.13-0ubuntu3.16, API minimum 3.0; mục tiêu image OpenSSL 3.5 LTS giữ nguyên. Ma trận RR01–RR22 được kiểm dần; P2 đã có process signals và CLI lab; target/HIL vẫn chưa có. Mỗi lần triển khai đồng bộ technical docs theo mục 11 AGENTS.md.

Nếu repo đích không còn private, dừng riêng việc publish source và báo rõ; không tự thay đổi quyền repo. Nếu hosted CI bị chặn do quyền/tài khoản/hạ tầng GitHub, ghi trạng thái chưa chạy/failed đúng nguyên nhân, tiếp tục phần native độc lập và không gọi local CTest là hosted CI pass.

### 23.3 Phạm vi source/component trình duyệt

Tạo/sửa trong repository hiện tại, dùng `include/sbk_edge/<module>/` và namespace `sbk::edge`:

| Nhóm | File/component dự kiến |
| --- | --- |
| Domain | `libs/domain/include/sbk_edge/domain/hardware_registry.hpp`, `resource_status.hpp` và kiểu generation/lifecycle cần thiết; contract không phụ thuộc JSON, Linux driver hoặc IPC library |
| Platform contract | `platform/include/sbk_edge/platform/resource_resolver.hpp` cùng contract resource owner/factory và clock/lifecycle boundary cần thiết |
| Mock backend | `platform/mock/include/sbk_edge/platform/mock/`, `platform/mock/src/`; resource factory/resolver và fault-injection qua test interface |
| Linux boundary tối thiểu | `platform/linux/` cho nhận stop signal/epoch hoặc clock OS nếu cần; không mở UART/GPIO/CAN hoặc cấu hình network trong G0.2 |
| Runtime | `apps/runtime/lab_runtime.hpp`, `lab_runtime.cpp`, `main.cpp`; CLI lab, startup/run/stop, owner collection và status/report bounded |
| Build | Root/module CMake hiện có, `platform/CMakeLists.txt` và CMake backend; test/native workflow khi cần thêm suite; dependency thay đổi phải pin/hash theo cơ chế hiện tại |
| Kiểm thử | `tests/unit/platform/`, `tests/unit/runtime/`, `tests/integration/runtime_lab_test.py`, `tests/CMakeLists.txt`, fixture/scenario lab cần thiết |
| Tài liệu/evidence | README của component, `docs/architecture/`, `docs/development/`, `docs/releases/`, kế hoạch tổng và manifest/log cục bộ |

Không tạo module/framework chỉ để lấp đầy cây thư mục. Các peripheral chưa có mock backend phù hợp phải có trạng thái unresolved/unavailable rõ ràng; nếu required thì chặn startup, nếu optional thì báo degraded/tắt chức năng phụ thuộc. Adapter real không được ngầm biến thành mock vì resolver thật chưa có. Ethernet lab chỉ có simulated binding/status, không đổi NIC/IP/route của host.

### 23.4 Tương thích và ranh giới triển khai

Giữ hardware schema/config v1 và validation mode/exit code hiện tại. P2 đã có `--run-lab --hardware-config FILE [--duration-ms N]`, duration 1..86400000 ms sau startup; SIGINT/SIGTERM yêu cầu stop có kiểm soát. Không cho bật validation và run mode đồng thời theo cách mơ hồ. Contract CLI/status/exit code tại [technical CLI/process](docs/development/runtime-lab-cli.md).

Không có dữ liệu production cần migration. Generation của runtime lab không thay cho trusted board identity, release compatible hoặc security version OTA. Không hot-reload topology trong đợt này; restart tạo runtime epoch mới, không khôi phục command/lease từ lần chạy trước.

G0.2 chưa triển khai Modbus polling, control thật, Config owner persistent, HTTP/Web, ZeroMQ/Protobuf, VPN, OTA engine hoặc Secure Boot/storage encryption. Các quyền root/factory/provision và BSP target vẫn thuộc các đợt riêng. Native process/heartbeat pass chỉ chứng minh nền runtime lab, không phải field IO hoặc production readiness.

### 23.5 Gate kiểm thử

- Cùng binary chạy ba profile lab 1/2/3 RS485, 1/2/4 Ethernet; số owner/context được suy từ inventory, một physical mock bus chỉ có một owner.
- Thiếu required, conflict mock identity, adapter không phù hợp hoặc startup exception phải fail có nguyên nhân và cleanup đầy đủ; optional unavailable được báo degraded, không đổi topology hoặc dùng default.
- Registry view immutable có lifetime an toàn; đảo collection giữ ID binding; generation/epoch phân biệt lần chạy và status revision không âm thầm đổi topology.
- Start/stop, stop lặp và restart process không leak handle/thread hoặc treo; stress vòng đời có giới hạn. Heartbeat phản ánh tiến độ worker thực, deadline dùng monotonic clock.
- CLI lab từ chối production profile; run duration kết thúc đúng và SIGINT/SIGTERM đưa process ra trong giới hạn lab 5 giây, không mở field device hoặc sửa host network. Readiness production/control luôn false.
- Giữ regression G0.1 và các đợt trước; bộ hiện tại 280 mục CTest phải tiếp tục pass trên Debug/Release/ASan, cùng subset concurrency 159 mục trên TSan. Test nhắm hành vi, fault và lifetime, không kiểm placeholder hoặc lặp implementation.
- Evidence ghi source/dependency/artifact, log và kết quả native/hosted CI riêng; không công bố QEMU/HIL hoặc bảo mật production khi chưa có test tương ứng.

### 23.6 Sau G0.2

G0.3: ZeroMQ/cppzmq + Protobuf, query/status qua IPC local với quyền endpoint, epoch/generation, deadline và bounded queue; kiểm reconnect/consumer chậm theo mục 19.7. Sau đó Config owner file JSON/revision, Drogon API và Modbus simulator/polling. Contract OTA/network được đặc tả sớm; QEMU và target/HIL tiếp tục theo các gate đã có.

Đã hoàn thành bước 1–6 trong phạm vi native/library/CLI, gồm P1–P2 và review R1–R4. Hosted CI G0.2 đã pass cả Debug/Release tại source 603bb32, xem [báo cáo chốt mốc](docs/releases/g0.2-github.md); kết quả native được ghi riêng. G0.3 cần kế hoạch/duyệt riêng trước thay source.

### 23.7 Kế hoạch source bước 4

Đã duyệt và hoàn thành [kế hoạch HardwareRegistry bước 4](docs/development/g0.2-step4-plan.md) trong phạm vi library/native. Có loader/profile hash trên cùng buffer validation, OpenSSL Crypto native, registry/status value types, store envelope trong process và epoch provider Linux. Thêm 76 test; cả ba preset đạt 166/166. Manifest/source input archive, artifact checksum và staging UID 65534 có tại [hồ sơ nghiệm thu](docs/releases/g0.2-step4-native.md). Worker/startup/heartbeat cùng CLI lab thuộc bước 5–6; chưa push source hoặc có QEMU/HIL/hosted CI bước 4.

### 23.8 Nghiệm thu engine bước 5

Đã triển khai phạm vi được duyệt tại [runtime lifecycle](docs/development/runtime-lab-engine.md). Các gate native đạt 203/203 trên ba preset; ba profile thực thi bằng UID 65534 đạt. Manifest có 58 source input, source archive và checksum library/test binary tại [nghiệm thu bước 5](docs/releases/g0.2-step5-native.md). Không thay main, schema/fixture hoặc dependency lock; chưa commit/push, không gọi old GitHub CI là bước 5 pass. Bước 6 sẽ nối cùng engine vào executable, thêm duration và signal/process integration.

### 23.9 Kế hoạch tách lab/mock và build production

Đã lập [kế hoạch và flow production](docs/development/production-build-plan.md). P1–P2 đã được duyệt và triển khai theo mục 23.10–23.11; P3–P5 chờ duyệt. Lab/mock giữ trong repository để phát triển/regression; module production đã loại nhánh lab/mock nhưng root configure chủ động bị chặn vì backend thật chưa có. BUILD_TESTING=OFF trong development vẫn build lab/mock; registry còn policy lab-only và backend Linux có epoch và process signal/output adapters, chưa có field I/O.

Kế hoạch chia P1 tách RuntimeCore và variant, P2 CLI lab tương ứng G0.2 bước 6, P3 backend Linux/production bootstrap, P4 cross-build/packaging/release CI, P5 board/HIL/OTA. Đề xuất làm P1 trước P2; G0.3 IPC và roadmap tính năng vẫn tiếp tục từ cùng core, tích hợp target khi có SDK/ABI/profile phù hợp. Mỗi bước có phạm vi, tương thích và gate kiểm thử riêng; duyệt một bước không đồng thời duyệt driver hoặc flash/OTA board.

Tài liệu có flow dependency, startup/cleanup và release pipeline, cùng lệnh build/staging/debug split minh họa cho tương lai. Native Release hiện tại là development executable validation/lab trong phạm vi đã nghiệm thu; chưa có production daemon/image. Bản kế hoạch ban đầu chỉ cập nhật tài liệu; source P1 được thay sau duyệt, không thực hiện deploy.

### 23.10 P1 RuntimeCore và build variant — đã hoàn thành native

RuntimeCore nhận backend preparation/epoch qua interface; LabRuntime giữ API facade và tạo mock/Linux epoch tường minh. Hai target STATIC tách dependency: core không link lab/mock/Linux backend. CMake enum development/production, conditional module graph và preset linux-production-check đã có; root production configure fail trước fetch vì chưa có real resource backend/production bootstrap. Không có tùy chọn bypass để ship validation CLI thành production.

Thêm 11 core tests và nhóm build-variant-contract gồm 6 case Python; tổng 215/215 CTest pass Debug/Release/ASan. Ba profile lab và 11 core tests pass Release UID 65534. Sửa race stop/worker observation ở startup và có regression tường minh. CLI validation giữ checksum, schema/fixture/dependency lock không đổi; chưa commit/push hoặc có hosted CI/QEMU/board/HIL cho P1.

Xem [technical core/variant](docs/development/runtime-core-variants.md), [runtime lifecycle](docs/development/runtime-lab-engine.md) và [nghiệm thu P1](docs/releases/p1-runtime-core-native.md) cho source snapshot, link graph, artifact/log checksum và giới hạn. P2/G0.2 bước 6 đã hoàn thành native theo mục 23.11; bước tiếp theo là lập kế hoạch G0.3 IPC.

### 23.11 P2/G0.2 bước 6 — CLI lab và process integration đã hoàn thành native

Executable development đã có --run-lab --hardware-config FILE [--duration-ms N], duration 1..86400000 ms sau startup, JSON Lines format_version 1 và exit code có contract. Signal bridge block SIGINT/SIGTERM trước tạo workers, nhận bằng thread sigtimedwait rồi chuyển cancellation; stdout có payload/deadline bound, xử lý SIGPIPE/partial write và cleanup khi output lỗi. Validation mode giữ output/exit contract cũ; test-only main không có lab define/link từ chối lab mode và không được install.

Integration phát hiện shutdown race trong core; người dùng đã duyệt [phạm vi bổ sung](docs/development/p2-shutdown-race-plan.md). Hai regression phân biệt clean stop/genuine fault sau loop stop check thất bại/đạt đúng trước sửa rồi đều pass sau sửa; không che lỗi thật bằng exit code CLI. Cả ba preset đạt 218/218 CTest. Ba profile lab, 13 core tests và 13 process case pass Release UID 65534.

Snapshot 67 source input, 11 input tạo/sửa so với P1; manifest/log/archive và checksum native/staging tại [nghiệm thu P2](docs/releases/p2-runtime-cli-native.md). Xem [technical CLI/process](docs/development/runtime-lab-cli.md) và [core/variant](docs/development/runtime-core-variants.md). CLI development có checksum mới vì đã link lab runner; giữ checksum CLI cũ trong báo cáo lịch sử. Chưa commit/push hoặc có hosted CI P2, QEMU/board/HIL, field I/O hay production daemon/image. Không đổi schema/fixture/dependency lock hoặc thao tác board/network/OTA.

G0.2 đóng trong phạm vi native/lab; bước tiếp theo của roadmap chung là kế hoạch G0.3 ZeroMQ/cppzmq + Protobuf cho IPC local status/query. Backend thật/cross-build và production gate tiếp tục theo P3–P5, cần scope/target và duyệt riêng.

### 23.12 Review G0.2 R1–R4 trước commit — đã hoàn thành native

Người dùng đã “duyệt R1–R4” trong [kế hoạch review](docs/development/g0.2-precommit-review.md), gồm sửa/tối ưu, tài liệu và chốt Git/CI. Review baseline đã tái hiện FIFO pathname check/open race làm treo CLI, selector trailing slash validation/runtime không thống nhất và hash-provider failure bị gộp nhầm invalid profile. Cả ba đã sửa; monitor/first-progress bỏ copy collection đã frozen, initial status reserve theo registry và input buffer reserve/read bounded.

Source sau sửa đạt 227/227 CTest Debug/Release/ASan. Release UID/GID 65534 pass 5 file-input tests, 13 core tests, 3 lab profile, 9 validation và 15 process case. Snapshot 70 source input, 13 input mới/sửa so với P2, checksum/archive/log và quan sát CPU native có giới hạn tại [nghiệm thu review](docs/releases/g0.2-review-native.md); [technical file input/error/optimization](docs/development/file-input-and-review-fixes.md) ghi dependency/capability/compatibility. Giữ schema, dependency lock, enum và JSONL version.

Linux file input dùng O_PATH/fstat và procfs để đọc pinned regular object, không fallback unsafe; không cam kết deadline cứng cho storage/kernel I/O. Core không link concrete resource backend, nhưng platform chung chọn OS file-input adapter. Production vẫn bị chặn, chưa có QEMU/board/HIL hoặc driver/IPsec/OTA.

Đã push source [603bb32](https://github.com/test2012vnz/sbk_linux/commit/603bb322744410df23f8936eb73fb4a8ef9f0848), giữ repo private. [GitHub run 45150475461](https://github.com/test2012vnz/sbk_linux/actions/runs/45150475461) completed/success; log xác nhận Debug và Release đều 227/227 CTest. Source 70 input giữ đúng bytes đã nghiệm thu. [Báo cáo Git/CI](docs/releases/g0.2-github.md) lưu run/job/checksum; commit tài liệu kết quả sau CI chỉ chứa Markdown và dùng skip ci. Các số 218/215 và CI G0.1 bên trên là mốc lịch sử. G0.2 đã đóng phạm vi lab/native/CI; bước tiếp theo là lập kế hoạch G0.3 IPC để duyệt.

### 23.13 S1–S4 sau review lần hai — đã hoàn thành native

Người dùng đã duyệt [kế hoạch lần hai](docs/development/g0.2-second-review.md). Đã sửa output failure che runtime exit 7, giữ genuine probe fault khi stop chồng lúc return trên worker thật, chặn interface `.`/`..` ở schema/mock; thêm lifecycle getter nhẹ và collect tìm theo sorted key. Không đổi JSONL version, enum, dependency hoặc logical identity; schema_version giữ 1 với hai tên sai bị reject. O23 giảm copy profile tiếp tục để backlog.

Baseline có 9/17 focused regression fail; sau sửa focused 51/51 và full 252/252 Debug/Release/ASan pass. Các nhóm Release UID/GID 65534 và ba lab profile pass. Process fault injection thực xác nhận pipe đầy không che runtime fault nữa: exit 8 → 7. Ở profile 64/64, tổng allocated byte tại duration 3 s quan sát giảm 12985021 → 7188872; CPU còn nhiễu, không công bố tỷ lệ tăng tốc. [Báo cáo nghiệm thu lần hai](docs/releases/g0.2-second-review-native.md) ghi source snapshot 72 input, artifact/archive/log/checksum và giới hạn.

Chưa commit/push source S1–S4 hoặc có hosted CI cho snapshot mới; CI 603bb32 ở mục 23.12 là mốc trước sửa. Production vẫn bị chặn, chưa có QEMU/board/HIL hoặc driver/IPsec/OTA thực thi. Không deploy/flash hoặc đổi mạng trong đợt này.

### 23.14 T1–T8 sau review lần ba và đối chiếu A–E — đã hoàn thành native

Người dùng đã duyệt [T1–T4](docs/development/g0.2-third-review.md) và [T5–T8](docs/development/g0.2-review-a-e.md). Đã sửa stdout ngoài lab không báo lỗi, primary resolution trỏ sai optional resource và genuine startup failure bị late cancellation che; heartbeat phải lớn hơn interval + probe timeout. Status validation dùng visited vector theo registry, giữ deep-copy và bỏ sort thừa; peripheral mapping chung fail closed, include/test path rõ ràng. Workflow thêm ASan/UBSan và TSan riêng, production vẫn từ chối sanitizer.

Focused Debug 41/41; full Debug/Release/ASan 280/280; TSan Clang 19 đạt 159/159 concurrency tests, không suppression. Release UID/GID 65534 pass 277 C++ tests, 13 validation case, 16 process case và ba profile lab. Process probe thật xác nhận failed worker start + SIGTERM đến sau giữ exit 6 thay vì 0, cleanup đủ. [Báo cáo nghiệm thu T1–T8](docs/releases/g0.2-third-review-native.md) ghi source snapshot 73 input, artifact/staging/checksum, log và phép đo allocation cùng giới hạn.

Source gồm S1–S4/T1–T8 vẫn chưa commit/push; workflow mới chưa có hosted result. O23/C2–C5, retry entropy production, OS leaf separation, real backend và packaging/OTA/IPsec thuộc backlog/gate riêng. Không có QEMU/board/HIL hoặc thay đổi mạng/flash trong scope này. Bước roadmap kế tiếp vẫn là kế hoạch G0.3 IPC; thay đổi source mới cần duyệt riêng.

### 23.15 Checkpoint kiểm thử và session bàn giao

Theo yêu cầu người dùng ngày 23/11/2026, vòng sửa nhỏ chỉ incremental build/focused regression (CP0), xong component chạy nhóm liên quan (CP1), nối component kiểm tích hợp (CP2), kết thúc milestone mới chốt full Debug/Release/ASan/TSan (CP3). Dùng lại kết quả khi source/schema/fixture/dependency/toolchain/flags không đổi; chỉ Markdown không chạy lại build/CTest. Chi tiết tại [checkpoint kiểm thử](docs/development/testing-checkpoints.md), rule mục 10 và [SESSION.md](SESSION.md).

Lần commit/push S1–S4/T1–T8 là CP3 của G0.2, dùng lại local evidence đã có rồi kiểm hosted CI của đúng source commit. Workflow hiện vẫn full trên mỗi push/PR; đề xuất tự động phân mức CI được ghi riêng, chưa sửa workflow ngoài T7–T8 đã duyệt. Commit Markdown ghi kết quả không cần lặp lại CI source.

### 23.16 Commit checkpoint G0.2 và xác minh CI

Đã push [bee60bf](https://github.com/test2012vnz/sbk_linux/commit/bee60bf2e45b9416b6ad94da2d72f5129f411572) lên main, gồm 54 file S1–S4/T1–T8, rule/checkpoint, session và kế hoạch G0.3. Cả 73 committed source input khớp source đã nghiệm thu native; không chạy lại full local matrix vì chỉ bổ sung Markdown. Repo vẫn private, push thường không force.

[Run 45175546186](https://github.com/test2012vnz/sbk_linux/actions/runs/45175546186) completed/success: Debug/Release/ASan 280/280 mỗi job, TSan 159/159; API và log đủ bốn job đã đối chiếu. [Báo cáo Git/CI](docs/releases/g0.2-review3-github.md) ghi checksum/log/toolchain; [SESSION](SESSION.md) lưu checkpoint và bước tiếp theo. Commit tài liệu kết quả chỉ Markdown với skip ci, source CI vẫn gắn đúng bee60bf. Những ghi chú chưa push trong các mốc native trước là trạng thái tại thời điểm nghiệm thu đó.

## 24 Kế hoạch G0.3 IPC chỉ đọc

[Kế hoạch G0.3](docs/development/g0.3-ipc-plan.md) chia thành contract/threat model, auth spike, codec/dependency, query transport, bootstrap/status subscription và chốt native. **Đã đóng CP3 native/lab** sau G0.3.5/R1–R6/O1–O2 theo [báo cáo cuối](docs/releases/g0.3-native.md). [Contract/threat model 1.3](docs/architecture/ipc-contract.md), [technical query](docs/development/ipc-query-transport.md) và [status subscription](docs/development/ipc-status-subscription.md) phản ánh code hiện có. Tiếp theo lập kế hoạch Config owner file JSON; chưa có control qua IPC hoặc production gate mới.

Runtime tiếp tục sở hữu bus và publish immutable envelope; consumer có thể restart/chậm mà không giữ state lock hoặc làm dừng workers. Kiểm CP0/CP1 theo component, CP2 khi nối process và CP3 một lần khi chốt G0.3. SQLite owner/API, giao thức northbound, IPsec/OTA và target/HIL vẫn theo các milestone sau.

### 24.1 G0.3.1 hoàn thành đặc tả ở CP0

Contract chỉ có Hello/GetSnapshot/GetServiceStatus, full Snapshot/ViewUnavailable feed. Chốt explicit presence/enum, clock mode cùng boot, effective age tăng khi queue/replay, cursor/bootstrap/resync và invalidate khi đổi identity. Candidate CURVE/ZAP dùng allowlist + pin và invariant ZAP binding sống tới sau listener; đây là giả thuyết theo source phải thử trước codec, không là auth đã pass. Budget là thiết kế lab, HWM không được coi là hard RSS/connection bound.

G0.3.1 chỉ Markdown: contract mới, schema README, plan/indexes và SESSION; review nội dung/scenario/link/diff, không configure/build/CTest hoặc ghi IPC test pass. Source G0.2 và CI bee60bf giữ evidence cũ, không gắn kết quả 280/159 cho IPC chưa có. Clock/socket OS integration, byte ledger và RSS/FD đo ở G0.3.3–4; provider/auth feasibility đi trước qua G0.3.2A, `.proto`/codec còn bước B.

### 24.2 Review budget clock kernel và auth ngày 24/11/2026

Theo [review bốn điểm](docs/development/ipc-contract-review.md), pending 32 context và 2 MiB encoded app buffer là gate đồng thời: charge actual reply/copy/scratch trước allocate, không giả định zero-copy; hết credit trả BUSY. ROUTER 4×8 connection×256 KiB cho mô hình 8 MiB payload transport riêng, chưa tính PUB/overhead hoặc nhiều connection/principal; G0.3.3 phải đo thực tế.

Clock guard có event checks và idle timer 100 ms, bracket ≤1 ms, offset discontinuity >5 ms từ fixed baseline và age margin 7 ms mỗi bên. Namespace mode mặc định; host_boot_only chỉ cho profile bare-metal kernel/global clock có evidence và duyệt trước enable, không fallback tự động. Đã đọc version/embedded config hai boot image mẫu TL536: 5.10.198 standard/RT97, TIME_NS=y; chưa xác nhận board chạy hay target cuối.

Đầu G0.3.2 tách [A auth spike](docs/development/g0.3.2a-zap-spike-plan.md) trên libzmq/libsodium immutable pin, positive delivery và missing/error/stall/unbind/unknown-key, trước B codec. Nếu giả thuyết sai thì sửa auth design, không tiếp codec để hợp thức hóa. Lượt review này chỉ docs và khảo sát đọc image/upstream, chưa duyệt/chạy spike nguồn, không full matrix.

### 24.3 G0.3.2A đạt CP1 native

Sau review mục 24.2, người dùng đã “duyệt” A ngày 24/11/2026. Đã pin libzmq 4.3.5/libsodium 1.0.22 stable revision, build riêng private prefix, thêm PUB/SUB/ZAP/monitor harness. [Báo cáo A](docs/releases/g0.3.2a-zap-spike-native.md): 1/1 CTest group Z01–Z08 pass 3,38 s; chạy riêng UID/GID 65534 đạt, mỗi lượt reap 41 child và FD cuối bằng baseline. Root configure/graph pass; 72 input G0.2 giữ nguyên, chỉ lock thêm hai entry; không lặp full matrix.

Missing/unbind ZAP khi PUB còn sống cho key lạ nhận fresh nonce; established peer tiếp tục nhận. Controller giữ REP bound đến sau listener CLOSED đạt, đã cập nhật contract 1.2 để không dựa riêng thứ tự API close. Đây là auth feasibility native, chưa chứng nhận RPC principal/role, full integration, budget/RSS/clock OS, CI spike, QEMU/board/HIL hoặc production. A/source/docs chưa commit/push. B codec/dependency/golden cần kế hoạch và duyệt riêng.

### 24.4 Thiết kế mở rộng và OTA thường xuyên

Theo yêu cầu ngày 24/11/2026, bổ sung [service evolution/OTA](docs/architecture/service-evolution-ota.md) và nâng thiết kế IPC 1.3 trước schema B. Common header tách payload từng service; version release/IPC/config/data schema độc lập. Hello bootstrap 1.0 thương lượng minor/required-optional feature, capability không cấp role. Base PUB feed giữ wire 1.0 riêng RPC để phục vụ consumer khác version; semantics/resource mới không tương thích phải nâng nhóm phụ thuộc hoặc chặn tổ hợp, không truncate snapshot.

Release tương lai có signed compatibility manifest, exact old/new service matrix, schema read/write ranges và migration/data generation binding. Mặc định rootfs A/B; app-only update cần transaction/health/rollback riêng. Persistent owner migrate trong maintenance; health confirm kiểm local required service/I/O, rollback giữ software cùng dữ liệu phù hợp kể cả sau confirm, không âm thầm mất config mới hoặc replay control. B bổ sung representation/validator và fixture thuần I18–I21; updater/manifest schema/migration/target OTA chưa triển khai hoặc duyệt source. Lượt này chỉ Markdown/CP0, không lặp build/test A.

### 24.5 G0.3.2B đạt CP1 schema và codec

Người dùng đã duyệt B ngày 24/11/2026. Đã pin Protobuf 36.2/C++ runtime 7.36.2, Abseil 20250512.1 và cppzmq 4.11.0; cppzmq chỉ pin cho transport. Common header và Runtime read proto độc lập, DTO/codec/projection/pure clock-time-compatibility validators, bốn golden hex và whole descriptor baseline đã có. Hello bổ sung client frame limits để chọn minimum hai phía; unknown payload, enum/presence/budget/identity sai không thành usable data.

[Báo cáo B](docs/releases/g0.3.2b-codec-native.md): 38 C++ Debug cases, descriptor và variant smoke đạt 40/40 CTest; generator gate 3/3 đạt riêng. ASan/UBSan codec 38/38, 1,429 s wall. Checkpoint bắt mixed-ASan Protobuf ABI crash và sửa mode nhất quán qua runtime/generated; GCC upstream dùng ASan vì constexpr UBSan issue, project/generated giữ cả hai. Không full matrix/CI/target mới. Runtime source/API/CLI/hardware schema giữ nguyên, executable không link IPC; B chưa có socket/session/Runtime composition hoặc OTA.

Snapshot 104 input aggregate SHA-256 `a1807ae1143d0864f62bf013632fd09e2f36d7653388df45ca212e866f55d11d`, giữ nguyên 69/73 input G0.2 ngoài root CMake/helper/lock và tests CMake. Source/docs chưa commit/push. Bước tiếp theo trình phạm vi G0.3.3 query/OS clock/auth/session/actual buffer ledger/RSS/FD; duyệt B không tự duyệt integration.

### 24.6 G0.3.3 đạt CP2 query native

Người dùng đã duyệt G0.3.3 ngày 24/11/2026 theo [scope](docs/development/g0.3.3-query-transport-plan.md). Đã thêm query ROUTER/DEALER, endpoint lock/ACL, CURVE/ZAP/User-Id/role, trusted Linux boot/time-namespace/clock guard, session/deadline/retry, bounded mailbox/pending và encoded ledger; [technical query](docs/development/ipc-query-transport.md) ghi interface/lifecycle. Lab composition riêng trao đổi snapshot/status với LabRuntime; core/domain/hardware schema và CLI cũ giữ nguyên, không mở bus hoặc production gate.

[Báo cáo CP2](docs/releases/g0.3.3-query-native.md): full Debug 339/339 trước review cuối; bản cuối 20 query cases pass Debug/ASan/UBSan/TSan và Release UID 65534, cùng multi-process. Inventory cuối 341 không là một lượt full 341/341 mới; dùng lại 320 case ngoài component không đổi theo checkpoint. Đã kiểm 32 pending/8 principal, pressure reply đủ 256 KiB và FD trở về baseline. Sửa CURVE overhead +33 trước plaintext cap, exception/framing/stop/context allocation cleanup và test-label/nonroot fixture.

Snapshot 116 source inputs SHA `c1e8b21fae87c9ab0cf4a78698e7b808e0ac4ec4d075baa0e4d0323c2860da54`, giữ 97/104 input B nguyên byte và descriptor v1 không đổi. Source/docs chưa commit/push/CI; chưa có PUB/subscription, production ACL/isolation, target/QEMU/board/HIL hoặc OTA thực thi mới. Tiếp theo trình duyệt G0.3.4 bootstrap/status subscription/resync; CP3 chốt toàn G0.3 sau đó.

### 24.7 G0.3.4 đạt CP2 status subscription native

Người dùng đã duyệt bước tiếp theo ngày 24/11/2026 theo [scope G0.3.4](docs/development/g0.3.4-status-subscription-plan.md). PUB và query dùng chung cache/cursor/capture tối đa 5 Hz; hai socket cùng lock, cùng deadline closure trước ZAP. Status domain từ chối key thiếu role tại handshake. Consumer SUB/DEALER một owner, bootstrap/resync một request in-flight, immutable current kiểm age/clock; gap, silence và identity change vô hiệu dữ liệu. RPC còn sống không che PUB silence. Quota encoded atomic dùng chung process, giữ reserve control; không đổi wire/tag/descriptor/pin hoặc Runtime core.

[Báo cáo G0.3.4](docs/releases/g0.3.4-status-native.md): CP2 full Debug 372/373; một assertion query cũ giả định quota riêng từng owner đã được sửa, focused 2/2 đạt trên bản cuối. Status 31 và query 20 có coverage Debug/ASan/UBSan/TSan/Release UID 65534 bằng lượt component và focused cuối, không nhận một lượt full 373/373 mới. Process integration và query hai chiều giữa artifact G0.3.3/G0.3.4 đạt. Full-size PUB pressure và FD/RSS được đo riêng; chưa là hard process memory bound.

[Technical status](docs/development/ipc-status-subscription.md) và [SESSION](SESSION.md) lưu API, lifecycle, freshness, test reuse và evidence. Source/docs chưa commit/push/CI, chưa QEMU/board/HIL, production isolation/key provisioning hoặc OTA cài đặt/rollback. Bước tiếp theo là trình scope G0.3.5 review/chốt CP3, không tự mở tính năng hoặc chạy lại full matrix trong vòng nhỏ.

### 24.8 G0.3.5/R1–R6/O1–O2 — đã đóng G0.3 ở CP3 native/lab

Người dùng đã “duyệt tất cả” theo [review/kế hoạch](docs/development/g0.3.5-preclose-review.md). Đã thống nhất public feature catalog với wire đang dùng, sửa stale/old-view RPC làm mất current mới, public RPC invalidation/fatal diagnostics, compiler pair TSan trước Protobuf, options startup và expected view validation. Encode_into giảm dựng wire lặp; buffered event promote theo immutable ownership, giữ received_ns gốc. Không đổi proto/tag/descriptor/golden/pin hoặc Runtime core/domain.

[Nghiệm thu CP3](docs/releases/g0.3-native.md): Debug đủ coverage 386 qua CP1/focused/remainder; Release và ASan/UBSan full **386/386**, TSan **220/220**. UID65534 đạt 23 query +38 status, hai process integration và query cohort G0.3.3↔G0.3.5; foreign UID negative và Z01–Z08 spike đạt. Debug không được báo là một lượt full sạch mới; upstream GCC UBSan limitation và gate chưa kiểm giữ rõ trong báo cáo.

Source 131 input SHA `ccaca1f3849b6dc3e441d79dda562d47d38b444faf7a53ed3507d130afd3b39e`, manifest/source ZIP/frozen Release lab được lưu riêng, [SESSION](SESSION.md) cập nhật. G0.3 native đã hoàn thành; chưa commit/push/hosted CI, QEMU/board/HIL, production isolation/provisioning hoặc OTA implementation mới. Bước tính năng kế tiếp là trình kế hoạch Config owner file JSON/revision/atomic commit/recovery, rồi Runtime/API; không tự thêm component mới trong đợt chốt này.

**Publication sau checkpoint ngày 24/11/2026:** theo yêu cầu người dùng đã commit/push [a725eb3](https://github.com/test2012vnz/sbk_linux/commit/a725eb31387a27f64a5b2a5ffe9121a1185b1179), source khớp toàn bộ 131 input CP3. [GitHub run 45421533819](https://github.com/test2012vnz/sbk_linux/actions/runs/45421533819) completed/success cả bốn job: Debug/Release/ASan mỗi job 385 pass +1 optional compiler-probe skip/inventory 386; TSan 220/220 không skip. [Báo cáo Git/CI](docs/releases/g0.3-github.md) ghi checksum/log và giới hạn; commit tài liệu kết quả dùng `[skip ci]`, không đổi source hoặc mở production/target gate.
