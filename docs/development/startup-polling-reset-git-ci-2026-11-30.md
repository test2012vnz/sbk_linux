# Checkpoint Git/CI startup mạng và reset polling

Ngày 30/11/2026. Người dùng yêu cầu commit/push phần startup theo mạng và factory reset polling, kiểm CI và tự sửa nếu chưa pass; kế thừa quyền tự triển khai đã giao cho phạm vi này.

## Phạm vi và cách triển khai

Remote `main` hiện ở `e0008b24c57d` (VP02), chưa có các dependency đã được phát triển/test local: device/profile/control, northbound/Connector/archive, polling owner/IPC/Runtime, cấu hình low-memory và hạ tầng QEMU. Commit cần chứa dependency closure hiện tại của source/build/test cùng technical docs/SESSION để clean checkout build được. Không chép image, binary, cache, private credential hoặc log runtime lên Git. Giữ ngoài commit các thay đổi rule AGENTS, đề xuất Web/UI và user manual không thuộc component này.

Không đổi schema/API của startup/reset để phục vụ Git. Bổ sung job GitHub Actions riêng bật RTU/TCP/IEC104/archive, chuẩn bị libmodbus đúng version/hash trong dependency lock rồi chạy owner/supervisor và process startup/reset. Native Debug/Release/ASan, TSan và job IPsec đã có tiếp tục giữ gate riêng; không triển khai thêm tunnel. Sửa lỗi CI thực tế trong build/dependency/test/implementation liên quan, cập nhật technical/evidence và push lại, không bỏ test chỉ để xanh.

## Kiểm tra và đầu ra

Kiểm diff, danh sách stage, không có artifact/secret, source manifest và khả năng build từ nội dung sẽ commit. Tái dùng kết quả source trước nếu không đổi: Debug 919 đạt/1 skip, boundary ASan/TSan 12/12 mỗi loại, ARM64 Release và QEMU 2 boot/19 pha. Thay CI/helper phải kiểm syntax và chạy helper/target phù hợp trên host. Sau push, kiểm đúng SHA trên remote và mọi job CI của SHA đó; nếu có lỗi lấy log, sửa có regression phù hợp và kiểm lại. Ghi commit/run URL/kết quả thực tế ở đây và SESSION; chưa có kết quả hosted trước khi job hoàn tất.

## Pre-push thực tế

Helper đã build/install source libmodbus có hash đúng vào work directory cách ly. Configure/build target gateway và label `manager_polling` đạt **13/13**, 113,07 giây trên host Debug với thư viện source mới; log ở `build/evidence/startup-reset-git-ci/`. Bash syntax, YAML và JSON lock đạt. Đã kiểm stage theo scope, không binary/image/cache/private credential; chuỗi PRIVATE KEY duy nhất được scanner nhận diện là hằng prefix trong code validator. Hai blank line EOF trong plan cũ đã được dọn để index diff check sạch. TSan bổ sung label reset bên cạnh preset concurrency, không giảm gate có sẵn.
