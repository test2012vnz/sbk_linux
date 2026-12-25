# MX05 Runtime → Manager · Cảnh báo LAB trong RAM

MX05 CP2a dùng Runtime làm chủ bus RS485 và Manager làm chủ trạng thái
cảnh báo. Runtime đọc SG33CX, giải mã công suất phát rồi công bố
`EvnProjection`. Worker Manager dùng `QueryClient` đọc trường
`EvnMetric::production_kw` qua IPC hiện hành. Worker giữ một view hiện tại,
transition gần nhất và bộ đếm. Toàn bộ trạng thái cảnh báo thuộc vòng đời
process Manager ở chế độ RAM. Bootstrap LAB có thể bật kho SQLite riêng
để giữ checkpoint cảnh báo qua restart.

## Bootstrap và quyền

- Build với `SBK_EDGE_ENABLE_MX05_LAB=ON`. Manager LAB nhận cấu hình
  `mx05` khi chạy foreground có polling. Cấu hình gồm
  `endpoint_directory`, `secret_key_file`, `public_key_file`,
  `server_key_file` và `actor`. Các đường dẫn tuyệt đối trỏ đến bộ key LAB.
  `actor` là số dương do bootstrap tin cậy cấp. Giá trị `null` cấp quyền
  quan sát. Công tắc CMake mặc định `OFF`.
- Runtime LAB dùng `mx05_telemetry_peer: true` để nạp
  `mx05-alarm.public` từ thư mục key Runtime. Peer có quyền đọc telemetry.
  Bootstrap Manager và Runtime dùng cùng miền đồng hồ monotonic.
- Cổng ACK của CP2a là pipe nội bộ của Manager LAB. `mx05-status` trả về
  Manager epoch và occurrence. Lệnh `mx05-ack` nhận JSON gồm
  `manager_epoch`, `rule_id`, `occurrence_id`, `budget_ms`. Worker kiểm
  deadline, actor của bootstrap, epoch và occurrence đang active trước khi
  áp dụng. ACK lặp đúng bộ ID trả `already_acknowledged` và giữ nguyên
  actor, thời điểm ACK đầu tiên. Lệnh `mx05-maintenance` nhận `enabled`
  và `budget_ms` từ cùng pipe. Ngân sách lệnh tối đa 1.000 ms, queue 8 slot.

## Chất lượng dữ liệu và vòng đời

| Hành vi | Contract CP2a |
| --- | --- |
| Poll | 200 ms giữa lượt khởi đầu, deadline IPC 150 ms, một lượt đang chạy. RPC nằm ngoài lock của worker và ngoài vòng xử lý ConfigOwner. |
| Mẫu hợp lệ | Epoch, site revision và sequence hợp lệ. Timestamp capture và trường có thứ tự theo đồng hồ monotonic. Giá trị hữu hạn, quality GOOD và tuổi theo contributor cũ nhất tối đa 600 ms, đồng thời còn trong `max_age` của capture. |
| Mở và hết cảnh báo | Từ 75 kW trở lên đủ 1 giây thì mở. Từ 70 kW trở xuống đủ 2 giây thì hết. Khoảng hở mẫu quá 800 ms khởi động lại delay. Capture khác có cùng timestamp điểm đo chỉ là mẫu đã quan sát. |
| Mất dữ liệu hoặc maintenance | Poll lỗi, field hết tuổi hoặc quality lỗi báo nguồn unavailable và hủy delay dở. Maintenance dừng transition trong lúc bật. Occurrence và ACK đang có được giữ trong cả hai trường hợp. |
| Runtime restart | Manager báo mất nguồn rồi nhận epoch Runtime mới. Occurrence và ACK còn trong Manager. Mẫu mới phải đủ delay mới làm chuyển trạng thái. |
| Manager restart | Worker mới bắt đầu rỗng và có Manager epoch mới. Khi telemetry tiếp tục vượt ngưỡng đủ delay, worker mở occurrence mới. Token từ Manager epoch trước bị từ chối kể cả khi số occurrence trùng. |
| Shutdown | Đóng nhận lệnh, chờ poll hữu hạn kết thúc, trả `stopped` cho lệnh còn chờ và join worker trước khi dừng IPC Manager LAB. |

## Kho lưu bền LAB

- Manager nhận tùy chọn `mx05.store` là đường dẫn tuyệt đối tới SQLite
  trong thư mục riêng `0700` thuộc UID của Manager. File kho có quyền
  `0600`. Bỏ tùy chọn này giữ chế độ RAM của fixture cũ. Kho riêng không
  dùng chung schema, vòng đời hoặc quota của OP02, OP01 hay OTA.
- Schema v1 giữ một checkpoint cho rule LAB. Bản ghi gồm ID cao nhất
  đã cấp, occurrence còn mở nếu có, rule revision, actor và thời điểm
  ACK đầu tiên. ID/revision lưu dưới dạng số thập phân để giữ đủ miền
  `uint64`. Thời điểm quan sát nội bộ giữ đơn vị monotonic của lúc ghi,
  dùng để đối chiếu bằng chứng, không tham gia deadline ở phiên boot mới.
  Delay, watermark telemetry, queue và số đếm vẫn theo vòng đời process.
- Worker là owner duy nhất của SQLite và bộ đánh giá rule. Giao dịch
  hoàn tất trước khi công bố raise, clear hoặc ACK. Storage dùng rollback
  journal `DELETE`, `synchronous=EXTRA`, tối đa 16 trang chính 4 KiB và
  chờ lock SQLite ngắn. File khóa riêng giữ một writer, cho phép SQLite
  giải phóng journal sau mỗi giao dịch. I/O nằm ngoài mutex công bố view.
- Sau restart, Manager cấp epoch mới, đọc checkpoint đã commit trước
  khi nhận mẫu Runtime. Cảnh báo active giữ ID, rule revision và ACK.
  Telemetry cần mẫu mới hợp lệ mới được công bố là `good`. Cảnh báo đã
  clear giữ mốc ID để lần raise sau cấp ID mới.
- ACK lặp cùng occurrence và epoch đang chạy giữ actor/thời điểm đầu,
  không thực hiện giao dịch thứ hai. Khi lần ghi thất bại và checkpoint
  cũ đọc lại được, giữ nguyên trạng thái và trả `503 manager_unavailable`
  theo API hiện hành. Có thể thử lại khi kho ghi được. Khi chưa xác định
  được commit, worker ngừng ghi và chờ mở lại kho qua restart. File hoặc
  schema không hợp lệ bị từ chối khi cấu hình đã yêu cầu lưu bền.

## Kiểm thử

Trong native build đã cấu hình các dependency LAB và RTU, bật công tắc rồi
build nhóm target. CTest ghép worker unit và process Runtime, Manager, PTY.

```sh
cmake -S . -B build/linux-debug -DSBK_EDGE_ENABLE_MX05_LAB=ON
cmake --build build/linux-debug --target mx05_alarm_service_test sbk-edge-manager-config-lab \
  sbk-edge-runtime-service sbk-edge-ipc-lab sbk-edge-dv01-rtu-lab
ctest --test-dir build/linux-debug --no-tests=error -L mx05 --output-on-failure
```

Kết quả native, biến thể build và bằng chứng được ghi trong
[checkpoint CP2a](../development/mx05-cp2a-runtime-manager-plan.md#kết-quả-native).
Phần API/Web có [contract CP2b](mx05-pl10-web-lab.md). Tích hợp storage
trên Horus và OP01 có checkpoint riêng.

[Kết quả lưu bền LAB trên Ubuntu VMware](../../build/evidence/mx05-durable-web-vmware/final/receipt.md).
