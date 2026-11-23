# Mock backend

Đã có `MockResourceCatalog`, `MockResourceResolver` và `MockResourceFactory` trong G0.2 bước 3. Backend resolve RS485/Ethernet theo inventory/catalog, kiểm physical alias conflict, giữ lease độc quyền giữa các factory dùng cùng catalog và cleanup owner qua RAII. Fault before/after acquire phải được khai báo rõ; clock/cancellation có thể được cấp từ test.

Public API: `include/sbk_edge/platform/mock/mock_resource_backend.hpp`, target `sbk::edge::platform_mock`. Xem [interface, giới hạn và lệnh kiểm thử](../../docs/development/mock-resource-backend.md). Fake clock theo checkpoint hiện nằm trong unit test, chưa là thư viện simulator tổng quát.

Bước 5 thêm MockResourceProbe, dùng cùng catalog context và owner đang active để kiểm simulated health/link; Runtime engine dùng ThreadResourceWorkerFactory để chạy probe/heartbeat. Xem [runtime lifecycle](../../docs/development/runtime-lab-engine.md). Chưa có field transport hoặc Modbus device simulator; mock pass không chứng minh timing điện, driver, network kernel hoặc boot rollback thật.
