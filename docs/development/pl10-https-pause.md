# PL10 HTTPS — tạm dừng ngày 08/12/2026

> Mốc lịch sử. Người dùng đã cho tiếp tục ngày 10/12/2026, hoàn tất phần mềm và
> chỉ báo cáo trong chat PL10. Trạng thái mới ở [biên bản native](pl10-software-native.md)
> và [tài liệu HTTPS](pl10-manager-https.md); không dùng danh sách tồn tại bên
> dưới làm trạng thái sau khi tiếp tục.

Người dùng yêu cầu tạm dừng task. Source đang triển khai được giữ nguyên, chưa commit hoặc chạy CI cho đợt HTTPS. Không đóng PL10.

## Phần đã triển khai và kiểm chứng

- CMake root có option `SBK_EDGE_ENABLE_MANAGER_WEB` mặc định OFF và entry `apps/manager/web` sau `libs/ipc`. Dependency lock bổ sung Drogon 1.9.14, Trantor theo submodule commit và JsonCpp 1.9.6, archive đã kiểm SHA-256.
- Có executable `sbk-edge-manager-web`, listener HTTPS loopback, TLS tối thiểu 1.2, kiểm key/certificate trước bind, endpoint capabilities và đăng nhập/đăng xuất bằng phiên trong bộ nhớ. Tài khoản dùng PBKDF2-HMAC-SHA256 600.000 vòng, role đọc được kiểm ở backend, cookie Secure/HttpOnly/SameSite Strict, TTL/idle và quota hữu hạn.
- Có form đăng nhập cho nguồn Runtime trực tuyến và công cụ `tools/provision-web-users.py`. Contract API/schema và tài liệu vận hành đầy đủ của đợt này còn chưa chốt.
- Native Debug build đã đạt trên Ubuntu VMware/Noble. `pl10-web-session-unit` đạt 3/3 ca trong lượt đầu. `pl10-https-auth-process` đạt 1/1 CTest, 42,43 giây ở r6, gồm ba profile standard, profile low-memory, role/cookie/rate/logout, expiry, từ chối CA/hostname sai, TLS 1.1, plaintext, quyền key không an toàn và key/certificate không khớp.
- Firefox 130 với CA được import trong profile riêng, `acceptInsecureCerts=false`, đã đạt bốn nhóm về role bị từ chối, form login/HttpOnly/live detail, logout và mất IPC. Lượt browser cuối trả mã 0. Fixture đã chỉnh kỳ vọng khi đăng nhập lại ở màn hình chi tiết cổng.

Các kết quả trên là test nhóm HTTPS, chưa phải full CP2/CP3 hoặc nghiệm thu target/production.

## Trạng thái phục hồi

Build/source riêng ở `/var/tmp/sbk-pl10-https-20261207-r1` trên `fancy@192.168.17.129`. Log native ở `evidence/https-ctest-r1.log` đến `https-ctest-r6.log`, build/configure log và `evidence/https-browser.log` cùng cây này. Profile/fixture Firefox riêng ở `/home/fancy/work/sbk-pl10-https-browser-20261208-r1`. Hai thư mục chưa dọn và log cuối chưa được chép hết về Windows tại thời điểm tạm dừng.

Windows giữ source chính và recipe browser trong `build/evidence/pl10-https-native-vmware-20261207`. Archive source ban đầu trong evidence chưa phản ánh các bản sửa sau đó. Khi tiếp tục cần đối chiếu source hash trước khi dùng lại kết quả.

Build/test gần nhất đã kết thúc, không có lượt build/test mới được khởi động khi nhận yêu cầu dừng. Khi phục hồi, kiểm process còn dùng trước mọi thao tác cleanup. Giữ build/cache riêng còn hữu ích cho incremental và lưu bằng chứng trước khi xóa fixture, nhất là certificate/key/tài khoản lab sinh tạm.

## Việc cần làm tiếp

1. Khóa đường static-file fallback mặc định của Drogon. Hiện service chỉ đăng ký trang Web đã preload nhưng chưa vô hiệu fallback đọc file từ working directory. Cần giới hạn file types/default handler và regression đặt credential/config trong working directory rồi xác nhận HTTP không xuất chúng. Chưa bàn giao daemon để vận hành.
2. Review cleanup khi constructor executor tạo thread dở, cùng error/deadline và private input parsing. Các điểm review này chưa được triển khai sau yêu cầu dừng.
3. Hoàn thiện OpenAPI, auth/config schema, hướng dẫn provisioning/TLS và ghi rõ account thay đổi cần restart để vô hiệu phiên. Kiểm bổ sung theo thay đổi rồi lưu log/source/dependency/binary hash.
4. Chép bằng chứng cuối về Windows, cập nhật checkpoint bàn giao admin, dọn scratch/transfer/private fixtures theo đường dẫn đã xác minh. SESSION chung và các file Manager config/OTA/OP02 được admin điều phối.

Đợt này không sửa `apps/manager/CMakeLists.txt`, `tests/CMakeLists.txt`, `config_owner.hpp/cpp` hoặc `config_ipc_lab.cpp`. Hai file chung đã sửa cho PL10 là CMakeLists root và dependencies.lock.json. Không có thay đổi VM/QEMU/board trong scope HTTPS.
