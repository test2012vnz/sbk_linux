# Lab configurations

Fixture hợp lệ cho profile 1/2/3 RS485 và 1/2/4 Ethernet cùng topology lab được tạo theo từng đợt duyệt. Hardware inventory tách khỏi role WAN/LAN của cấu hình công trình. Cùng executable phải đọc được các inventory khác nhau mà không rebuild.

G0.1 đã tạo ba file `lab-1rs485-1eth.hardware.json`, `lab-2rs485-2eth.hardware.json`, `lab-3rs485-4eth.hardware.json`. Đây là declaration-only fixture, `environment: lab` và RS485 adapter mock khai báo rõ; chưa có backend chạy thiết bị. Xem [contract hardware config](../../docs/development/hardware-config-v1.md).
