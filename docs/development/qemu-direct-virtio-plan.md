# Net-agent quản lý NIC virtio trên QEMU ARM64

## Phạm vi

Mục tiêu là dùng hai NIC virtio của guest ARM64 256 MiB làm cổng WAN/LAN thật của net-agent lab. Cấu hình phần cứng dùng MAC theo ID logic. Manager chuyển cấu hình JSON qua IPC. WAN dùng DHCP và LAN giữ địa chỉ IPv4 tĩnh. Phần tunnel để sau.

Người dùng đã ủy quyền tự lập kế hoạch, tự duyệt và triển khai trong phạm vi kế hoạch QEMU hiện hành. Mốc này dùng chế độ lab tường minh. Schema, IPC, định dạng lưu bền và đường chạy N3 veth giữ hành vi hiện có. Adapter board sản phẩm cần một mốc riêng.

## Triển khai

1. Mở rộng rtnetlink để đọc bus và thiết bị cha. Backend lab chỉ nhận chế độ virtio khi đang ở namespace guest đã pin, inventory có tối đa hai Ethernet và toàn bộ NIC được khai báo theo MAC. Kiểm bus virtio, ifindex, MAC, alias của fixture, IPv6 và trạng thái sở hữu trước apply. Dùng lại transaction, readback và cleanup hiện hành. Từ chối topology lạ, NIC ngoài inventory, firewall hoặc tunnel trong chế độ này.
2. Runner dùng hai TAP riêng trong một network namespace tạm của host. DHCP/DNS fixture nối WAN TAP. Peer LAN có địa chỉ tĩnh. Supervisor trong guest chuyển đúng hai NIC từ fixture vào namespace của bài kiểm. Cả hai vòng thao tác chỉ dùng tài nguyên của QEMU. Dùng lại runtime, manager, DHCP client, tải IPC và sampler của checkpoint trước.
3. Chạy kiểm hồi quy N3 và ca từ chối direct mode với veth trên host. Chạy CP2 ARM64 với nhận lease WAN, kết thúc DHCP child, gỡ route/DNS, giữ kết nối LAN, apply lại và dừng sạch. Kiểm đủ 40 snapshot và 40 trạng thái Manager, RAM khả dụng ít nhất 25% `MemTotal`, swap 0 và không OOM. Ghi checksum và log riêng. Kịch bản lease-loss dùng cùng cơ chế fault đã có. Sự kiện mất carrier cần kiểm riêng sau khi chốt policy.

Phạm vi file gồm `platform/linux/*/netlink_ipv4.*`, `apps/net-agent/*/linux_network_backend.*`, executable/fixture net-agent lab, runner và scenario QEMU, tài liệu net-agent và `SESSION.md`.

## Kết quả checkpoint direct virtio

Ba ca WSL native đạt, gồm DHCP/DNS và renew, sai index của peer N3, và chế độ virtio từ chối veth có đúng MAC/shape trước mọi kernel write. Bài ARM64 Release `--direct-virtio` đạt với QEMU `virt` Cortex-A53, hai vCPU, 256 MiB và hai NIC. Peer ghi hai DHCPACK cho WAN MAC `52:54:00:25:60:01`. LAN ping qua NIC tới peer **3/3**, IPC Runtime **40/40** và Manager **40/40**. Agent dừng sạch và snapshot DUT trở về baseline. `MemAvailable` thấp nhất **125.160 KiB** trên `MemTotal` **208.332 KiB**, không swap hoặc OOM. Evidence ở `build/evidence/qemu-arm64-direct-virtio-r2/`. Lượt đầu guest đạt nhưng định dạng marker làm runner bỏ kết quả. Lượt cuối đã sửa và lưu đủ JSON/log.

## Đối chiếu TCG thời gian thực

Chạy cùng topology direct với đồng hồ TCG thời gian thực để xác định phần còn dao động từ checkpoint N3. Thêm tùy chọn runner `--wall-clock`, giữ profile RAM, hai NIC, fixture và deadline dịch vụ. Chạy một lượt xác minh chức năng, đo `MemAvailable` và IPC, ghi riêng kết quả. Nếu còn lỗi, khoanh vùng theo bước DHCP/apply/IPC và giữ đầy đủ bằng chứng. Kiểm timing board và policy carrier thuộc mốc riêng.

