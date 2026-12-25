# Web UI

Frontend Vue 3, TypeScript, Vite, Vue Router và vue-i18n, kế thừa phần phù hợp của Aster ESP32. Node phục vụ build/test; artifact Web do Manager phục vụ. Hiển thị capability/port inventory từ API, không hard-code số tab RS485/Ethernet.

Cấu trúc `src/`, `public/` và dependency manifest được tạo khi triển khai frontend đã được duyệt. Thư mục hiện chưa có ứng dụng Vue.

## Mockup thiết kế (hiện có)

- [`web.html`](web.html) — bản demo HTML/CSS/JS, mở trực tiếp trong trình duyệt để xem bố cục và luồng tương tác.
- [Thiết kế giao diện gateway](gateway-design/README.md) — tài liệu và hình tham chiếu.

## Xem cổng từ Runtime lab (PL10 đợt đầu)

Sau khi build target `sbk-edge-runtime` trên Linux, lưu stdout của một lần chạy lab thành JSONL:

```sh
./build/linux-debug/apps/runtime/sbk-edge-runtime --run-lab \
  --hardware-config configs/lab/lab-2rs485-2eth.hardware.json \
  --duration-ms 200 > /tmp/pl10-ports.jsonl
```

Mở `web.html#gw-ports-snapshot` trong trình duyệt và chọn tệp JSONL. Màn hình đọc event `started` của một lần chạy, giới hạn tệp 256 KiB, rồi hiển thị tab và trạng thái RS485/Ethernet theo ID trong snapshot. Tệp được đọc trong bộ nhớ trình duyệt. Tệp không hợp lệ sẽ xóa danh sách đã nạp và hiển thị lỗi. Xóa tệp JSONL khi xem xong.

Có thể đổi `--hardware-config` sang `configs/lab/lab-1rs485-1eth.hardware.json` hoặc `configs/lab/lab-3rs485-4eth.hardware.json` với cùng executable. Mục **Sơ đồ mẫu** và các màn hình demo khác tiếp tục dùng dữ liệu mẫu. Bản chụp phục vụ kiểm thử native với dữ liệu mô phỏng tại thời điểm khởi động; Web API đã có ở mục dưới, xác minh cổng trên phần cứng còn thuộc gate target. Xem [contract JSONL](../docs/development/runtime-lab-cli.md).

## Nguồn trực tuyến qua API lab PL10

Mục **Runtime trực tuyến** đọc `GET /api/v1/hardware/capabilities` cùng origin khi demo được phục vụ bởi harness PL10 có phiên lab được cấp quyền. Danh sách và chi tiết lấy từ Runtime IPC qua adapter Manager C++. UI hiển thị chưa có dữ liệu khi chưa đăng nhập, thiếu quyền, mất IPC hoặc snapshot hết hạn. Trạng thái resource hết tuổi hiển thị dữ liệu cũ.

Harness kiểm thử chỉ bind loopback. Mở file HTML trực tiếp tiếp tục dùng nhập JSONL.
Đã có [Manager Drogon/HTTPS](../docs/development/pl10-manager-https.md) loopback
với form đăng nhập/đăng xuất, cookie HttpOnly và kiểm quyền backend. Khi được
service phục vụ, CSP chặn Chart/font CDN của demo; danh sách/chi tiết cổng và
form hoạt động bằng code tại chỗ. LAN/target và Web sản phẩm chưa nghiệm thu.
Xem [projection API](../docs/development/pl10-capabilities-web-api.md).
