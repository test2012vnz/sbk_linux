# Platform adapters

Contract và implementation về OS, resource resolver/HardwareRegistry, serial/GPIO/CAN/RTC/watchdog, network, lifecycle, clock và UpdateBackend. Có backend `linux` và `mock`; core không rẽ nhánh theo model board.

Chỉ mock ở profile test khai báo rõ; không fallback ngầm từ tài nguyên thật bị lỗi sang mock. Shared interface đặt tại `platform/include/sbk_edge/platform/` khi được triển khai.
