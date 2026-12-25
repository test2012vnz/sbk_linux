# sbk-edge-manager

Sở hữu cấu hình persistent, tài khoản, REST/HTTPS, lịch sử và diagnostic. Drogon nằm ở boundary HTTP của dịch vụ này. API gửi command qua IPC tới Runtime; không mở bus hay ghi thiết bị trong HTTP handler.

PL06.3B đã triển khai static library `sbk::edge::config_owner`: một writer, audited file config, authority/admission, bounded handles/views và apply receipt model. Xem [technical](../../docs/development/config-owner.md). Field applier và Web config sản phẩm thuộc các mốc sau.

PL10 có executable tùy chọn `sbk-edge-manager-web` dùng Drogon/HTTPS loopback,
login/logout và quyền đọc capabilities qua Runtime IPC. Root option
`SBK_EDGE_ENABLE_MANAGER_WEB` mặc định OFF. Không mở bus hoặc sửa persistent
config từ route này. Xem [contract/provision/TLS](../../docs/development/pl10-manager-https.md)
và [kết quả native](../../docs/development/pl10-software-native.md); LAN/target/HIL
chưa nghiệm thu bằng scope native này.

API WAN tùy chọn của bản Manager Web Linux gửi thay đổi DHCP/IP tĩnh
qua một peer CURVE riêng. ConfigOwner thực hiện CAS và phối hợp
apply/readback/rollback với net-agent.
[Cấu hình và hợp đồng WAN](../../docs/development/network-wan-write.md).

PL06.4 thêm một API [factory_reset(context)](../../docs/development/factory-reset.md), cùng worker/pools; trusted environment/catalog, epoch fence và recovery. [CP2 native](../../docs/releases/pl06.4-factory-reset-native.md) gồm file backend thật +lab participant model, chưa real service purge/GPIO/production.

PL06.5 thêm `sbk::edge::config_ipc_adapter` để đọc status, lấy projection và nhận receipt từ network participant. Chương trình lab dùng FileConfigStore trong thư mục tạm và sinh key riêng. [Technical Manager config IPC](../../docs/development/manager-config-ipc.md).
