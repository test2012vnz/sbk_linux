# CT01 Tổng hợp công suất site và evaluator

## Mục tiêu

Port phần tính toán từ Aster để Runtime có thể đánh giá công suất PCC, PV và PCS trên dữ liệu canonical. Mốc này kiểm kết quả ở chế độ shadow trong QEMU ARM64 256 MiB, hai Ethernet WAN/LAN. Gửi lệnh thiết bị, arbitration và bench thuộc các mốc CT sau.

## Kế hoạch

1. **CT01.1 site aggregation.** Đối chiếu `edge_site_data/site_aggregator.cpp` và `tests/host/site_aggregator_test.cpp` của Aster. Chọn topology một vùng với binding tường minh, role PCC/PV/PCS, PointId và polarity khai báo bởi composition. Kiểm đúng binding và quality/age từng mẫu trước khi cộng W. Giữ dấu PCC dương import và PCS dương discharge. Bảo toàn `0 W` hợp lệ, phân loại mất một phần và mất toàn bộ theo role. Chặn double-count khi cùng point được bind nhiều lần. Dùng accumulator 64-bit và kiểm miền trước làm tròn để so sánh golden Aster.
2. **CT01.2 evaluator shadow.** Dùng site aggregate để tính đề xuất công suất và reason bằng dữ liệu đã xác định dấu. Gate input thiếu PCC, quá tuổi, profile/capability không khớp hoặc mất owner trước khi chạy công thức. Đối chiếu case PCC import/export, PV ghi nhận và BESS đổi dấu từ golden Aster. Các nhánh khác do Linux dùng TTL monotonic cần evidence và giải thích rõ. Chỉ xuất proposal vào test/diagnostic của shadow.
3. **CT01.3 checkpoint.** Unit test và golden trên native, sau đó nối snapshot của meter/inverter/PCS từ DV05 vào fixture QEMU. Đo latency tổng hợp, cửa sổ sample và RAM cùng network/IPC theo ngân sách hiện có. Lưu ánh xạ role và source trong config fixture. Giữ schema vận hành/IPC hiện hành đến lúc có contract projection hoặc arbitration tương ứng.

Phạm vi dự kiến `libs/control`, domain adapter canonical, native golden, QEMU fixture và technical docs. [Kế hoạch tổng](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) · [DV06](dv06-fleet-capacity-plan.md).

CT01.1–2 thêm thư viện C++ và target GTest trong CMake. Mỗi phép tính nhận tối đa 300 nguồn, một điểm điện cho mỗi device ID của cùng Runtime epoch. Composition cung cấp binding kỳ vọng, chiều dấu, clock và cửa sổ mẫu. Kết quả giữ subtotal và số mẫu hợp lệ từng role. Tải ước lượng chỉ có khi đủ PCC và các nguồn đã khai báo, cùng trong cửa sổ cho phép. So với Aster, Linux giữ kết quả 64 bit và trả thiếu dữ liệu khi một nguồn bắt buộc mất mẫu hoặc quá TTL.

Phần shadow trước mắt đối chiếu PCC với mục tiêu import có bù lệch và biên an toàn. Khi cần giảm, lấy công suất PV + PCS đo được cộng sai số PCC rồi chặn trong trần công suất. Khi dư import, giữ công suất trong trần. Khâu nới có ramp, allocator theo thiết bị và xử lý lệnh đang chờ effect thuộc milestone sau. Shadow nhận trạng thái owner và xác minh binding/capability từ composition, dừng đề xuất nếu một gate thất bại. Phần này thêm API C++ thuần, không có migration schema, dữ liệu persistent hoặc IPC. CP1 chạy golden cho dấu, phép làm tròn, mất mẫu, binding, cửa sổ mẫu và ràng buộc đề xuất.

## Checkpoint CT01

- **CP1 native Debug và ASan/UBSan.** Mỗi cấu hình đạt 8/8 nhóm `SitePower` và `ExportShadow`. Golden tham chiếu Aster `e7dd23d1fc6d`, các hàm `test_solar_power_excludes_charging_pcs` và `test_export_sign_and_asymmetric_ramp`. Evidence trong `build/evidence/ct01-native/`.
- **CP2 QEMU ARM64.** Kernel `6.8.0-151-generic`, 256 MiB, hai Ethernet WAN/LAN. Guest exit 0, 1/1 bài tích hợp. Do simulator trả dữ liệu qua Modbus, mẫu dùng chính stamp, thời gian và quality của PM5300/SG33CX RTU và EH12 TCP. PCC −2.500 W, PV 28.000 W, PCS lần lượt −200, 0 và +1.700 W cho đề xuất 25.300, 25.500 và 27.200 W. Thử hết tuổi PCC giả lập bằng monotonic clock và mất owner đều chặn proposal. IPC 40/40 mỗi service, LAN 3/3 và WAN phục hồi. Evidence `build/evidence/qemu-arm64-ct01-shadow-256mib/` chứa serial log, manifest SHA-256 và `result.txt`.

| Pha | Curtail | Thiếu mẫu production | Độ lệch mẫu tối đa | Tuổi mẫu cũ nhất | Lời gọi C++ tối đa |
| --- | ---: | ---: | ---: | ---: | ---: |
| Ổn định | 24 | 22 | 123,12 ms | 129,47 ms | 12,416 µs |
| Mất WAN | 9 | 6 | 114,92 ms | 127,54 ms | 1,008 µs |
| Phục hồi | 8 | 7 | 112,77 ms | 128,62 ms | 1,008 µs |

Trần fixture là 1.000 ms cho tuổi mẫu và 500 ms cho độ lệch. RAM khả dụng thấp nhất 111.696/208.332 KiB, khoảng 53,6%, swap 0. Peak PSS riêng tiến trình shadow là 775 KiB. Phép đo này chạy cùng IPC và ba profile Modbus, còn tải 60/100/200/300 nằm trong checkpoint DV06 riêng. Board thật và executor còn checkpoint riêng. Source local trên HEAD `e0008b24c57d`; manifest ghi đầu vào CT01, chưa commit/push.

[Hợp đồng kỹ thuật](../architecture/site-power-shadow.md) · [Lệnh chạy lại QEMU](../../tools/qemu/README.md#ct01-site-power-shadow) · [Mốc CT02](ct02-command-arbitration-plan.md).
