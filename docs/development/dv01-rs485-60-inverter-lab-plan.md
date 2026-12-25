# DV01 · 60 inverter trên một bus RS485 mô phỏng

Ngày 10/12/2026. Người dùng duyệt phạm vi fixture và test. CP1 native đã đạt trên Ubuntu VMware.

## Mục tiêu

Chứng minh adapter RTU hiện có đọc tuần tự và đúng dữ liệu của 60 Unit ID khác nhau trên một bus PTY. Đo thời gian quét, tuổi mẫu và chi phí bộ nhớ trên Ubuntu VMware để có đầu vào thực tế cho nhịp lưu History. Bài đo thuộc DV01 trên host. Tiến độ và bằng chứng của OP01, DV06 và các ca hiện có giữ ranh giới riêng.

## Kết quả khảo sát mã

- [Polling schema v1](../../schemas/polling-v1.schema.json), [validator Manager](../../libs/config/src/polling_config.cpp) và [DevicePolling](../../apps/runtime/device_polling.cpp) đều giới hạn 32 thiết bị. Runtime còn dùng hai mảng theo trần 32 khi dựng projection. [Mô hình EVN](../../libs/protocols/northbound/include/sbk_edge/northbound/evn_telemetry.hpp) cho tối đa 300 nguồn ở lớp tính projection.
- Hai hardware profile LAB 1 và 2 RS485 khai báo `max_configured_devices = 300`. Mẫu logical JSON của 60 SG33CX có 11.141 byte khi serialize gọn, dưới trần 16 KiB. Đây là kiểm dung lượng tài liệu mẫu. Schema v1 vẫn từ chối mẫu theo số thiết bị.
- Chế độ gốc của [fixture RTU](../../tests/qemu/dv01-rtu-lab.cpp) dùng một Unit ID cố định trên mỗi PTY. Ca 60 định tuyến phản hồi bằng Unit ID đến register golden riêng của thiết bị, với đúng một master và một bus.
- Adapter RTU giữ timeout hoặc lỗi wire trong trạng thái quarantine đến khi mở lại owner. Exception đã nhận đủ frame vẫn cho phép gửi giao dịch kế tiếp. [Contract DV01](dv01-rs485-transport-plan.md).
- [DV06](dv06-fleet-capacity-plan.md) đo tải fleet chủ yếu qua TCP. Dùng lại phương pháp đo và kiểm đúng binding.

## Phạm vi đã duyệt CP1 native

| Thành phần | Thay đổi dự kiến |
| --- | --- |
| `tests/qemu/dv01-rtu-lab.cpp`, `tests/fixtures/profiles/sg33cx_golden.hpp` nếu cần golden bổ sung | Thêm một chế độ LAB opt-in cho một PTY với 60 Unit ID, mỗi ID có dữ liệu FC04 phân biệt được. Tái dùng SG33CX, golden và adapter `PtyRtuPool`. |
| `docs/development/dv01-rs485-60-inverter-lab-plan.md`, `SESSION.md` | Ghi phương pháp, provenance, số đo, tình trạng checkpoint và lệnh chạy đã dùng. |

Chạy target `sbk-edge-dv01-rtu-lab` hiện có trong build native bật RTU LAB. Chế độ mới nằm trong binary fixture. Cấu hình polling v1, Manager/Runtime, đường IPC, package, NOR, OTA và schema History giữ nguyên trong checkpoint này. Bài kiểm đọc trực tiếp qua adapter hiện có. Xác nhận 60 thiết bị qua đường Manager → Runtime là mốc tích hợp kế tiếp có kế hoạch riêng.

## Quy trình và điều kiện đạt

1. **Đối chứng.** Dùng lại `check` của binary DV01 với profile LAB phù hợp. Xác minh khóa bus, deadline, cleanup và tách lỗi giữa hai bus từ fixture hiện có.
2. **Một bus, nhiều thiết bị.** Chạy các mức 1, 32, 33 và 60 Unit ID riêng trên cùng một PTY. Mỗi mức có lượt làm nóng và ít nhất năm vòng đo hoàn tất. Đối chiếu identity, công suất và chỉ số điện năng theo từng Unit ID, gồm thiết bị đầu và cuối vòng. Tái dùng snapshot đã có để đo quality/age khi phù hợp với oracle. Không thay số đo hợp lệ 0 bằng trạng thái lỗi, và mẫu lỗi không được báo `GOOD`.
3. **Lỗi và mở lại.** Trong ca exception hợp lệ, thiết bị kế tiếp vẫn đọc đúng. Trong ca im lặng, ghi nhận timeout và quarantine của adapter. Kiểm phản hồi muộn không thành dữ liệu của ID khác và không thành công khi owner cũ còn quarantine. Đóng owner, xác nhận giải phóng khóa rồi mở lại phiên PTY mới và đọc lại đủ danh sách. Bài này xác nhận hành vi recovery theo contract hiện có.
4. **Đo thực tế trong LAB.** Báo thời gian một vòng, thời gian giữa hai lượt quan sát cùng ID, số giao dịch/thành công/lỗi, P50/P95/max với số mẫu, và bộ nhớ tiến trình. Tách kết quả đối chứng, trường hợp healthy và trường hợp lỗi. Có watchdog ngoài test, stop token và deadline đọc hữu hạn. Tách số đo PTY khỏi timing RS485 vật lý. Con số 5 giây mỗi inverter là giả định dùng cho thiết kế dữ liệu, cần đối chiếu trên thiết bị thật.
5. **Bàn giao.** Lưu kết quả và log ngắn, hash binary/cấu hình/profile, phiên bản toolchain/libmodbus, số lượt và lệnh chạy. Sau khi fixture và worker dừng, kiểm bằng chứng rồi dọn scratch, file chuyển và output bỏ dở trên Windows/Ubuntu. Giữ build cache còn dùng.

