# Profile 256 MiB — tối đa 2 cổng Ethernet

Ngày 29/11/2026. Người dùng chốt tối đa 2 cổng Ethernet cho profile 256 MiB và đã duyệt triển khai C1.

**Trạng thái:** C1 đã đạt CP1 native. Bước sau tích hợp policy vào image và kiểm trên OS/board đích. C2 và C3 dành cho đợt nhiều tunnel sau. [Baseline Release đã đo](ram256-release-baseline.md).

## 1. Hành vi mong muốn

| Tài nguyên | Giới hạn | Cách khai báo |
| --- | ---: | --- |
| Ethernet vật lý | 2 cổng | Danh sách `ethernet_ports` trong `hardware.json`. Cổng có role `disabled` vẫn tính vào số cổng. VLAN và interface XFRM không phải cổng vật lý. |
| VPN IPsec, đợt sau | 8 tunnel, có thể hoạt động đồng thời | Danh sách tunnel trong `network.json` có version. Mỗi tunnel có `tunnel_id`, WAN/LAN binding, peer, credential reference và policy. Tunnel đã tắt vẫn chiếm một mục cấu hình. |

Mẫu hai cổng dùng một WAN và một LAN theo ID logic. Giới hạn 2 áp từ inventory phần cứng. Các chức năng cần WAN hoặc LAN tiếp tục kiểm binding tương ứng ở cấu hình mạng. Khi triển khai nhiều tunnel ở đợt sau, có thể bind các tunnel vào cùng WAN. IKE/CHILD SA có thể chồng thời gian khi rekey và sẽ được tính vào bài đo tài nguyên.

Khi cấu hình vượt giới hạn, validator trả lỗi rõ ràng trước khi apply. Config đã xác nhận và hệ thống đang chạy tiếp tục dùng revision cũ. Số cổng và tunnel suy ra từ danh sách, giữ ID ổn định để cập nhật và phục hồi từng mục.

## 2. Hiện trạng

- Schema phần cứng chung hỗ trợ tới 64 Ethernet. Business logic lấy topology từ inventory. Giới hạn 2 là policy của profile triển khai để các profile khác vẫn có thể dùng schema chung. [Hardware config](hardware-config-v1.md).
- Network v2 dùng một trường `ipsec` chứa một tunnel hoặc `null`. Manager IPC, net-agent và backend Linux hiện giữ một tunnel và một tập trạng thái tương ứng. Bảy tunnel tiếp theo cần mở rộng từ config tới apply, giám sát và phục hồi. [VP02](vp02-ipsec-integration-plan.md) · [VP03](vp03-ipsec-credential-plan.md).
- CP0.3G đã đo cap IPC 32 KiB với Network v2 một tunnel. Kết quả đó là baseline để đối chiếu kích thước cấu hình tám tunnel và RAM khi tám tunnel hoạt động. [CP0.3G](vp03-cp0.3g-256mib-encoding-and-pressure.md).

## 3. Kế hoạch triển khai

### C1. Giới hạn cổng theo profile

- Thêm policy admission để composition chọn trần 2 cho profile này. Kiểm danh sách Ethernet vật lý ở bước nạp/provision, sau khi parse topology và trước khi publish inventory hoặc apply. Hai đường Runtime nhận file và nhận `HardwareProfile` đã nạp đều kiểm cùng policy trước khi gọi backend. Lỗi vượt trần gắn với `/ethernet_ports` và báo số cổng. Giữ `hardware.json` và ID logic làm nguồn topology duy nhất.
- Phạm vi dự kiến gồm `libs/config/include/sbk_edge/config/hardware_loader.hpp`, `libs/config/src/hardware_loader.cpp`, diagnostics domain nếu cần, `apps/runtime/include/sbk_edge/runtime/runtime_core.hpp`, `apps/runtime/runtime_core.cpp`, nơi composition kiểm tra profile trước khi chuyển cho Runtime/Manager và các regression loader/Runtime. Dùng lại policy tại điểm admission của image khi có composition sản phẩm.
- Schema JSON và IPC giữ cấu trúc hiện tại. Khi một image đổi sang profile 2 cổng, config cũ có nhiều hơn 2 cần sửa trước lúc đổi profile. Startup hoặc preflight từ chối config vượt trần, giữ revision đang chạy khi từ chối trong preflight. Giữ cấu hình gốc để người vận hành sửa và chạy lại.
- CP1 kiểm 1 và 2 cổng được nhận, 3 cổng bị từ chối kể cả cổng thứ ba sẽ tắt, và profile chung vẫn đọc được fixture 4 cổng. Kiểm binding một WAN/một LAN trên mẫu hai cổng. Runtime test xác nhận backend chưa được gọi khi cấu hình bị từ chối, ở cả hai đường khởi động. Cập nhật technical và `SESSION.md`.

