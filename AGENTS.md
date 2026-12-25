# Quy tắc phát triển sbk-edge-linux

Áp dụng cho toàn bộ repository. Các `AGENTS.md` trong thư mục con có thể bổ sung quy tắc theo phạm vi. Đọc phần liên quan trong [kế hoạch phát triển](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) và source hiện tại trước khi thay đổi.

## 1 Phạm vi công việc và duyệt kế hoạch

- Mọi chỉnh sửa liên quan đến mã nguồn phải trình kế hoạch trước và chỉ được thực hiện sau khi người dùng xác nhận rõ ràng bằng từ **"duyệt"** cho kế hoạch/phạm vi đó.
- Phạm vi bao gồm tạo mới, sửa, xóa, đổi tên, refactor hoặc format code; test, schema, script, cấu hình build/runtime, dependency và file generated liên quan. Không dùng formatter, generator hoặc công cụ khác để sửa gián tiếp trước khi được duyệt.
- Ưu tiên dùng `apply_patch` khi sửa tệp văn bản.
- Nếu lượt chỉ kiểm tra và không chỉnh sửa tệp, ghi rõ kết quả đó. Chỉ đưa diff khi người dùng yêu cầu.
- Kế hoạch phải nêu mục tiêu, phạm vi và file/component dự kiến thay đổi, cách triển khai, ảnh hưởng tương thích/migration nếu có và cách kiểm thử.
- Yêu cầu tính năng, đề nghị sửa lỗi hoặc sự im lặng không tự được coi là duyệt kế hoạch. Khảo sát chỉ đọc, phân tích và soạn tài liệu/kế hoạch được phép trước khi duyệt, miễn không sửa mã nguồn hoặc các file liên quan nêu trên.
- Sau khi đã được duyệt, thực hiện chủ động trong đúng phạm vi đó; không yêu cầu duyệt lại từng bước hoặc từng file. Nếu phát sinh ngoài phạm vi đã duyệt, trình kế hoạch bổ sung và chờ người dùng **"duyệt"** trước khi chỉnh sửa phần phát sinh.
- Chia việc thành các bước nhỏ, có đầu ra và điều kiện hoàn thành. Giữ thay đổi tập trung, bảo toàn phần không liên quan của người dùng.
- Phân biệt yêu cầu đã chốt, đề xuất và tính năng đã triển khai. Kế hoạch không phải bằng chứng tính năng hoặc kiểm thử đã hoàn tất.

## 2 Phát triển trên host và QEMU

- Bắt đầu bằng native build trên Linux host, mock/simulator và QEMU ARM64. Không chặn việc viết phần mềm vì chưa có SDK/BSP của board.
- Dùng chung codebase, schema và scenario giữa host, QEMU và board thật. Bổ sung target toolchain/sysroot khi tích hợp board.
- QEMU dùng kernel/rootfs và hardware profile dành cho board ảo. Artifact target phải đúng ABI, thư viện và instruction baseline; không mặc định cùng ARM64 là dùng chung binary/image.
- Ghi riêng kết quả host, QEMU, board và HIL. Timing điện, driver, modem/RF, nhiệt độ và độ bền storage cần kiểm chứng trên target.

## 3 Cấu hình phần cứng đa board

- Số lượng và ánh xạ RS485, Ethernet, DI/DO/AI/CAN cùng các capability lấy từ `hardware.json` có schema/version; không hard-code số cổng hoặc rẽ nhánh model board trong business logic.
- Suy ra số cổng từ danh sách; không giữ thêm trường count hoặc danh sách cổng trùng ở nhiều service. Dùng ID logic ổn định, không dùng vị trí phần tử làm identity.
- Tách hardware config, device profile, cấu hình công trình và update-platform config. WAN/LAN là vai trò bind theo port ID; mẫu hai Ethernet dùng một WAN và một LAN.
- Validate kiểu, giới hạn, ID trùng, binding, adapter và tài nguyên thực trước apply. Thiếu tài nguyên required phải chặn chức năng phụ thuộc; không tự thay topology bằng default rồi điều khiển.
- Thay topology đang chạy phải theo maintenance/restart và có recovery. Mock adapter chỉ được dùng trong profile test khai báo rõ; không fallback ngầm từ driver thật sang mock.

### 3.1 Ngân sách flash và RAM của firmware đích

