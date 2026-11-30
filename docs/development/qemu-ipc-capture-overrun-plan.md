# Xử lý snapshot IPC vượt ngân sách capture

QEMU ARM64 direct virtio ở chế độ thời gian thực đã nhận hai DHCPACK nhưng một snapshot Runtime trả `clock_domain_mismatch`. Code hiện sử dụng cùng mã lỗi cho lần đọc clock thất bại và capture mất quá 5 ms. Hợp đồng IPC quy định bỏ capture quá ngân sách hoặc thử lại trong deadline. Lượt QEMU khác có Runtime phản hồi 40/40 nhưng receipt apply của net-agent vẫn trễ, nên hai biểu hiện được theo dõi riêng.

## Phạm vi và kiểm thử

- Sửa Runtime query transport để loại capture quá 5 ms và giữ sự phân biệt với lỗi clock thật. Cho request `GetSnapshot` đang được admission chờ tối đa một nhịp capture kế tiếp nếu deadline cho phép. Dùng chung cache, giữ chu kỳ tối đa 5 Hz và hạn mức pending hiện tại. Hết chỗ thử lại trả `busy`. Feed PUB báo `ViewUnavailable` bằng mã đã được schema cho phép. Clock guard thật vẫn xóa cache và đóng transport như trước.
- Phạm vi là `libs/ipc/transport/query.cpp`, regression trong `tests/unit/ipc/query_test.cpp`, technical IPC và bằng chứng QEMU. Schema, transport frame, cache kích thước, deadline, ZeroMQ/CURVE và cấu hình lưu bền giữ nguyên. Các client hiện tại đã đọc được `busy`, không cần migration.
- CP1 chạy test capture chậm được thử lại, deadline ngắn nhận `busy`, hồi quy clock fault và IPC query/status trên native. CP2 chạy direct virtio ARM64 256 MiB lại. Giữ kết quả đồng hồ ảo và kết quả thời gian thực ở hai bộ evidence riêng.

## Kết quả checkpoint

Native Release query/clock **25/25** và hai process test IPC **2/2**. Unit status/PUB **39/39** ở Debug. GCC 13 Release chặn target unit status tại cảnh báo `maybe-uninitialized` trong fixture `ScriptedFeed` liên quan `Buffer::credit`, vì vậy nhóm unit status dùng Debug và process test status tiếp tục chạy Release. Hai regression mới đạt.

Sửa tiếp fixture `ScriptedFeed` bằng cách dựng buffer PUB trong đúng lần publish. Fixture gửi bằng overload copy nên buffer có thể được hủy ngay. Phạm vi chỉ có fixture status và chạy lại target unit Release liên quan.

Sau sửa fixture, unit status/PUB Release build sạch và đạt **39/39**. Log `build/qemu-arm64/capture-overrun-status-release.log`.

Direct virtio ARM64 sau sửa đạt CP2 chức năng với đồng hồ ảo. Runtime **40/40**, Manager **40/40**, LAN ping **3/3** và WAN hai lượt lấy lease. `MemAvailable` thấp nhất **120.280 KiB**, swap 0 và không OOM. Evidence `build/evidence/qemu-arm64-direct-virtio-capture-retry/`. Lượt thời gian thực R3 có Runtime 40 capture, 41 phản hồi gồm HELLO và `clock_failed=false`. Receipt apply lại của net-agent vẫn là điểm cần chẩn đoán riêng.
