# Platform adapters

PL06.2 bổ sung DurableFiles contract và Linux implementation cho file config persistence: pin root/lock, read/write/sync/publish và error outcomes, không quyết config nghiệp vụ hoặc tạo Manager thread. [Technical](../docs/development/file-config-store.md) phân biệt backend đã có với owner/reset/field IO chưa triển khai.

Contract và implementation về OS, resource resolver/HardwareRegistry, serial/GPIO/CAN/RTC/watchdog, network, lifecycle, clock và UpdateBackend. Có backend `linux` và `mock`; core không rẽ nhánh theo model board.

Chỉ mock ở profile test khai báo rõ; không fallback ngầm từ tài nguyên thật bị lỗi sang mock. Shared interface tại `platform/include/sbk_edge/platform/`: resolver/factory/owner, RuntimeEpochProvider và HardwareRegistryStore. Target `sbk::edge::platform` hiện là STATIC cho store envelope; `platform_mock` cung cấp backend lab, `platform_linux` cung cấp OS epoch. Xem [backend mock](../docs/development/mock-resource-backend.md) và [registry/store](../docs/development/hardware-registry.md).

Bước 5 thêm ResourceProbe/ResourceWorker/Factory, WorkerPolicy và ThreadResourceWorkerFactory vào target platform. Worker có queue probe bounded, monotonic deadline và stop token; không mở field IO. Runtime engine dùng các interface này; xem [lifecycle lab](../docs/development/runtime-lab-engine.md). P2 đã có main run-lab cùng signal/output process adapter Linux; Linux field-resource driver chưa triển khai.

P1 đặt platform/mock trong nhánh build variant development. RuntimeCore không link concrete resource backend platform_linux/mock. Sau review R1, target platform chung chọn Linux file-input adapter để config đọc regular file qua descriptor đã xác minh; public contract không chứa syscall hoặc kiểu Linux. Linux implementation cần O_PATH/fstat và procfs descriptor access, lỗi capability trả I/O error. Xem [file input và review fixes](../docs/development/file-input-and-review-fixes.md).

Root production configure hiện bị chặn vì thiếu real resource backend, không có artifact production. Xem [core và variant](../docs/development/runtime-core-variants.md).