- **Flash tối đa 256 MB (256.000.000 byte).** Cả file nạp hoàn chỉnh `update.img` và toàn bộ layout trên flash phải nằm trong trần này. Tính từ đầu thiết bị đến hết vùng dành cho bootloader, các slot, userdata, staging OTA, archive B8 và bảng phân vùng dự phòng nếu có.
- **RAM tối đa 256 MiB (268.435.456 byte)** theo profile RAM 256 hiện có. Ở checkpoint tích hợp, chạy firmware với trần RAM này và ghi mức `MemAvailable` thấp nhất cùng kết quả kiểm OOM khi boot, chạy tải dịch vụ và thực hiện các ca OTA/B8 thuộc phạm vi. Ngân sách là của toàn hệ thống, gồm kernel, dịch vụ, tmpfs và bộ đệm OTA.
- Khi bàn giao firmware để nạp, ghi số byte của file nạp, số byte layout và môi trường đo RAM. Ảnh vượt trần hoặc thiếu bằng chứng phải ghi rõ trạng thái. Ngoại lệ tài nguyên chỉ áp dụng cho lượt bench được người dùng duyệt cụ thể và phải ghi ngay khi bàn giao ảnh.

[Ngân sách flash](docs/boards/sbk-edge-horus/flash-256mb-budget.md) · [Checkpoint kiểm RAM](docs/development/testing-checkpoints.md).

## 4 Kiến trúc và quyền sở hữu

- Core/domain/control/protocol không phụ thuộc SDK hãng hoặc API ESP-IDF. Truy cập hệ điều hành và phần cứng qua platform adapter có contract kiểm thử được.
- Runtime sở hữu transport thiết bị và thực thi điều khiển; Manager sở hữu cấu hình persistent; Connector sở hữu northbound; net-agent sở hữu policy mạng; update-agent điều phối OTA.
- Mỗi physical RS485 bus có đúng một owner/context. Profile, Web, Cloud và scan không mở transport riêng để truy cập cùng bus.
- Consumer dùng snapshot/view immutable có revision/generation và lifetime rõ ràng. Không giữ pointer mutable vào state nội bộ của service khác.
- Queue, connection, payload và retry có giới hạn, deadline và backoff. Không thực hiện I/O chậm hoặc callback bên ngoài trong state lock.

## 5 Chất lượng code

- Backend dùng C++20 và CMake theo tập tính năng compiler được hỗ trợ; tên code dùng tiếng Anh, tài liệu và giải thích ưu tiên tiếng Việt.
- Public header đặt theo `include/sbk_edge/<module>/`, dùng `#include <sbk_edge/...>`; namespace C++ là `sbk::edge`. Không tách public include thành hai tầng `sbk/edge/`.
- Ownership tài nguyên rõ ràng, ưu tiên RAII; kiểm tra lỗi và cleanup trên mọi đường lỗi có thể phục hồi.
- Ghi rõ đơn vị và quy ước dấu trong kiểu, tên hoặc contract. Không dùng magic number có ý nghĩa nghiệp vụ, buffer không giới hạn hoặc bỏ qua lỗi I/O/config.
- Không hard-code đường dẫn SDK, máy phát triển hoặc credential trong source/build script. Dependency được khai báo và khóa phiên bản phù hợp.

## 6 Dữ liệu và điều khiển

- Canonical point là nguồn dữ liệu chung; register và UUID chỉ là adapter giao thức. Giữ semantic PointId, đơn vị, dấu, quality và instance đã phát hành.
- Snapshot có timestamp/age và quality. Không biến stale, invalid hoặc unavailable thành dữ liệu GOOD hoặc số 0 hợp lệ.
- Mọi lệnh từ Web, Cloud, Modbus, IEC104, lịch hoặc master đi qua arbitration của Runtime, có nguồn, định danh, revision và thời hạn phù hợp.
- Phân biệt accepted, dispatched, readback-verified và effect-observed. Không báo thiết bị đã áp dụng chỉ vì enqueue hoặc gửi protocol thành công.
- Mất input/owner hoặc hết hạn lệnh phải xử lý theo fail-safe đã chốt; không tự replay lệnh control cũ sau reconnect/reboot. Deadline dùng monotonic clock; lịch và timestamp dùng UTC cùng policy múi giờ rõ ràng.

## 7 Giao thức và tương thích