## Sau CP1

Mốc kế tiếp là [CP2 Manager → Runtime](dv01-rs485-60-cp2-plan.md). Kế hoạch xác định cách kiểm giới hạn hardware/frame, bảo toàn cấu hình v1, rollback last-good và quay về cặp binary cũ. Các ca 33/60 được kiểm native trước, rồi QEMU trên Ubuntu VMware.

## Kết quả CP1 native trên Ubuntu VMware

Thêm chế độ `check-fleet` vào binary fixture. Một PTY đóng vai một bus RTU,
với phản hồi FC04 xác định theo từng Unit ID. Dùng profile SG33CX hiện có,
xác minh identity, công suất và hai chỉ số điện năng theo từng ID, gồm
công suất 0 hợp lệ và mẫu hết hạn chuyển stale. Cách gọi sau khi build
target native có RTU LAB và đặt đường thư viện libmodbus đã khóa:

```sh
build/linux-debug/libs/protocols/modbus/sbk-edge-dv01-rtu-lab check-fleet \
  configs/lab/lab-1rs485-1eth.hardware.json \
  configs/device-profiles/sungrow-sg33cx-v1.json
```

| Thiết bị | Vòng đo sau làm nóng | Đọc FC04 đạt, gồm làm nóng | Trung vị thời gian vòng | P95 khoảng giữa hai mẫu cùng ID |
| --- | ---: | ---: | ---: | ---: |
| 1 | 5 | 12 | 0,108 ms | 0,150 ms |
| 32 | 5 | 384 | 3,543 ms | 5,571 ms |
| 33 | 5 | 396 | 3,504 ms | 3,900 ms |
| 60 | 5 | 720 | 6,281 ms | 6,913 ms |
| 60 sau mở PTY mới | 5 | 720 | 7,143 ms | 16,087 ms |

Các lượt quét có tổng 2.232 lần đọc FC04 thành công. Hai ca đối chứng
`check` một và hai bus đều đạt. Trong ca exception, Unit 31 tiếp tục đọc
đúng dữ liệu sau khi Unit 30 trả exception. Trong ca im lặng, Unit 30
timeout sau 700 ms. Peer gửi phản hồi muộn sau khi master đã trả timeout.
Kiểm Unit 31 bị chặn ngay trên owner cũ đã quarantine và không phát thêm
request. Owner giải phóng khóa PTY, phiên mới đọc đủ 60 ID với dữ liệu đối
chứng khác. Peak RSS lớn nhất trong ba tiến trình kiểm native là 12.032 KiB.
Số đo thời gian thuộc PTY mô phỏng. Timing bus RS485 thật và tích hợp
Manager → Runtime thuộc các mốc sau.

Native build chạy trên Ubuntu 22.04.5 x86_64 qua Noble rootfs, GCC 13.3
và Ninja 1.11.1. Ninja dry-run chọn đúng một object và một lần link.
Đã chạy hai recipe trong thư mục riêng, reuse cache/thư viện chỉ đọc.
21 tệp source/profile và cấu hình đầu vào đã đối chiếu với workspace,
chuẩn hóa LF khi cần. Lock trên VM khớp Git HEAD. Các entry Drogon, JsonCpp
và Trantor thêm ở workspace Windows thuộc phụ thuộc Web ngoài compile/link
recipe của target này. Bằng chứng giữ recipe, binary hash, input hash và
log theo Unit ID.

Đã kiểm SHA-256 archive trên cả VM và Windows, xác minh toàn bộ 16 thành
viên rồi dọn 23 file tạm của lượt tại VM, tổng 25.404.996 byte. Không có
handle đang dùng thư mục đó và đã kiểm đường dẫn tạm biến mất. Cache gốc
giữ chỉ đọc trong lượt. [Tóm tắt kết quả](../../build/evidence/dv01-rs485-60-native-20261210/summary.json) · [Archive bằng chứng](../../build/evidence/dv01-rs485-60-native-20261210/dv01-rs485-60-native-evidence.tar.gz) · [Biên nhận dọn dẹp](../../build/evidence/dv01-rs485-60-native-20261210/cleanup.json).
