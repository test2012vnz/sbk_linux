# CT02 Arbitration và vòng đời lệnh

Mục tiêu là Runtime xử lý lệnh lặp, hết hạn, đổi owner hoặc đổi binding trước khi giao lệnh cho executor. Phạm vi nghiệm thu là native và QEMU ARM64 256 MiB, hai Ethernet, từ snapshot và transport lab DV05/CT01. Không mở API ghi hoặc phát lệnh tới board thật trong bước này. [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#7-điều-khiển-năng-lượng) · [CT01](ct01-site-aggregation-plan.md).

## CT02.1 Admission thuần

- Thêm bộ arbitration trong `libs/control`, test native trong `tests/unit/control` và tài liệu kiến trúc. Một instance sở hữu một binding thiết bị và chạy trên luồng logic Runtime duy nhất. Composition lựa chọn capability, range và lease từ điều kiện thiết bị, nguồn được xác thực và mode đã áp dụng. Chặn trước admission và đánh giá lại ngay trước khi bàn giao cho adapter.
- Lệnh lab gắn binding đầy đủ, nguồn, lease generation của nguồn, command ID tăng trong mỗi lease, giá trị W và deadline monotonic. Chỉ giữ một ứng viên active và watermark cố định theo nguồn, không lưu hàng chờ theo thiết bị. Lease mới phải tăng generation. Hủy lease không giảm watermark generation. Deadline tới đúng mốc là hết hạn.
- Bảng ưu tiên truyền vào khi dựng arbiter. Fixture dùng thứ tự giảm dần manual Web/Cloud, external master đã bật mode, Modbus/IEC104 được cấp quyền, bộ local, lịch/TOU. Web/Cloud cùng mức, Modbus/IEC104 cùng mức. Lệnh cùng mức từ lease khác không giành quyền. Mỗi nguồn chỉ có một lease được cấp trong fixture. Mode và permission lọc nguồn trước khi bind lease. Bảo vệ PCC/BMS và biên thiết bị kiểm bằng gate bắt buộc ở mọi mức. Bảng quyền product cuối cùng cần DEC02 trước khi mở API ghi.
- Lệnh cao hơn thay ứng viên còn chờ. Lệnh cùng lease mới có thể thay ứng viên còn chờ nếu ID tăng. Sau khi hết hạn, mất owner, bị thay hoặc đổi binding, lệnh cũ không tự phục hồi. Trạng thái đã giao executor chờ kết quả hoặc cleanup của adapter rồi mới được giao lần kế tiếp.
- Authority generation tăng khi thay binding/revision của cùng logical device. Đổi target thu hồi lane của mọi nguồn và làm lệnh active mất hiệu lực, giữ lệnh đã giao cho adapter đến khi adapter trả đúng receipt. Watermark tiêu thụ ID hợp lệ của lease hiện tại trước khi trả lỗi policy hoặc busy, sender muốn gửi yêu cầu mới phải dùng ID mới.

## CT02.2 Executor lab

- Dùng `StorageCommandTrace` của DV05 cho EH12 để giữ accepted, dispatched, readback-verified và effect-observed. Tích hợp theo cùng binding và deadline, kiểm quyền/giới hạn ở admission và ngay khi giao ghi mô phỏng. Khi lệnh đã giao, readback/effect phải khớp đúng lệnh và lease đang hiệu lực. Xử lý cleanup khi owner mất hoặc đổi identity, tách giao lệnh khỏi readback/effect vốn có thể hoàn thành muộn. Thao tác thiết bị tiếp tục đi qua scheduler và một transport owner.
- Thay đổi additive trong thư viện và lab. Chưa gắn IPC, schema site, profile JSON vận hành hay database. Không có migration dữ liệu.

## Kiểm thử và điều kiện qua mốc

1. **CP1** native golden theo từng thứ tự ưu tiên, cạnh deadline, sai binding, disconnect/reconnect, lệnh lặp, lệnh cũ, revision mới và giới hạn. Thử cạnh từ accepted tới claimed, completion đến muộn, chặn dispatch lần hai khi adapter còn lệnh đang chạy.
2. **CP2** ARM64 QEMU cùng WAN/LAN và IPC. Dùng feedback EH12 từ fixture đã có để so accepted/dispatch/readback/effect ở granularity lệnh, bao gồm lỗi readback và mất quyền. Ghi count lệnh, trạng thái cuối, tuổi mẫu và RAM. Actual write, API production và bench là mốc riêng.

## Kết quả CT02

- **CP1 native.** Debug đạt 15/15 gồm 7 ca arbitration và 8 ca hồi quy CT01. ASan/UBSan đạt 7/7 ca arbitration. Log build/test ở `build/evidence/ct02-native/`.
- **CP2 QEMU ARM64 256 MiB, hai Ethernet.** Đạt 1/1, guest exit 0. Thử 4 intent được admission, trong đó 3 intent được claim. Lệnh Web −200 W thay lịch. ID lặp bị chặn. Dispatch mô phỏng, readback FC03 −300 W bị từ chối, readback −200 W được xác minh sau 203 µs kể từ admission, hiệu ứng từ mẫu FC04 tiếp theo sau 125,566 ms. Hai intent claim còn lại dùng để thử mất lease và phục hồi quyền; chỉ intent −200 W đi vào trace đọc lại và thấy hiệu ứng.
- Mất lease thu hồi quyền công bố evidence. Intent nguồn lịch được trả busy khi adapter cũ chưa quiesce. Runtime epoch đổi, lệnh cũ bị chặn, completion muộn trả retired, deadline hết bị từ chối. Intent mới trong epoch mới được claim. JSON result ghi `arbitration.recovered=true` sau khi tất cả các bước trên đi qua assertion.
- Cùng lượt có 88 poll EH12, đủ 8 kịch bản, và giữ gate TTL feedback 1.000 ms. CT01 vẫn có 41 đề xuất hợp lệ và 35 lần chặn thiếu dữ liệu. Độ lệch mẫu CT01 lớn nhất 118,50 ms. IPC 40/40 mỗi dịch vụ, LAN 3/3 và WAN phục hồi. RAM khả dụng tối thiểu 118.348/208.332 KiB (56,8%), swap 0. Peak PSS tiến trình TCP lab gồm simulator và arbitration là 1.487 KiB. Evidence ở `build/evidence/qemu-arm64-ct02-arbitration-256mib/`.

Source local trên `e0008b24c57d`, chưa commit/push. [Technical](../architecture/command-arbitration.md) · [Chạy lại QEMU](../../tools/qemu/README.md#ct02-arbitration-eh12) · [Kế hoạch CT03](ct03-anti-export-solar-ceiling-plan.md).