- Modbus TCP Server và IEC104 Server là northbound; đọc snapshot và chuyển control intent qua Runtime. Mapping/register/IOA/profile phải có version và golden vector.
- Giữ riêng contract SolarBK/EVN legacy và EVN 2026; kiểm tra đúng map kW/% trước cho phép ghi. Không renumber, đổi đơn vị hoặc mở rộng layout legacy âm thầm khi tăng fleet.
- Profile thiết bị mới cần tài liệu register/protocol, capability và fixture. Chức năng ghi cần validation, readback và kiểm thử riêng.
- Lịch sử/replay IEC104 có policy riêng với MQTT outbox. Không suy ACK của giao thức này tương đương giao thức khác; control command không nằm trong telemetry replay.

## 8 Cấu hình mạng và bảo mật

- Cấu hình có validate, schema/version, revision và transaction. Chỉ publish sau commit; thể hiện rõ saved/applied/pending/failed và xử lý conflict.
- WAN/LAN tách theo policy; dịch vụ chỉ bind vào zone cho phép. Lưu lượng bắt buộc qua IPsec không được fallback plaintext khi tunnel mất.
- API ghi kiểm quyền tại backend. Quyền của raw Modbus/IEC104 được xác định theo connection/profile/network policy, không tự thừa hưởng Web session.
- Secret/private key/token không có trong source, log, GET API, export hoặc diagnostic. Giữ TLS/certificate verification; xử lý lỗi giờ/CA thay vì bỏ xác minh.
- Dùng một owner cho mỗi cấu hình persistent hoặc policy mạng. Không để nhiều service tự sửa route/firewall hoặc lưu cùng dữ liệu thành nhiều nguồn độc lập.

## 9 OTA và phục hồi

- Thiết kế OTA từ đầu qua UpdateBackend. Web/MQTT/Cloud tạo cùng loại job; chỉ updater/backend được ghi slot, có một install owner.
- Xác minh chữ ký, hash và board/ABI/layout/schema tương thích trước cài. Signing key release không nằm trên gateway; identity/credential của lab và sản phẩm phải tách riêng.
- OTA hệ thống dùng inactive slot, maintenance gate, boot trial, health confirmation và rollback/recovery đã được kiểm chứng. Bảo toàn cấu hình riêng của board, dữ liệu và credential.
- Rollback phải giữ cặp software/hardware-profile/data-schema hợp lệ. Không migration phá hủy dữ liệu dùng chung rồi mặc định rootfs rollback sẽ khắc phục.
- Test backend chỉ ghi file/disk image trong môi trường thử cách ly. Không ghi block device của máy phát triển; không nạp image QEMU lên board thật.
- Chỉ flash/OTA/xóa dữ liệu board thật trong phạm vi đã được người dùng yêu cầu hoặc ủy quyền; không tự kèm thao tác đó khi nhiệm vụ chỉ là build/test host hoặc QEMU.

## 10 Kiểm thử và bàn giao

