# sbk-edge-manager

Sở hữu cấu hình persistent, tài khoản, REST/HTTPS, lịch sử và diagnostic. Drogon nằm ở boundary HTTP của dịch vụ này. API gửi command qua IPC tới Runtime; không mở bus hay ghi thiết bị trong HTTP handler.

PL06.3B đã triển khai static library `sbk::edge::config_owner`: một writer, audited file config, authority/admission, bounded handles/views và apply receipt model. Xem [technical](../../docs/development/config-owner.md). Daemon Drogon, HTTP/login và field applier thuộc các mốc sau.

PL06.4 thêm một API [factory_reset(context)](../../docs/development/factory-reset.md), cùng worker/pools; trusted environment/catalog, epoch fence và recovery. [CP2 native](../../docs/releases/pl06.4-factory-reset-native.md) gồm file backend thật +lab participant model, chưa real service purge/GPIO/production.

PL06.5 thêm `sbk::edge::config_ipc_adapter` để đọc status, lấy projection và nhận receipt từ network participant. Chương trình lab dùng FileConfigStore trong thư mục tạm và sinh key riêng. [Technical Manager config IPC](../../docs/development/manager-config-ipc.md).
