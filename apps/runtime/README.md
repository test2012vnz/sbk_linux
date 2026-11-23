# sbk-edge-runtime

Sở hữu polling, transport thiết bị, snapshot, tổng hợp site và thực thi điều khiển. Mỗi physical RS485 bus có đúng một owner/context. Mọi lệnh điều khiển đi qua arbitration, kiểm revision và deadline trước dispatch.

Đã có CLI G0.1: `sbk-edge-runtime --validate-hardware --hardware-config FILE`, JSON output và exit code có contract. Chỉ kiểm cấu hình khai báo, không resolve/mở thiết bị hoặc báo ready cho control. Thư mục hiện chưa có daemon/polling hoặc chức năng điều khiển.

Xem [hardware config v1](../../docs/development/hardware-config-v1.md) và [build/test](../../docs/development/linux-build.md).