**Kết quả triển khai:** loader và Runtime dùng chung policy `HardwareCapacityProfile::low_memory_256_mib`. CLI chọn profile qua `--profile-256-mib`. WSL Debug gồm hardware loader **56/56**, site config **65/65**, Runtime core **27/27** và CLI **14/14**. Mẫu hai cổng giữ role WAN/LAN theo ID. Test từ chối ba mục trong hardware inventory và kiểm riêng cấu hình mạng không được thêm cổng thứ ba, kể cả role `disabled`. Evidence nằm ở `build/evidence/c1-two-ethernet/`. Image đích vẫn cần đặt policy trước khi nạp profile và chuyển inventory đã kiểm cho các dịch vụ. [Technical hardware](hardware-config-v1.md#profile-phần-cứng-256-mib) · [Runtime admission](runtime-lab-engine.md#admission-của-profile-256-mib).

### C2. Cấu hình và IPC cho nhiều tunnel

- Đề xuất Network v3 với danh sách `ipsec_tunnels` từ 0 đến 8. Kiểm ID trùng, WAN/LAN binding, peer, credential và phạm vi CIDR/ACL. Đợt đầu dùng split tunnel IPv4. Prefix từ xa thuộc từng tunnel, reject chồng lấn khi chưa có policy chọn route. Các trần tổng 16 CIDR bảo vệ và 32 luật VPN hiện tại là điểm bắt đầu để đo tải và độ lớn wire.
- Dùng capability mới cho đọc/apply Network v3. Đường v2 vẫn đọc một tunnel. Chuyển v2 sang v3 theo transaction lưu cấu hình, ánh xạ `null` sang danh sách rỗng và một tunnel sang một phần tử với ID đó. Với cấu hình nhiều tunnel, OTA/rollback chỉ nhận reader hiểu định dạng liên quan.
- Phạm vi dự kiến gồm `schemas/network-v3.schema.json`, `libs/config/include/sbk_edge/config/site_config.hpp`, `libs/config/src/site_config_loader.cpp`, `apps/manager/config_owner.cpp`, `apps/manager/config_ipc_adapter.cpp`, schema và codec/projection Manager IPC, fixture và test tương ứng.
- CP1 kiểm cấu hình 0, 1, 8 và 9 tunnel, di trú từ v2 và lỗi peer/capability. Encode đầy đủ Desired và ApplyDelivery ở biên 2 cổng/8 tunnel để quyết định cap 32 KiB. Trả lỗi kích thước thay vì cắt tunnel hoặc rule.

### C3. Áp dụng và kiểm thử tám tunnel

- Net-agent tiếp tục làm owner duy nhất. Quản lý desired, applied, health, route và policy theo `tunnel_id`. Dùng một daemon strongSwan, phân biệt tên connection/CHILD và tài nguyên XFRM của từng tunnel. Giới hạn số attempt đồng thời và giãn retry/rekey khi WAN lên lại.
- Tunnel lỗi chỉ chặn lưu lượng bảo vệ của tunnel đó. Giữ truy cập LAN và các tunnel còn đủ proof. Apply/rollback toàn bộ cấu hình xoay quanh revision của Manager. Khi reboot hoặc restart agent, reconcile tài nguyên theo quyền sở hữu và kiểm proof trước khi mở lại.
- Phạm vi dự kiến gồm `apps/net-agent/ipsec_lifecycle.cpp`, `apps/net-agent/linux_ipsec_backend.cpp`, `apps/net-agent/network_apply.cpp`, `apps/net-agent/network_participant.cpp`, VICI adapter nếu cần và các fixture/test IPsec liên quan.
- CP2 kiểm QEMU khi tám tunnel cùng truyền dữ liệu, một tunnel mất, rekey, WAN reconnect, restart daemon/agent và rollback cấu hình. Xác minh lưu lượng bắt buộc qua IPsec luôn bị chặn khi thiếu đường VPN. Board thật đo WAN/LAN, 4G nếu có, RAM, độ trễ và CPU ở tải dự kiến, gồm tái kết nối đồng thời và OTA theo luồng. Mục tiêu tài nguyên là còn ít nhất 25% `MemTotal` khả dụng trong tải nghiệm thu theo profile hiện hành.

Mỗi bước cập nhật technical contract và `SESSION.md`. Mốc đủ 8 tunnel chỉ chốt khi chạy đồng thời trên QEMU và xác nhận tải trên board. [Checkpoint kiểm thử](testing-checkpoints.md).

## 4. Kiểm tra image QEMU chưa cần board

Người dùng chọn tiếp tục QEMU khi chưa chốt board thật. Image lab Release x86_64 có Linux/BusyBox, root ext4 chỉ đọc và đĩa ext4 thứ hai cho file store của Manager. Composition gọi CLI với `--profile-256-mib` trước khi tạo thư mục dịch vụ, socket và cấu hình lưu bền. Bản lab của Runtime và Manager cũng dùng cùng policy khi nạp hoặc khởi động, cùng profile IPC 256 MiB.

Cùng một image lần lượt boot với fixture 2 và 3 cổng. Tham số QEMU chỉ chọn fixture. Trường trong `hardware.json` không thay được giới hạn do composition chọn. Hai cổng phải được nhận, Runtime trả snapshot và Manager trả WAN/LAN đúng ID. Ba cổng phải bị từ chối với exit 4 tại `/ethernet_ports` trước khi khởi động hai dịch vụ.

Launcher cục bộ dùng `bash build/ram256-release-qemu.sh --c1`. Scope là QEMU và preflight. Image sản phẩm phải áp policy ở composition thật khi P3/P4 có Linux backend, ABI và packaging đích. Fixture này dùng các Ethernet mô phỏng để kiểm đúng bước admission và danh sách cổng.

### Kết quả hai ca boot

| Fixture | Preflight | Kết quả sau preflight |
| --- | --- | --- |
| 2 RS485 và 2 Ethernet | Exit **0** | Runtime và Manager chạy. Đủ **40/40** snapshot và **40/40** desired network, WAN `eth_1` và LAN `eth_2`. Hai dịch vụ dừng sạch. |
| 2 RS485 và 3 Ethernet | Exit **4** | Diagnostic `hardware_capacity_exceeded` tại `/ethernet_ports`. Fixture xác nhận thư mục dịch vụ và cấu hình lưu bền chưa được tạo. Guest báo ca kiểm thử đạt. |

QEMU 8.2.2 x86_64 chạy 256 MiB, Linux báo `MemTotal` **213.356 KiB**, không swap hoặc OOM. Ca được nhận có 44 mẫu trong lúc polling với `MemAvailable` thấp nhất **176.972 KiB** (172,8 MiB). Đây là một lượt tích hợp C1, dùng cùng loại workload với [baseline Release](ram256-release-baseline.md).

Image lab nén, checksum đã đối chiếu, log build và serial từng ca nằm trong `build/evidence/c1-qemu-image/`. Rootfs dùng kernel guest ghi trong `inputs.sha256` và đĩa ext4 64 MiB riêng cho dữ liệu. Các sửa đổi composition của lượt thử nằm trong fixture dưới `build/`. Trình tự preflight sẽ được đưa vào bootstrap sản phẩm ở bước tích hợp image đích.

## 5. Checkpoint QEMU — WAN/LAN trong 256 MiB

Đề xuất một checkpoint CP2 tập trung vào mạng. Tái sử dụng composition Release x86_64 của C1 với `-m 256`, đĩa dữ liệu riêng và tối đa hai Ethernet. Mẫu có một WAN và một LAN. Vai trò bind theo ID trong `network.json`. Giữ cấu hình dưới dạng file JSON. Phần tunnel và strongSwan để sau.

1. **Kiểm hai NIC của guest.** Gắn đúng hai NIC ảo với MAC cố định trên hai segment cách ly. Kiểm guest nhận đủ hai NIC, phân biệt cổng theo MAC và đối chiếu với ID WAN/LAN trong fixture. Giữ preflight C1 ở trước bootstrap và dùng lại bằng chứng reject ba cổng đã có khi đầu vào liên quan giữ nguyên.
2. **Chạy ba dịch vụ cùng lúc.** Trên cùng guest 256 MiB, chạy Runtime, Manager và `sbk-edge-net-agent-lab`. Nối net-agent với các cặp `veth` theo fixture N3 hiện có. Manager giao cấu hình qua IPC, WAN nhận DHCP từ upstream nội bộ, LAN dùng IPv4 tĩnh. Backend lab kiểm danh tính `veth` và namespace. Giữ nguyên guard này. Hai NIC QEMU ở bước 1 dùng để kiểm khả năng nhận diện thiết bị, còn bước 2 kiểm quy trình quản lý mạng Linux trong topology N3.
3. **Chốt bằng một bài tích hợp có đo RAM.** Kiểm WAN có lease và default route đúng, LAN truy cập được từ peer. Làm mất WAN rồi phục hồi và xác nhận route trở lại, LAN tiếp tục truy cập được, Runtime và Manager vẫn trả lời trong lúc chuyển trạng thái. Ghi `MemTotal`, `MemAvailable` thấp nhất, PSS từng dịch vụ và dấu hiệu swap/OOM. Mục tiêu là không swap hoặc OOM và còn ít nhất 25% `MemTotal` khả dụng trong bài kiểm. Tách số đo lúc ổn định và lúc WAN phục hồi.

Triển khai runner dưới `tools/qemu/`, scenario, client đo tải và fixture JSON dưới `tests/qemu/`. Target client `sbk-edge-qemu-wan-lan-load` được build theo yêu cầu trong `BUILD_TESTING`. Fixture dùng lại lớp topology và harness N3. Source dịch vụ, schema, IPC và định dạng file lưu bền giữ nguyên. Bằng chứng C1 về từ chối ba cổng được dùng lại từ đúng rootfs đã được kiểm checksum. [Net-agent lab](net-agent-lab.md#checkpoint-wanlan-qemu-256-mib) · [Cách chạy](../../tools/qemu/README.md#wanlan-trên-qemu-x86_64-256-mib).

### Kết quả CP2 x86_64 ngày 29/11/2026

QEMU 8.2.2, kernel guest `6.18.33.2-microsoft-standard-WSL2`, `-m 256`, `MemTotal` 213.356 KiB. Ca tích hợp Release đạt **1/1**. Preflight nhận hai cổng. Cả hai NIC virtio xuất hiện với đúng MAC và vai trò. Trong topology N3, LAN trả lời ARP **3/3**, WAN gỡ lease/default route/DNS khi mất DHCP rồi phục hồi qua apply của Manager. Có **40/40** snapshot Runtime và **40/40** `GetOwnerStatus` trên IPC. Runtime giữ lifecycle `degraded` của fixture C1 qua toàn bài. Ba dịch vụ dừng sạch.

| Giai đoạn | Mẫu | `MemAvailable` thấp nhất (KiB) | PSS đỉnh Runtime / Manager / net-agent (KiB) |
| --- | ---: | ---: | ---: |
| Ổn định | 6 | 123.656 | 6.666 / 8.046 / 7.502 |
| Mất WAN | 5 | 127.804 | 6.701 / 7.902 / 7.330 |
| WAN phục hồi | 89 | 127.628 | 6.670 / 7.867 / 7.292 |

`MemAvailable` thấp nhất là 120,8 MiB (58,0% `MemTotal`), cao hơn ngưỡng dự phòng 25% khoảng 68,7 MiB. Swap 0 và không có OOM. Giá trị bao gồm phần kernel và môi trường chạy bài kiểm trong guest. Log, checksum và kết quả JSON ở `build/evidence/qemu-wan-lan-256mib-r6/` trên worktree HEAD `e0008b24c57d` có sửa đổi cục bộ. Các lượt chuẩn bị điều chỉnh ROM PXE, thêm account cho dnsmasq, dùng observer thay phiên `network` thứ hai và điều chỉnh assertion theo hành vi `ip` và lifecycle C1.

### Boot smoke QEMU ARM64 ngày 29/11/2026

QEMU 8.2.2 `virt`, CPU Cortex-A53, `-m 256`, kernel Ubuntu ARM64 generic `6.8.0-151-generic` và initramfs BusyBox ARM64 đạt boot smoke **1/1**. Guest xác nhận kiến trúc `aarch64`, hỗ trợ time namespace và tạo được network namespace. Hai NIC virtio xuất hiện đủ theo MAC. Ở guest này, LAN là `eth0` và WAN là `eth1`, nên thứ tự phát hiện NIC khác lượt x86_64. `MemTotal` **208.328 KiB**, `MemAvailable` lúc boot **174.472 KiB**, swap 0. Đây là số đo boot với BusyBox. Các ứng dụng Release chưa chạy trên guest ARM64. Evidence ở `build/evidence/qemu-arm64-256mib-boot/`. Gói đã tải và script dựng initramfs thử nằm dưới `build/qemu-arm64/`.

### Phạm vi tích hợp ứng dụng QEMU ARM64

Mục tiêu là build và chạy Runtime, Manager, net-agent cùng client tải trên guest ARM64 đã boot, giữ 256 MiB, hai NIC và phần tunnel để sau. Người dùng đã duyệt đường cross-build lab riêng qua gate `SBK_EDGE_QUERY_TRANSPORT_NATIVE_ONLY`.

Bộ gói GCC/G++ ARM64 và checksum đã lưu dưới `build/qemu-arm64/`. Probe C++20 tạo ELF AArch64 dùng interpreter `/lib/ld-linux-aarch64.so.1`. Log ở `build/qemu-arm64/toolchain-probe.log`. Host protoc dùng bản 36.2, SHA-256 `ad326ddc42b392551c47caf75f34dd7fa06079274b4c453fcb8ebf5282d44a81`.

1. Chốt toolchain và sysroot ARM64 khớp userspace guest. Xác minh compiler tạo đúng ELF AArch64 và dùng dynamic loader, OpenSSL và thư viện đích tương ứng. Dùng host protoc đúng phiên bản khóa với `SBK_EDGE_HOST_PROTOC_SHA256`.
2. Bổ sung đường build ARM64 opt-in cho libsodium và libzmq đã khóa. Truyền đúng build/host triplet cho ngữ cảnh Autoconf của libsodium và toolchain/sysroot cho CMake con của libzmq. Chặn phát hiện nhầm thư viện host và giữ CURVE của IPC. Phạm vi dự kiến gồm `cmake/ZeroMqDependencies.cmake`, cấu hình toolchain lab, `tools/qemu/` và fixture ARM64. Helper N3 cần dùng đường dẫn thư viện theo ABI của guest. Hợp đồng IPC, file JSON và định dạng lưu bền giữ nguyên, nên không cần migration.
3. CP1 xác minh kiến trúc và linkage của bốn executable, chạy nhóm IPC host bị ảnh hưởng. CP2 chạy lại đúng kịch bản DHCP, ARP, Runtime snapshot, Manager owner status và ngưỡng RAM trên ARM64. Dùng lại kết quả boot nếu kernel, cấu hình và initramfs liên quan giữ nguyên. Điều khiển trực tiếp NIC virtio bằng adapter triển khai, kiểm board thật và tunnel thuộc các bước riêng.

### Kết quả CP2 ARM64 ngày 29/11/2026

Release cross-build đạt với GNU 13.3.0. Các executable và CLI preflight có ELF AArch64 và loader `/lib/ld-linux-aarch64.so.1`. CMake chọn OpenSSL Crypto 3.0.13 từ sysroot ARM64. Libzmq 4.3.5 link libsodium đã khóa với CURVE, `protoc` host qua kiểm tra checksum/version. Native Release đạt **3/3** cho `manager-config-process`, `ipc-query-process` và `ipc-status-process`. [Cách chạy lại](../../tools/qemu/README.md#wanlan-trên-qemu-arm64-256-mib).

QEMU 8.2.2 `virt` chạy kernel Ubuntu ARM64 `6.8.0-151-generic`, Cortex-A53, hai vCPU, 256 MiB và hai NIC. Guest có `MemTotal` 208.332 KiB. Bài chức năng dùng TCG với `-icount shift=0,sleep=off`. Hai lượt cuối **2/2** đều có đúng WAN/LAN theo MAC, WAN gỡ địa chỉ, default route và DNS khi mất lease rồi khôi phục sau apply. LAN trả lời ARP **3/3**, Runtime **40/40** snapshot và Manager **40/40** `GetOwnerStatus` mỗi lượt. Không có swap hoặc OOM.

| Lượt | Mẫu | `MemAvailable` thấp nhất (KiB) | Phần trăm `MemTotal` |
| --- | ---: | ---: | ---: |
| R5 | 100 | 105.260 | 50,5% |
| R6 | 100 | 103.680 | 49,8% |

Mức thấp nhất **101,25 MiB** cao hơn ngưỡng 25% khoảng **50,4 MiB**. Log build nằm dưới `build/qemu-arm64/`. Log serial, JSON, ABI và hash đầu vào ở `build/evidence/qemu-arm64-wan-lan-256mib-r5/` và `build/evidence/qemu-arm64-wan-lan-256mib-r6/`. Lượt đầu phát hiện rootfs thiếu liên kết `/lib` của Ubuntu usrmerge. Các lượt TCG thời gian thực sau đó có kết quả receipt và IPC không ổn định. Hai lượt đạt dùng đồng hồ ảo, giữ timeout dịch vụ và ngưỡng RAM. Độ trễ thời gian thực, adapter điều khiển trực tiếp NIC và board thật còn cần checkpoint riêng.
