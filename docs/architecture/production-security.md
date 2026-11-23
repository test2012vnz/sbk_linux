# Bảo vệ phần mềm và deploy production

Ngày lập: 23/11/2026. Trạng thái: đặc tả/đề xuất, chưa có implementation hoặc chứng nhận bảo mật trên board.

## 1 Mục tiêu và giới hạn

Bảo vệ mã nguồn nghiệp vụ, firmware, thuật toán và credential; ngăn truy cập không có quyền và firmware bị thay thế, đồng thời giữ điều khiển local, recovery và OTA có thể kiểm chứng.

Board sản phẩm dự kiến chỉ chứa binary C++/shared library và artifact Web cần chạy, cùng cấu hình/dữ liệu được phân quyền. Source C++/TypeScript, Git history, toolchain và debug symbols được giữ trong môi trường phát triển/CI có kiểm soát. Việc không cài source ứng dụng không thay thế việc tuân thủ license dependency và hồ sơ phân phối nguồn/notices tương ứng.

Binary không phải mã nguồn nguyên bản, nhưng vẫn có thể bị disassemble/decompile để phân tích logic. Công cụ reverse engineering như [Ghidra](https://github.com/NationalSecurityAgency/ghidra) hỗ trợ các công việc này. Không cam kết giấu tuyệt đối thuật toán khi bên khác có toàn quyền root/kernel hoặc quyền kiểm soát vật lý đủ mạnh.

Cần phân biệt:

- **Bí mật:** ngăn đọc dữ liệu/firmware/khóa ngoài quyền cho phép.
- **Toàn vẹn và xác thực:** chỉ chấp nhận phần mềm do bên được tin cậy phát hành.
- **Chống sao chép sang board khác:** gắn identity/quyền sử dụng với phần cứng và policy; không đồng nghĩa ngăn phân tích binary.
- **Khả dụng:** local control, boot recovery và OTA rollback vẫn hoạt động theo policy khi WAN/Cloud mất.

## 2 Ai có thể đọc được gì

| Tình huống | Khả năng lộ | Biện pháp và giới hạn |
| --- | --- | --- |
| Người dùng Web bình thường | JavaScript/CSS tải về và dữ liệu API được phép | Không đặt secret/thuật toán cần giữ kín ở frontend; quyền API kiểm ở backend |
| Tài khoản shell hoặc service bị chiếm | File và memory theo quyền thực tế của tài khoản/process | Tách UID, filesystem/device/socket permission và sandbox; UID chạy code vẫn là boundary nhạy cảm |
| Root/kernel với toàn quyền trên Linux thông thường | Có thể copy binary, đọc filesystem đã mở khóa và phân tích process | Mã hóa ổ đĩa/strip không tạo bảo đảm bí mật trước đối tượng này; cần giảm khả năng lấy root và cân nhắc TEE cho phần thực sự nhạy cảm |
| Tháo eMMC/SD hoặc đọc storage offline | Firmware/config dạng plaintext nếu không mã hóa | Storage encryption cùng key management được ràng buộc phần cứng; Secure Boot riêng lẻ không che nội dung storage |
| Lấy file OTA/image phát hành | Có thể trích binary nếu artifact không được mã hóa | Phân quyền artifact store và bundle encryption khi cần; chữ ký không tự làm nội dung bí mật |
| Có quyền repo/CI/debug artifact | Có thể lấy source hoặc symbol theo quyền được cấp | Private repository, MFA, quyền tối thiểu và audit; không cấp quyền chỉ dựa vào việc là người vận hành board |

Web build phải loại source map khỏi artifact public nếu cần hạn chế lộ cấu trúc source, nhưng JS bundle vẫn phải được xem là người dùng có thể đọc. Các quyết định điều khiển/ủy quyền quan trọng ở backend.

## 3 Chính sách build và deploy

Tách image development/lab và production bằng profile/recipe có manifest; không dựa vào thao tác xóa thủ công sau khi chép source lên board.

Luồng dự kiến:

1. Source được review và build trong môi trường kiểm soát; khóa dependency/toolchain và ghi source revision.
2. Tạo release binary đã optimize; tách debug symbols vào kho riêng theo build ID. Strip phần debug/symbol không cần thiết, không phá symbol/runtime linking cần dùng.
3. Stage rootfs bằng install manifest/allowlist: binary, runtime library, Web dist, service/config/trust template cần thiết. Source tree và build cache không đi vào image.
4. Kiểm artifact: không có source của ứng dụng ngoài phần phân phối theo license được quản lý, Git metadata, source map public, token/key release hoặc dump debug không được phép. Kiểm cả filesystem trong image và nội dung bundle.
5. Tạo image/manifest, ký release, phân phối có quyền; updater xác minh trước khi install inactive slot.
6. Boot trial, health và confirm theo OTA policy. Ghi evidence deployment; dùng cùng source và scenario đã qua host/QEMU, bổ sung HIL theo target.

[GNU strip](https://sourceware.org/binutils/docs/binutils/strip.html) loại bỏ debug/symbol theo tùy chọn; không mã hóa hoặc biến binary thành không thể phân tích. Build hardening như stack protector, PIE/ASLR, RELRO và FORTIFY được chọn theo toolchain/target và kiểm tương thích; không coi chúng là biện pháp giấu source.

Các đường dẫn runtime như `/usr/bin/sbk-edge-*`, Web assets và dữ liệu có quota được chốt trong packaging/install manifest khi triển khai. Source/build path không trở thành đường dẫn cần có trên gateway.

## 4 Quyền vận hành và bảo trì

Production mặc định không mở shell/SSH cho tài khoản Web hoặc người vận hành thông thường. Khi cần hỗ trợ, dùng tài khoản/key riêng với quyền cần thiết, cửa sổ bảo trì và audit; chốt đường recovery có kiểm soát trước khi khóa đường debug.

Mỗi service dùng UID và quyền tối thiểu. Runtime chỉ có quyền tài nguyên field cần thiết; Manager/Connector không có quyền ghi slot; net-agent/update-agent có API hẹp để thao tác đặc quyền. Không nhận arbitrary command/path từ API/IPC.

Dùng systemd sandbox/capability policy phù hợp trên image có systemd, ví dụ `NoNewPrivileges`, `ProtectSystem`, filesystem allowlist và device access theo từng dịch vụ; target init khác cần cơ chế tương đương được kiểm chứng. Không bật restriction mù làm mất polling, OTA hoặc recovery. Xem [systemd execution security](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html).

Giới hạn debug/core dump/ptrace theo kernel và nhu cầu support; diagnostic export redaction trước khi cho tải. Tắt các cổng/dev credential không dùng; phân tách WAN/LAN và management plane, chỉ mở Modbus/IEC104 theo LAN/VPN/ACL đã chốt.

Container, Docker image hoặc quyền file đơn lẻ không được coi là cơ chế giữ bí mật trước người có toàn quyền host/root.

## 5 Secure Boot và rootfs integrity

Mục tiêu production là chuỗi tin cậy từ Boot ROM/hardware trust anchor qua bootloader, kernel/DTB/initramfs và rootfs. [U-Boot Verified Boot](https://docs.u-boot.org/en/latest/usage/fit/verified-boot.html) mô tả xác minh phần mềm lúc boot; [Linux dm-verity](https://docs.kernel.org/admin-guide/device-mapper/verity.html) cung cấp kiểm tra toàn vẹn block device read-only.

Root hash/key/boot arguments liên quan phải được ràng buộc vào chuỗi tin cậy. Rootfs read-only hoặc bật dm-verity với root hash có thể thay tùy ý không đủ chống sửa firmware. Chuỗi cũng phải kiểm soát console bootloader, boot từ USB/SD/network, alternate boot/recovery và đường debug theo capability SoC/board.

Secure Boot và dm-verity phục vụ xác thực/toàn vẹn; không tự mã hóa binary hoặc ngăn đọc nội dung rootfs. Signed OTA không thay thế verified boot cho phần mềm đã cài.

Chống downgrade bản có lỗ hổng cần security-version policy và nơi lưu trạng thái tin cậy phù hợp board. Nâng minimum security version phải phối hợp boot confirm, slot/recovery được chấp nhận và migration; không vô tình vô hiệu hóa đường rollback cần thiết. Provision/fuse/khóa debug là thao tác riêng, phải có kế hoạch đã duyệt và HIL trước.

## 6 Mã hóa storage và bảo vệ khóa

Nếu yêu cầu chống tháo đọc bộ nhớ hoặc copy firmware offline, cần mã hóa vùng chứa app/rootfs và dữ liệu nhạy cảm theo threat model, không chỉ mã hóa data partition. Linux [dm-crypt](https://docs.kernel.org/admin-guide/device-mapper/dm-crypt.html) mã hóa block device; layout/integrity/key release phải được thiết kế và đo trên target.

Dùng key riêng từng thiết bị, bảo vệ qua TPM/TEE/secure hardware có API và driver được xác minh. Linux [Trusted and Encrypted Keys](https://www.kernel.org/doc/html/latest/security/keys/trusted-encrypted.html) mô tả trust source và key trong kernel; sự có mặt của CPU TrustZone hoặc TPM không tự chứng minh cả hệ thống đã an toàn.

Không lưu khóa mở volume dưới dạng plaintext trên chính storage đang muốn bảo vệ, không dùng serial/MAC/public ID làm secret và không dùng một khóa toàn fleet làm mặc định. Chính sách mở khóa phải hỗ trợ khởi động offline của gateway, ràng buộc trạng thái boot tin cậy và có quy trình recovery/rotation được kiểm chứng.

Khi volume đã mở để chương trình chạy, root/kernel toàn quyền vẫn có thể truy cập plaintext trong mô hình Linux thông thường. TPM/secure element bảo vệ key không tự đưa toàn bộ thuật toán C++ vào môi trường thực thi tin cậy. Nếu phải chống cả chủ thiết bị có root, cân nhắc tách phần rất nhỏ sang TEE/secure coprocessor và đánh giá attack surface/side channel riêng; đây là scope bổ sung, không hứa bảo vệ tuyệt đối.

## 7 OTA, key và identity

RAUC có [bundle encryption](https://rauc.readthedocs.io/en/latest/advanced.html#bundle-encryption) bên cạnh chữ ký. Mã hóa bundle hạn chế người không có key đọc artifact; không tự mã hóa slot/rootfs sau khi cài. Nếu cần cả hai, thiết kế và kiểm chứng hai lớp riêng.

- Release signing private key ở môi trường release/HSM có kiểm soát; gateway chỉ cần trust material để xác minh chữ ký.
- Gateway có thể cần private key identity/VPN/TLS và key giải mã riêng của nó; bảo vệ, phân quyền và provision theo thiết bị. Không nhầm các khóa này với release signing key.
- Recovery path, key revocation/rotation và mất/corrupt key phải có policy. Không bỏ verify hoặc mở mặc định root shell khi gặp lỗi.
- License/feature binding chỉ bổ sung chống chạy bản sao khi gắn với key phần cứng và policy hợp lệ; kiểm serial/MAC bằng code thuần có thể bị clone/patch. Kiểm license không được gây mất local safety control khi Cloud/VPN vắng mặt.

## 8 Yêu cầu với board và ranh giới QEMU

| Khả năng cần kiểm | Lý do |
| --- | --- |
| Boot ROM Secure Boot, cách provision key/hash và bảo vệ bootloader | Hardware trust anchor, không cho chạy boot chain tự thay |
| Kiểm soát boot arguments, recovery, external boot và debug/JTAG/UART | Không có đường bỏ qua verification hoặc lấy shell không được phép |
| TPM/TEE/secure key store, RNG và driver/API | Giữ key riêng từng thiết bị và hỗ trợ key release/identity phù hợp |
| Crypto/storage throughput, RAM và watchdog | Mã hóa/verify không phá deadline và boot/OTA health budget |
| A/B layout, verified rootfs và đường recovery tương thích | Update/rollback vẫn an toàn với policy key/security version |

Đây là tiêu chí chọn và nghiệm thu board; chưa xác nhận TL536 hay board khác đã đáp ứng. Hardware config mô tả tài nguyên không thể tự tạo Secure Boot hoặc key store còn thiếu.

Có thể phát triển policy/package/permission và mô phỏng chuỗi boot/key/OTA trong QEMU. HIL phải xác minh Boot ROM/fuse/debug lock, physical storage extraction, key isolation và recovery thật. Core software vẫn bắt đầu trước SDK/BSP; phần bảo vệ phần cứng cần BSP/boot chain tích hợp trước khi phát hành production tương ứng.

## 9 Gate kiểm thử đề xuất

| ID | Kiểm thử | Điều kiện đạt |
| --- | --- | --- |
| SEC01 | Kiểm rootfs/Web/OTA artifact theo install allowlist | Không có source/debug/secret ngoài phạm vi phân phối có kiểm soát; debug symbols và source map không public |
| SEC02 | Tài khoản Web/shell và UID service truy cập file/device/socket | Chỉ thực hiện thao tác được cấp; request arbitrary path/command bị chặn; không có đường tăng quyền chưa giải thích |
| SEC03 | Thay boot image/kernel/rootfs, alternate boot/recovery | Bị từ chối hoặc đi vào recovery được xác thực; kiểm trên target có chuỗi tin cậy thật |
| SEC04 | Đọc storage offline và clone sang board khác | Phần nằm trong mục tiêu confidentiality không có plaintext; key/identity binding được kiểm, không suy từ chữ ký firmware |
| SEC05 | OTA sai signer/compatible, artifact bị sửa và downgrade | Từ chối đúng policy; install/boot/confirm/rollback vẫn có đường hợp lệ |
| SEC06 | Rotate/revoke key, mất key/identity và recovery | Kết quả xác định, audit/redaction đúng và không fallback mất bảo mật |
| SEC07 | Mất WAN/Cloud, reboot/power-cut, storage đầy dưới encryption/verify | Local control, watchdog và recovery đáp ứng policy/latency đã chốt |
| SEC08 | Đánh giá quyền root và residual risk | Báo rõ dữ liệu/binary còn đọc được khi runtime bị chiếm; không công bố claim giấu code tuyệt đối |

Các gate chưa được chạy. Effort hardening/secure boot/storage encryption/TEE được tách khi chọn threat model và board; chưa cộng vào 329 SP cơ sở hay coi đã có trong G0.1.

## 10 Trạng thái repository và bước tiếp theo

Ngày 23/11/2026, thuộc tính visibility của `test2012vnz/sbk_linux` được kiểm qua GitHub API có xác thực: `private`. Đây là trạng thái tại thời điểm kiểm tra, không bảo đảm về thay đổi quyền sau này. Source/CI/debug artifact tiếp tục cần phân quyền và audit phù hợp; xem [GitHub repository visibility](https://docs.github.com/en/repositories/managing-your-repositorys-settings-and-features/managing-repository-settings/setting-repository-visibility).

Thiết kế production nên tách người vận hành qua Web, người bảo trì có quyền giới hạn và người nắm full root/factory/debug authority. Nếu giao full root cho khách hàng, phải ghi nhận rõ giới hạn bảo vệ binary/logic của kiến trúc Linux thường.

Bước thiết kế tiếp theo là chốt đối tượng cần chống: truy cập mạng, người vận hành hợp lệ, đọc storage offline hay chủ thiết bị có root. Những yêu cầu hardware trust/key/recovery cần đưa vào tiêu chí chọn board ngay; chưa cần chặn domain/config/native development. Mọi thay đổi code/build/image/runtime config hoặc provision khóa vẫn theo quy tắc duyệt kế hoạch của repository.
