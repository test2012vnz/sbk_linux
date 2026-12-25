# Kế hoạch khởi động và phục hồi WAN schema 2 qua launcher production

Mục tiêu là để một bộ cài Linux do launcher production quản lý có thể
khởi động từ cấu hình mạng schema 2, nhận yêu cầu đổi DHCP/IP tĩnh qua
HTTPS LAN và phục hồi giao dịch sau khi tiến trình hoặc hệ thống khởi
động lại. Kiểm native trên Ubuntu VMware trong mạng thử cô lập. Giao
diện, ảnh firmware và Horus thật thuộc đợt sau.

WAN schema 2 đã qua các ca HTTPS, firewall, IPsec và rollback với các
tiến trình lab. Launcher `--run-production-ports` hiện khởi động Runtime
và Manager Web. Startup `run-config-cow` từ chối `wan_write`. Phần backend
mạng Linux dùng cho bài kiểm hiện được build dưới `BUILD_TESTING`.
[Kết quả VMware](../../build/evidence/network-wan-schema2-vmware-20261216-r1/report.md) ·
[Contract WAN](network-wan-write.md) ·
[Launcher hai UID](runtime-core-variants.md#launcher-production-hai-uid).

## Phạm vi tích hợp

- Bổ sung cấu hình opt-in ở `packaging/service/` và kiểm đường cài đặt
  với supervisor, provisioner và manifest. Dùng entrypoint có thể cài
  đặt của ConfigOwner và net-agent, tái dùng workflow WAN và các backend
  Linux đã kiểm. Cơ chế giả lập DHCP, lệnh fixture và khóa/CA lab chỉ
  nằm trong test. Giữ các UID hiện có của Runtime và Manager Web. Cấp
  quyền mạng tối thiểu cho net-agent, giới hạn socket và khóa IPC theo
  vai trò. Manager sở hữu commit/journal, net-agent sở hữu hiệu ứng
  mạng và proof, Manager Web chuyển yêu cầu và kiểm quyền.
- Khi khởi động, giữ guard cho traffic protected trước khi cho phép WAN
  chuyển tiếp. ConfigOwner xác minh store, binding và journal. Net-agent
  áp cấu hình hợp lệ và xác nhận route, resolver, nftables và IPsec theo
  policy bằng proof sau ACK của phiên mới. Web bind đúng LAN đã xác minh.
  API báo rõ trạng thái nếu đọc được trong lúc khởi động, còn quyền ghi
  WAN chỉ mở khi baseline, quyền ghi và proof đều sẵn sàng. Dùng deadline
  và lifecycle readiness hiện có, không đợi vô hạn theo PID sống.
- Duy trì một journal bền vững theo store/binding. Với startup COW, chỉ
  cho phép ghi khi nhánh active có quyền ghi hợp lệ và các điều kiện
  journal/proof đã đạt. Nhánh trial/maintenance hoặc nhánh chưa có quyền
  bị chặn. Journal thuộc nhánh khác không được phát lại. Khoanh thay đổi
  ở điểm kết nối Manager, giữ hợp đồng Root/OTA và quyền sở hữu nhánh.
- Giữ hợp đồng HTTP và IPC hiện có, ETag/CAS toàn phiên bản và retry bằng
  `Idempotency-Key`. Bản lưu giữ nguyên schema 2. Triển khai cũ khi chưa
  bật cấu hình mới giữ hành vi hiện tại và không cần di trú dữ liệu. Nếu
  CP0 tìm thấy yêu cầu sửa quyền Root/OTA hoặc đổi format dữ liệu, trình
  kế hoạch bổ sung trước khi sửa phần đó.

## Các checkpoint trên Ubuntu VMware

| Mốc | Thành phần dự kiến | Điều kiện qua mốc |
| --- | --- | --- |
| CP0 | `packaging/service/`, `apps/manager/config_ipc_lab.cpp`, khởi động nhánh COW, `apps/net-agent/CMakeLists.txt` và bộ kiểm launcher. | Chốt entrypoint cài đặt, thứ tự guard/readiness, quyền UID/capability, vị trí journal và các chế độ nhánh được ghi. Kiểm khả năng chạy namespace, nftables, XFRM và strongSwan/VICI trong VM. |
| CP1 | Launcher/provisioner/manifest, cấu hình startup Manager và entrypoint net-agent. | Khởi động từ prefix cài sạch bằng launcher đã cài. Xác minh UID/GID, phạm vi IPC, chỉ net-agent có quyền mạng cần thiết, bind HTTPS đúng LAN, và không mở ghi khi thiếu quyền nhánh, thiếu guard hoặc thiếu proof mới. |
| CP2 | `tests/integration/production_launcher_test.py`, `tests/pl10/`, fixture có sẵn trong `tests/integration/network_wan_v2_scenario.py`. | Gọi HTTPS từ client LAN riêng, đổi DHCP ↔ tĩnh và kiểm IP/gateway/DNS, quyền ghi và ETag. Restart Manager, net-agent và toàn bộ launcher với cùng store/journal. Cắt sau commit và trước proof, ngắt DHCP/VICI, đối chiếu rollback/recovery theo revision và trạng thái Linux. Kiểm COW từ chối ghi khi trial/maintenance và không replay journal khác nhánh. Capture có đối chứng ESP, LAN và NAT, với 0 gói protected plaintext trên WAN. |
| CP3 | Native Debug/Release và sanitizer cho phần C++ thay đổi, tài liệu kỹ thuật, `SESSION.md` và evidence. | Hồi quy launcher, API Mạng v1/v2, WAN schema 1 và cấu hình không opt-in. Lưu checksum build, tiến trình qua launcher, trace revision/restart, capture và phạm vi test. Phân biệt rõ pass, skip và phần còn chờ target. |

Dùng `p3-production-launcher-validation`, `pl10-network-read-process`,
`pl10-network-observed-netns`, `pl10-network-wan-write-netns` và hai CTest
`pl10-network-wan-schema2-*` làm hồi quy. Ca nghiệm thu mới phải gọi CLI
launcher trên prefix cài sạch. Sau mỗi mốc, lưu bằng chứng rồi dọn các
process, namespace, khóa test, tệp trao đổi và đầu ra tạm của mốc. Giữ
evidence và cache còn dùng. Chỉ cập nhật tiến độ trong chat hiện tại.

## Kết quả rà soát CP0

- `--run-production-ports` chỉ nhận Runtime và Manager Web. ConfigOwner
  và net-agent cần entrypoint cài đặt riêng. Backend WAN hiện có chốt
  quyền theo namespace và danh tính cổng lab, nên chưa thể đóng gói các
  binary lab để vận hành như production. Guard cần nguồn policy tin cậy
  trước khi mở forwarding. Cơ chế tiếp quản sau crash cần xác minh quyền
  trên các đối tượng nftables/XFRM do tiến trình cũ để lại.
- `run-config-cow` và composition hiện tại từ chối `wan_write` khi có
  nhánh được chọn. Handoff boot xác nhận danh tính store/nhánh. Quyền
  ghi WAN vào nhánh cần điều kiện hiệu lực riêng và phải giữ ràng buộc
  trial/maintenance của Root. Site receipt cũng phải đến từ thành phần
  sở hữu phần site của apply. Receipt do harness phát chưa đủ cho gate đó.
- Ubuntu 22.04.5 đã kết nối lại bằng SSH. Kiểm đọc Netlink/XFRM/nftables
  trong namespace riêng đạt. VM có nftables 1.0.2, trong khi evidence WAN
  schema 2 dùng bộ 1.0.9 và strongSwan riêng. Ổ gốc còn khoảng 885 MB, nên
  dùng tmpfs cho build kiểm journal. Các lần chạy trước được giữ lại.
- Bản sửa độc lập trên `WanWorkflow` xác minh mọi version trong journal
  đã commit trước khi dọn staging. Khi journal thuộc store, binding hoặc
  epoch khác, Manager giữ nguyên cả hai file và dừng trước khi phát lại.
  Đường kiểm trong `manager-config-process` bao gồm version dự kiến,
  ứng viên, bản rollback và trường hợp đúng binding.

## Kết quả checkpoint capability của supervisor

Supervisor yêu cầu UID/GID riêng cho `net-agent` và giới hạn năm bộ
capability theo danh sách mạng trong deployment. Kiểm `/proc` qua CLI
supervisor xác nhận danh sách có quyền và danh sách rỗng sau exec và
restart. Thiếu credential hoặc quyền trong launcher từ chối khởi động.
Ubuntu VMware đạt 60 ca capability, launcher, startup, process evidence
và COW. Hồi quy P3 đã cài đạt HTTPS v3, CURVE IPC và restart trên profile
1 và 2 Ethernet. Các kết quả này chưa bao gồm production WAN schema 2.
[Contract credentials](gateway-provisioning-permissions.md#supervisor-credentials) ·
[Bằng chứng VMware](../../build/evidence/network-wan-production-launcher-vmware-caps-r1/report.md).

[Kế hoạch chi tiết cho manifest bốn service và quyền ghi WAN trên nhánh COW](network-wan-cow-production-plan.md).
