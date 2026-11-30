# DV06 Ngân sách thu thập theo số thiết bị

## Mục tiêu

Đo mức **60, 100, 200 và 300 thiết bị cấu hình** trên đường dữ liệu QEMU đã có. Tách số thiết bị, số Unit ID, số connection, số điểm và chu kỳ poll. Theo dõi tiến triển khi một peer im lặng, thời hạn hàng đợi, dữ liệu stale và RAM. Giữ guest ARM64 256 MiB, hai Ethernet WAN/LAN và tunnel cho mốc riêng.

## Kế hoạch triển khai

1. **DV06.1 inventory mô phỏng và audit giới hạn.** Khai báo fixture theo ID thiết bị và binding `(endpoint, unit_id)`. Dùng hai bus RTU hiện có và một nhóm nhỏ TCP endpoint phục vụ nhiều Unit ID. Audit chiều rộng ID, số slot, row/point index, cap queue, deadline và copy snapshot. Mỗi thiết bị có `DeviceSnapshotSlot` của chính nó. Dùng lại profile đọc, ownership và `TransactionScheduler`, giữ một connection trên mỗi endpoint. Fixture phát golden khác theo ID để phát hiện trộn thiết bị.
2. **DV06.2 vòng tải có giới hạn.** Chạy nhiều lượt 60 → 100 → 200 → 300 với hai worker TCP và dung lượng queue khai báo. Theo dõi accepted, busy, timeout/backoff, snapshot `good`/`unavailable`, tuổi dữ liệu và watermark queue. Giữ một peer cố tình im lặng. Poll lại khi phù hợp deadline, phân biệt rõ các thiết bị được cấu hình và hoàn thành lấy mẫu. Ghi số socket và điểm thực tế để thiết kế bài bench sau.
3. **DV06.3 checkpoint.** Native kiểm các mức cấu hình, bound, thiết bị trùng và xử lý peer lỗi. ARM64 QEMU thu một evidence thống nhất cho các mức tải và chạy cùng WAN/LAN, IPC, meter, inverter và PCS trước khi cân nhắc tăng công suất. Gate RAM giữ ít nhất 25% `MemTotal`, swap 0 và không OOM. Chu kỳ, số điểm và topology được ghi theo từng lượt, kèm hash nguồn. Kết quả trên board và giới hạn northbound legacy cần gate riêng.

Phạm vi dự kiến là fixture capacity, các helper scheduler hoặc domain cần cho việc đo, runner QEMU, technical docs và `SESSION.md`. Hardware JSON tiếp tục chỉ mô tả tài nguyên vật lý. [DV05](dv05-pcs-bess-plan.md) · [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md).

## Quyết định cho fixture tải

- Khai báo bốn mức tải, ba TCP endpoint trả lời và một endpoint im lặng trong JSON lab. Mỗi mức có một Unit ID im lặng. Phân bổ các Unit ID còn lại lần lượt qua ba endpoint. ID thiết bị suy ra từ cặp endpoint/Unit ID và giữ nguyên khi tăng mức tải. Số 60–300 đếm riêng fleet TCP. PM5300, SG33CX và workload PCS của DV05 chạy song song.
- Bốn mức dùng FC04 và profile aggregate EH12 v3 với sáu điểm mỗi thiết bị. Simulator tạo công suất độc lập từ endpoint/Unit ID để phát hiện trả nhầm mẫu. `DeviceSnapshotSlot` vẫn giữ riêng theo ID. Hai worker và queue tối đa 16 mục, một connection trên mỗi endpoint. Đo watermark ngay trong scheduler. Khi nhận `busy`, fixture chờ completion và nộp lại trong vòng đo. Deadline từng poll vẫn có hiệu lực.
- Đo hai sweep ở mỗi mức, số thực sự có mẫu, số mất dữ liệu, timeout/backoff, tuổi mẫu, số connection và thời gian sweep. Giữ mức 300 tiếp tục poll trong khi WAN mất lease rồi phục hồi. Report QEMU lưu từng mức, số poll 300 bổ sung và `MemAvailable` thấp nhất cùng PSS của fixture. Bài bench timing, parity và layout northbound legacy có evidence riêng.
- Khi tăng mức tải, fixture giữ nguyên slot, binding và sequence của thiết bị đã có, rồi thêm thiết bị mới. Report ghi số slot giữ lại ở từng mức để kiểm roster tăng dần.

## Audit và checkpoint (30/11/2026)

- `DeviceSnapshotBinding` dùng ID 32-bit và sequence 64-bit. TCP Unit ID giới hạn 1–247 trên từng endpoint, registry fixture chặn ID trùng và dùng `size_t` cho chỉ số/bộ đếm. Sáu point trên mỗi device đến từ profile EH12, với `DeviceSnapshotSlot` riêng. Hai worker giữ tối đa 16 việc đang chờ, còn owner fixture giữ tối đa 18 completion đang theo dõi. Thêm mức tải giữ slot cũ và chỉ cấp slot còn thiếu. Các giới hạn của hardware profile và wire IPC giữ contract riêng.
- Native Debug, ASan/UBSan và TSan hoàn thành đủ 8 sweep mỗi bản và giữ slot theo thứ tự `0 → 60 → 100 → 200`. Scheduler test đạt **1/1** ở Debug và TSan. Hai case cấu hình endpoint trùng và level 301 bị từ chối. [Evidence native](../../build/evidence/dv06-native/).
- QEMU ARM64 CP2 cuối đạt **1/1** với hai Ethernet virtio và 256 MiB. Mỗi level chạy hai sweep cửa sổ 150 ms. Cột thời gian là hai số đo của đồng hồ guest ở chế độ TCG `icount`, trong bài lab loopback.

| Thiết bị cấu hình | Có mẫu mỗi sweep | Mất dữ liệu mỗi sweep | Point cấu hình | Thời gian sweep |
| ---: | ---: | ---: | ---: | --- |
| 60 | 59 | 1 | 360 | 60,5 / 8,1 ms |
| 100 | 99 | 1 | 600 | 61,0 / 12,9 ms |
| 200 | 199 | 1 | 1.200 | 60,5 / 26,6 ms |
| 300 | 299 | 1 | 1.800 | 60,7 / 39,1 ms |

Ở mức 300, các endpoint có 100, 100, 99 và 1 Unit ID. Ba endpoint trả lời giữ một connection mỗi endpoint. Peer im lặng timeout và backoff. Queue đạt `16/16`, yêu cầu nhận `busy` được nộp lại trong vòng đo. Fixture kiểm giá trị đúng theo Unit ID và truy vấn giả lập quá tuổi để xác minh value rỗng khi stale. Guest hoàn thành **67 sweep**, gồm **59** sweep bổ sung ở mức 300. Tổng sweep tăng **8 → 12 → 24** qua ổn định, mất lease và khôi phục WAN.

IPC đạt **40/40** mỗi dịch vụ, LAN ping **3/3**, WAN lấy lại lease, profile RTU và PCS cùng hoạt động. `MemAvailable` thấp nhất **115.676/208.332 KiB (55,5%)**, PSS đỉnh tiến trình fleet **1.701 KiB**, swap 0 và không OOM. [Evidence QEMU cuối](../../build/evidence/qemu-arm64-dv06-fleet-carryover-256mib/).

Mốc tiếp theo là [CT01 tổng hợp công suất và evaluator shadow](ct01-site-aggregation-plan.md). Nghiệm thu timing vật lý và layout southbound/northbound tại hiện trường có gate riêng.