Lượt đầu nhận hai DHCPACK nhưng Runtime trả `clock_domain_mismatch` ở snapshot số 18. Sau lỗi, cleanup fixture giết tiến trình agent khi DHCP child còn giữ namespace guest. Sửa đường dừng fixture để gửi `quit` trước khi phải kill, giữ lỗi gốc trong log và ghi `clock_failed`, số capture và số phản hồi để phân biệt clock guard với capture quá 5 ms. Phạm vi sửa ở scenario QEMU, giữ nguyên xử lý IPC và deadline dịch vụ.

Lượt chẩn đoán R2 ghi Runtime 40 capture, `clock_failed=false`, 41 reply gồm HELLO, nhưng fixture vẫn chờ receipt apply lại của net-agent. Kết quả thời gian thực vẫn mở. [Xử lý capture quá ngân sách](qemu-ipc-capture-overrun-plan.md) được kiểm riêng với tình huống lỗi snapshot đã quan sát.

Chẩn đoán receipt tiếp theo giới hạn trace trong `dhcp-virtio`. Ghi lỗi codec/protocol, thời gian RPC và lượt gửi receipt `applied` mà không ghi payload. Khi chờ apply hết hạn, lấy trạng thái nội bộ Manager và log agent. Dùng lại kịch bản thời gian thực một lượt với binary ARM64 mới. Giữ nguyên protocol, deadline và state machine của net-agent.

R3 nhận hai DHCPACK. Runtime trả đủ 40 snapshot và giữ clock guard hợp lệ. Trace ghi `deadline_expired` khi mở session ban đầu và một receipt `applied` thành công, sau đó Manager còn chờ apply lại. Bước chẩn đoán tiếp theo ghi riêng các event `bound`, `renew` và `deconfig` tại entrypoint DHCP hook của fixture thời gian thực. Dữ liệu này phân biệt peer đã phát ACK với việc BusyBox đã chuyển metadata lease cho agent. Wrapper nằm trong fixture QEMU, giữ nguyên BusyBox, hook, net-agent và deadline phía dịch vụ.

R4 ghi cả hai hook `bound`, cùng lỗi `deadline_expired` và `busy` ở `OpenParticipant`. Một snapshot sau hai capture quá budget trả `busy` với clock guard còn hợp lệ. Chạy một lượt đối chiếu đồng hồ thời gian thực với TCG một luồng, giữ hai vCPU và mọi deadline ứng dụng. Mục tiêu là khoanh vùng thêm ảnh hưởng bộ lập lịch emulator trong cùng profile RAM.

Lượt TCG thời gian thực một luồng dừng ở chờ đăng ký net-agent. Các log thời gian thực được giữ riêng dưới `build/evidence/qemu-arm64-direct-virtio-wall-clock*/`. Mốc chức năng 256 MiB dùng đồng hồ ảo đã đạt. Kiểm thời gian thực cần môi trường ARM64 native hoặc board khi có, vì TCG hiện không tái lập được timing của IPC và lease apply.

## Kiểm chuyển trạng thái carrier WAN

Thêm ca chẩn đoán `--carrier-probe` trên runner direct với đồng hồ ảo. Host điều khiển `set_link` qua socket QMP riêng của đúng tiến trình QEMU để tạo carrier down/up trên NIC WAN. Guest xác minh `LOWER_UP` đổi trong khi cổng còn admin-up, LAN ping được peer, rồi ghi trạng thái địa chỉ và default route khi mất carrier. Sau khi bật lại, tiếp tục checkpoint lease-loss đang có. Phạm vi là runner và fixture QEMU. Bài này tập trung đo hành vi kernel/agent hiện tại để làm cơ sở chốt policy carrier sau, giữ nguyên schema, deadline và state machine ứng dụng.

**Kết quả** `--carrier-probe` đạt **1/1** trên ARM64 256 MiB. QMP ghi carrier down và up. Khi mất carrier, NIC WAN vẫn admin-up và có `NO-CARRIER`, địa chỉ `192.0.2.20/24` còn trong lease, default route gắn `linkdown` và LAN vẫn ping được peer. Sau bật lại, lease hợp lệ và checkpoint lease-loss tiếp tục đạt IPC **40/40** mỗi dịch vụ, LAN **3/3**, `MemAvailable` thấp nhất **120.240 KiB**, swap 0 và không OOM. Evidence ở `build/evidence/qemu-arm64-direct-virtio-carrier-r2/`. Runner giữ serial live trong filesystem Linux để tránh lỗi đọc đồng thời trên DrvFS, sau đó chép log sang thư mục evidence.
