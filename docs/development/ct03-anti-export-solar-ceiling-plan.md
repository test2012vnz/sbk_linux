# CT03 Anti-export và Solar ceiling

Mục tiêu tiếp theo trong QEMU ARM64 256 MiB là kiểm thuật toán ở chế độ shadow khi tải thay đổi. Giữ hai Ethernet WAN/LAN và phần tunnel sau. Nghiệm thu điều khiển ở bench sẽ dùng profile và thiết bị thật sau khi chốt board.

## CT03.1 Anti-export theo mẫu PCC

- Mở rộng `libs/control` với trạng thái release hữu hạn gắn revision policy, binding PCC và owner hiện tại. Dùng subtotal công suất của CT01 cùng thời điểm mẫu PCC riêng. PCC còn fresh, đầy đủ và cùng cửa sổ site là điều kiện bắt buộc.
- Giữ phép cắt giảm khi sai số export âm của CT01. Mỗi lần nới cần mẫu PCC tiến về trước, import vượt deadband, không có đề xuất tăng trước đó đang chờ thấy hiệu ứng và còn headroom. Đặt trần bước và tốc độ tăng qua policy ca thử. Đếm theo mẫu PCC, độc lập số lượt gọi evaluator trong một chu kỳ poll.
- Đổi binding/revision, mất owner hoặc mất dữ liệu xóa quyền nới và yêu cầu mẫu hợp lệ mới. Không lấy snapshot lặp, lệnh chỉ accepted hoặc readback chưa đủ evidence làm hiệu ứng. Tách telemetry stale và lý do limit trong kết quả shadow.
- Lõi lưu một ticket tăng chờ đối soát. Mất quyền vẫn giữ ticket cho đến khi Runtime xác minh effect hoặc xác nhận đề xuất đã kết thúc mà chưa được áp dụng. Mẫu PCC của lần nới tiếp theo phải đến sau mốc đối soát. Với nhiều PCC, tất cả timestamp phải mới hơn mẫu gần nhất của lần trước để cấp lại ngân sách nới.

## CT03.2 Solar ceiling trên thanh cái

- Đối chiếu `advance_solar_pcc_cap` và `apply_solar_ceiling` của Aster. Bổ sung input busbar từ các point canonical của meter nhánh khai báo theo role. Tổng riêng phần các nhánh phát ngược, giữ số nguồn hợp lệ, phiên bản và cửa sổ thời gian. Tính `Q = max(0, tổng phát ngược nhánh + PCC + meter offset)`.
- Khi Q vượt ngưỡng, cap của PV chỉ giảm hoặc giữ đến khi có mẫu mới cho thấy bước trước đã có hiệu ứng. Q trong dải hysteresis giữ cap. Q dưới biên nhả và mẫu đủ mới cho phép nới cap theo bước. Khi thiếu PCC hay nhánh bắt buộc, giữ cap đã áp, đứng yên với lý do tương ứng. Chỉ tính cap lên nguồn PV, giữ riêng công suất PCS và phần reserve của nguồn PV không điều khiển được.
- Golden bắt đầu với ba ca Aster: Q 7,5 kW nằm dưới ngưỡng 10 kW; Q 29,9 kW kéo PV 30 kW về cap 10,1 kW, và Q giữ 30 kW dù tải chuyển từ Solar sang import thì cap giảm về 0. Bổ sung mẫu lặp, mẫu lỗi, mất quyền, quá tuổi, chuyển policy, lệnh pending và cap không làm đổi công suất PCS.
- Ngưỡng nới mặc định của fixture là 90% ngưỡng quá tải, theo Aster. Khi nới, Linux tăng đến trần danh định theo từng bước và giữ cap tới khi đạt trần. Mỗi lần giảm liên tiếp cần thấy mẫu PV đến sau bước giảm trước và đủ gần cap. Các mẫu PV không cần mới chỉ để kéo cap xuống mức PV đang đo trong lúc Q vẫn quá ngưỡng.

## Checkpoint

- **CP1:** thêm unit/golden tập trung trong `tests/unit/control` cho các phép tính, tuổi mẫu và chuyển trạng thái. Giữ API CT01/CT02, cấu hình persistent, profile phần cứng và IPC đến milestone nối Runtime.
- **CP2:** mở rộng fixture QEMU với chính snapshot RTU/TCP đang đọc, một nguồn meter nhánh mô phỏng được khai báo và các đợt đổi phụ tải, cùng tải IPC/WAN/LAN. Ghi latency cắt/nới, số lần mẫu lặp bị chặn, mức cap và RAM. Chỉ ghi proposal. Tài liệu kiến trúc và SESSION cập nhật trước khi bàn giao.

## Kết quả CT03

- **CP1 native** đạt **16/16** ở Debug và **16/16** ở ASan/UBSan. Mỗi nhóm gồm 8 ca anti-export/Solar ceiling và 8 ca hồi quy CT01. Evidence ở `build/evidence/ct03-native/`.
- **CP2 QEMU ARM64** kernel `6.8.0-151-generic`, 256 MiB và hai Ethernet, đạt **1/1**, guest exit 0. Runtime giữ profile hai RS485. Chỉ fixture RTU riêng dùng thêm PTY thứ ba cho công tơ nhánh PM5300. Profile site dùng PCC/PV/nhánh từ RTU và EH12 từ TCP. Ca thay tải diễn ra sau khi WAN phục hồi trong lúc client IPC còn chạy. IPC đạt 40/40 mỗi service, LAN 3/3, WAN mất lease rồi phục hồi.

| Kịch bản | Kết quả |
| --- | --- |
| Q = 7.500 W | Solar ceiling chưa kích hoạt |
| Q = 29.900 W, PV 30.000 W | Cap 10.100 W, ngân sách điều khiển PV 9.500 W sau reserve 600 W |
| Đánh giá lại cùng mẫu | Giữ cap 10.100 W |
| Q giữ 30.000 W sau khi PV theo bước trước | Cap giảm còn 0 W |
| Công tơ nhánh trả sample lỗi | Giữ cap 0 W và chặn đề xuất PV mới |
| Công tơ phục hồi dưới dải nới | Giữ cap trong đánh giá tái lập đầu tiên |
| Đối soát đề xuất tăng chưa áp dụng, rồi đọc mẫu mới | Snapshot PCC lặp bị chặn. Mẫu mới cấp bước tăng site 118 W và cap PV nới 800 W |

Thời gian lớn nhất từ cập nhật phụ tải mô phỏng đến đánh giá là **272,384 ms**, gồm chờ poll và chuyển snapshot trong guest. Thời gian lớn nhất của hai hàm C++ trong các bước đo là **2,400 µs**. RAM khả dụng thấp nhất **110.476/208.332 KiB (53,0%)**, swap 0. Peak PSS của shadow là **782 KiB**. Evidence `build/evidence/qemu-arm64-ct03-control-limits-256mib/` có `result.txt`, serial log, ELF ABI và manifest SHA-256. Fixture chỉ ghi đề xuất theo từng kênh; việc điều phối hai constraint vào một đợt ghi và thời gian phản ứng ở bench còn phạm vi riêng. Source local trên `e0008b24c57d`, chưa commit/push.

[Technical CT03](../architecture/export-limits-shadow.md) · [Lệnh chạy lại](../../tools/qemu/README.md#ct03-anti-export-và-solar-ceiling) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#7-điều-khiển-năng-lượng) · [CT02](ct02-command-arbitration-plan.md) · [Kế hoạch CT04](ct04-bess-tou-plan.md).