- Chọn kiểm thử theo thay đổi: schema/config, golden profile/mapping, control scenario, protocol integration, UI/API hoặc fault injection. Dùng lệnh build/test thực sự có trong repo; không mô tả scaffold là tính năng hoàn chỉnh.
- Lỗi tìm thấy trên board được đưa về cùng codebase, bổ sung regression phù hợp và chạy lại test bị ảnh hưởng trên host/QEMU/target. Không tạo nhánh firmware riêng chỉ để xử lý số cổng khác nhau.
- Mock slot pass không phải boot A/B pass; QEMU pass không phải HIL pass. Không suy ra khả năng production từ build thành công.
- Khi bàn giao, nêu thay đổi, cách kiểm tra, kết quả thực tế và phần chưa kiểm chứng. Artifact cần truy vết commit/build, target, config/profile, dependency và checksum khi có.
- Cập nhật tài liệu kỹ thuật theo mục 11. Chỉ chạy lại/mở rộng test khi thay đổi hoặc kết quả mới cần đến.
- Áp dụng [checkpoint kiểm thử](docs/development/testing-checkpoints.md): vòng sửa nhỏ CP0 chỉ incremental build và test trực tiếp; CP1 kiểm component; CP2 kiểm tích hợp; CP3 mới chốt full Debug/Release/ASan/TSan theo phạm vi. Không chạy full matrix sau mỗi chỉnh sửa nhỏ.
- Dùng lại kết quả khi source/schema/fixture/dependency/toolchain/flags liên quan không đổi. Thay đổi chỉ Markdown kiểm nội dung/link/diff, không tự build/CTest lại. Lỗi memory/race hoặc thay đổi boundary có thể yêu cầu nâng mức kiểm tương ứng.
- Cuối mỗi checkpoint, sau khi build/test đã kết thúc và bằng chứng đã lưu, dọn tệp rác, tệp tạm và đầu ra bỏ dở do lần chạy tạo ra trên Windows và Linux build mirror nếu có. Xác minh đường dẫn và nguồn gốc trước khi xóa. Giữ bằng chứng nghiệm thu, artifact còn tham chiếu và build/cache còn dùng cho lượt incremental.
- Cập nhật [SESSION.md](SESSION.md) ngay theo từng bước triển khai và ở mỗi checkpoint: làm tới bước nào phải cập nhật `SESSION.md` tới đúng bước đó (khi xong từng bước, khi tạm dừng hoặc khi gặp lỗi/blocker) để các thành viên khác và phiên sau nắm rõ tiến độ thực tế. Nội dung cần ghi scope đã duyệt, bước đã xong, kết quả thực tế (tách riêng host/QEMU/board), phần đang dở/blocker, trạng thái commit/CI và bước tiếp theo; không đợi đến cuối toàn bộ đợt mới cập nhật. `SESSION.md` không thay thế technical docs hoặc evidence nghiệm thu.

### 10.1 Rút ngắn vòng phát triển

- Chọn đường triển khai có tổng thời gian ngắn nhất trong phạm vi đã duyệt. Kiểm sớm đúng nguồn, target, ABI, nguồn lực và thiết bị cần dùng trước bước tốn thời gian. Khi có lỗi, tái hiện bằng ca nhỏ nhất và dừng các bước phụ thuộc vào kết quả lỗi.
- Gom thay đổi liên quan vào một vòng build tăng dần theo nhóm target. Giữ build tree và cache còn hợp lệ. Dùng lại artifact đã xác minh nếu các đầu vào liên quan khớp. Sau khi sửa lỗi, chạy lại ca lỗi và các ca bị tác động trước khi chốt checkpoint.
- Chuẩn bị fixture, lệnh chạy và nơi lưu bằng chứng trong lúc build. Làm song song các việc độc lập khi đủ tài nguyên. Chạy tuần tự khi dùng chung board hoặc khi các guest có thể làm sai phép đo timing, RAM hay health. Phối hợp một người điều khiển board tại một thời điểm.
- Với firmware, đo kích thước và kiểm đầu vào trước khi ký. Dùng cùng bộ ký và hash đã chốt cho các ca liên quan. Lưu lệnh, hash, kết quả và bước còn mở để phiên sau tiếp tục đúng mốc. Giữ đầy đủ các bước xác minh chữ ký, tương thích, sao lưu/phục hồi và kiểm trên target theo phạm vi nghiệm thu.

## 11 Đồng bộ tài liệu kỹ thuật với mã nguồn

- Mỗi đợt triển khai hoặc chỉnh sửa mã nguồn phải tạo/cập nhật tài liệu kỹ thuật tương ứng trong cùng đợt thay đổi, trước khi bàn giao. Khi dùng commit/PR, tài liệu đi cùng thay đổi mã nguồn liên quan; không để thành công việc bổ sung không có đầu ra.
- Cập nhật đúng tài liệu của component trong `docs/architecture/`, `docs/protocols/`, `docs/development/`, `docs/operations/` hoặc README kỹ thuật liên quan. Kế hoạch tổng/changelog không thay thế đặc tả kỹ thuật của phần đã triển khai.
- Tài liệu phản ánh hành vi thực tế, interface/config/schema, ownership/lifecycle, xử lý lỗi, tương thích/migration và cách build/chạy/kiểm thử khi các nội dung đó bị ảnh hưởng. Với thay đổi nội bộ không đổi contract, cập nhật ghi chú kỹ thuật hoặc evidence phù hợp và nêu rõ contract được giữ nguyên.
- Phân biệt thiết kế, phần đã triển khai và kết quả đã kiểm chứng; không công bố test chưa chạy hoặc tính năng chưa có. Khi bàn giao, dẫn tài liệu đã cập nhật cùng phần còn chưa kiểm chứng.
