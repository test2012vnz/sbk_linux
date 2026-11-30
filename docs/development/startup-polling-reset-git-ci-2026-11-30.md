# Checkpoint Git/CI startup mạng và reset polling

Ngày 30/11/2026. Người dùng yêu cầu commit/push phần startup theo mạng và factory reset polling, kiểm CI và tự sửa nếu chưa pass; kế thừa quyền tự triển khai đã giao cho phạm vi này.

## Phạm vi và cách triển khai

Remote `main` hiện ở `e0008b24c57d` (VP02), chưa có các dependency đã được phát triển/test local: device/profile/control, northbound/Connector/archive, polling owner/IPC/Runtime, cấu hình low-memory và hạ tầng QEMU. Commit cần chứa dependency closure hiện tại của source/build/test cùng technical docs/SESSION để clean checkout build được. Không chép image, binary, cache, private credential hoặc log runtime lên Git. Giữ ngoài commit các thay đổi rule AGENTS, đề xuất Web/UI và user manual không thuộc component này.

Không đổi schema/API của startup/reset để phục vụ Git. Bổ sung job GitHub Actions riêng bật RTU/TCP/IEC104/archive, chuẩn bị libmodbus đúng version/hash trong dependency lock rồi chạy owner/supervisor và process startup/reset. Native Debug/Release/ASan, TSan và job IPsec đã có tiếp tục giữ gate riêng; không triển khai thêm tunnel. Sửa lỗi CI thực tế trong build/dependency/test/implementation liên quan, cập nhật technical/evidence và push lại, không bỏ test chỉ để xanh.

## Kiểm tra và đầu ra

Kiểm diff, danh sách stage, không có artifact/secret, source manifest và khả năng build từ nội dung sẽ commit. Tái dùng kết quả source trước nếu không đổi: Debug 919 đạt/1 skip, boundary ASan/TSan 12/12 mỗi loại, ARM64 Release và QEMU 2 boot/19 pha. Thay CI/helper phải kiểm syntax và chạy helper/target phù hợp trên host. Sau push, kiểm đúng SHA trên remote và mọi job CI của SHA đó; nếu có lỗi lấy log, sửa có regression phù hợp và kiểm lại. Ghi commit/run URL/kết quả thực tế ở đây và SESSION; chưa có kết quả hosted trước khi job hoàn tất.

## Pre-push thực tế

Helper đã build/install source libmodbus có hash đúng vào work directory cách ly. Configure/build target gateway và label `manager_polling` đạt **13/13**, 113,07 giây trên host Debug với thư viện source mới; log ở `build/evidence/startup-reset-git-ci/`. Bash syntax, YAML và JSON lock đạt. Đã kiểm stage theo scope, không binary/image/cache/private credential; chuỗi PRIVATE KEY duy nhất được scanner nhận diện là hằng prefix trong code validator. Hai blank line EOF trong plan cũ đã được dọn để index diff check sạch. TSan bổ sung label reset bên cạnh preset concurrency, không giảm gate có sẵn.

## Commit và hosted CI

Đã push [354f35c38ad6bde76881f011b7178721fcc3dbbd](https://github.com/test2012vnz/sbk_linux/commit/354f35c38ad6bde76881f011b7178721fcc3dbbd) lên `origin/main`, kiểm remote SHA khớp. [Run 46426584590](https://github.com/test2012vnz/sbk_linux/actions/runs/46426584590) chạy đúng commit này, đã **completed/success, 6/6 job**, không failure và không cần sửa thêm code sau push.

| Job | Kết quả thực tế |
| --- | --- |
| gateway-startup-reset | 13/13, không skip; 104,97 giây chạy test |
| native linux-debug | 888 đạt, 5 skip trên 893 |
| native linux-release | 888 đạt, 5 skip trên 893 |
| native linux-asan | 888 đạt, 5 skip trên 893 |
| thread-sanitizer | concurrency 307/307 và reset worker/supervisor 9/9, không skip |
| ipsec-lab | 11/11, không skip |

Năm ca skip trong mỗi native preset mặc định là ba process netns, credential-store process opt-in và compiler contract cần optional Clang 19. Giữ rõ skip, không tính như đã nghiệm thu các chức năng đó. Gateway job bật các transport khác với preset mặc định, kiểm trực tiếp phần startup/reset; không suy ra số ca native mặc định là full matrix mọi feature. Log từng job, `github-run.json` và `github-test-summary.json` lưu local tại `build/evidence/startup-reset-git-ci/`.

Commit ghi kết quả sau run chỉ thay Markdown/SESSION và dùng `[skip ci]` theo quy tắc repository; source được CI kiểm là `354f35c`, không chạy lại full matrix cho cập nhật tài liệu. Các thay đổi AGENTS, Web/UI proposal và user manual giữ local ngoài commit. QEMU 256 MiB/hai Ethernet vẫn dùng evidence 2 boot/19 pha đã ghi ở [review](startup-polling-reset-review-2026-11-30.md); không có thay đổi runtime sau lượt đó trong checkpoint Git/CI này. Board/HIL và tunnel vẫn ngoài nghiệm thu.
