# Kế hoạch kiểm Web OTA r27 trên Horus R1

Web OTA r27 đã qua ca confirm B1 và ca hai lượt thử rồi rollback trên
QEMU ARM64 trong Ubuntu VMware. Root xác thực lại hồ sơ slot trong lúc
đọc FIT và rootfs, rồi trả `phase=3`, `media_error=0`, `journal_error=0`.
Hai ca VMware cùng xuất phát từ snapshot đã arm của job
`633779fd640948c3a2e253a8d9c4a171`. Horus thật chờ một lượt kiểm riêng
sau khi được phép nạp. [Bằng chứng r27](../../../build/evidence/wan-nb-r27-vmware/report.md).

## CP0 · Chuẩn bị ảnh và đường phục hồi

- Dùng bộ `horus-r1-ota-compact-wan-nb-vmware-r27` đã ký bằng CA lab.
  Đối chiếu `update.img` SHA-256
  `25ff76536c50a6652cf867c3811d233576509a192d683864d47d87aa1feca024`
  và B1 SHA-256
  `1655be17c789f193b77e7c0a4dfbe7027f0e5819dba61b2f245c206c0503e008`.
  Ảnh nạp dài 238.225.994 byte. Layout tối thiểu gồm GPT dự phòng dài
  253.772.288 byte, trong trần 256.000.000 byte. [Checksum bộ ký](../../../build/boards/sbk-edge-horus/artifacts/horus-r1-ota-compact-wan-nb-vmware-r27/SHA256SUMS.txt).
- Xác nhận đúng variant Horus R1 và eMMC, đường console UART, nguồn ổn
  định và bộ phục hồi phù hợp với board. Nạp factory sẽ khởi tạo lại
  userdata, staging và kho OTA. Sao lưu cấu hình, dữ liệu và hồ sơ
  danh tính thiết bị theo quy trình đang dùng trước khi nạp. Giữ bản
  sao tại máy quản trị, ngoài thư mục log kiểm thử.
- Chuẩn bị hai ca độc lập bắt đầu từ factory r27 ổn định ở A, generation
  1, còn 0 vé. Dùng môi trường bench đã chuẩn bị lại cho mỗi ca. Chốt
  quyền nạp và phạm vi sao lưu trước khi chạy trên Horus.

## CP1 · Truy cập Web từ máy quản trị

- Ghi IP LAN từ console. Dùng máy tính trên LAN quản trị mở
  `https://<IP-LAN>/` bằng trình duyệt. Chứng chỉ phải có IP SAN khớp
  IP thực tế và xác minh được bằng CA đã cấp. Đối chiếu chuyển hướng
  HTTP 80 sang đúng địa chỉ HTTPS 443, đăng nhập quản trị và listener
  chỉ mở trên LAN theo hardware profile. [Cách cấp TLS và tài khoản](web-ota.md#bật-web-ota-sau-khi-nạp-factory).
- Ghi nhận boot A ổn định, `chronyc tracking` báo `Leap status: Normal`,
  ba dịch vụ của health gate sẵn sàng và nguồn NTP kiểm thử có thể
  phục hồi. Dừng bài kiểm nếu TLS, nguồn thời gian hoặc console chưa sẵn sàng.

## CP2 · Xác nhận B1 qua Web

1. Giữ NTP đồng bộ. Upload B1 từ Web và ghi job ID. Chờ `verified`,
   chọn cài và ghi thời điểm reboot. Theo dõi UART qua lượt trial B.
2. Đăng nhập lại cùng IP và truy vấn đúng job. Tiêu chí đạt là Root
   ghi `phase=3`, `media_error=0`, `journal_error=0`, Web trả
   `confirmed`, rồi board chạy ổn định từ B generation 2 với 0 vé.
3. Đối chiếu đây là release B1, đọc được cấu hình và dữ liệu hiện hành,
   giữ định danh thiết bị và kết nối Web sau reboot. Lưu receipt Web,
   trích serial và trạng thái Root của lượt thử.

## CP3 · Rollback B1 qua Web

1. Bắt đầu từ factory r27 độc lập ở A. Dùng nguồn NTP bench đã chuẩn bị.
   Giữ NTP đồng bộ ở boot cài đặt và cho hai boot thử B khởi động mà
   chưa có nguồn đồng bộ. [Cách tạo điều kiện rollback theo boot đã kiểm trên r21](web-ota.md#tái-hiện-rollback-b1-qua-web).
2. Cài B1 qua Web và theo dõi UART. Tiêu chí đạt là đúng hai lượt trial
   B tiêu hết vé, board tự về A ổn định generation 1, còn 0 vé. Khi
   A lên, khôi phục nguồn NTP, xác nhận đồng bộ và truy vấn đúng job
   tới `rolled_back`. Kiểm Root đã nhả source hold và các dịch vụ đã
   trở lại trạng thái sẵn sàng.
3. Thu `MemAvailable` thấp nhất và trạng thái swap/OOM của mỗi ca trên
   profile RAM 256 MiB. Lưu receipt HTTPS và serial đã loại thông tin
   xác thực, cùng SHA của bộ ảnh. Khi slot, job, hash hoặc health khác
   kỳ vọng, giữ log và dừng ca tại chỗ để đối chiếu.
