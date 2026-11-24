# Rà soát budget clock và xác thực IPC

Ngày cập nhật 24/11/2026, đối chiếu bốn nhận xét của người dùng với [contract IPC](../architecture/ipc-contract.md). Đây là sửa đặc tả G0.3.1 và kế hoạch nguồn; chưa chạy auth spike, chưa xác minh board thật và chưa sửa code/build/dependency.

## 1 Byte budget là gate admission riêng với số pending

Chọn tính theo kích thước/capacity của từng buffer thực tế, không giả định reply dùng chung cache hoặc ZeroMQ zero-copy. Pending 32 là số context tối đa, không phải cam kết giữ được 32 reply 256 KiB cùng lúc. Trước allocate/encode/enqueue phải reserve credit; nếu không đủ thì BUSY trong error budget hoặc drop có metric khi cả error/send budget hết. Không chờ người đọc để nhả credit trong Runtime lock.

Trần encoded buffer application là 2 MiB mỗi process, bao gồm cache, request/reply đang giữ, encode scratch/copy và candidate của consumer nếu process đó có consumer. Dành 16 KiB control/error reserve **trong** 2 MiB. Charge mỗi reply riêng dù triển khai sau có shared payload; không dùng shared memory/zero-copy để chứng minh admission đúng. Credit nhả khi buffer không còn được application giữ; nếu handoff zero-copy còn giữ allocation thì phải theo lifetime/free callback, không nhả chỉ vì send trả success.

Ví dụ chỉ có cache 256 KiB và reserve 16 KiB: còn 1776 KiB, giữ được nhiều nhất 6 reply 256 KiB; reply thứ 7 cần BUSY nếu chưa có credit nhả. Scratch/request đang giữ sẽ giảm số này. Mỗi pending context chưa có reply không đặt sẵn một reservation 256 KiB.

Phần queue trong libzmq nằm ngoài trần encoded application, cần ledger/đo riêng. Kịch bản **8 RPC connection**, mỗi connection SNDHWM 4 và frame 256 KiB, có 8 MiB outbound payload danh nghĩa ở ROUTER. Thêm 8 SUB connection với PUB SNDHWM 2 cho 4 MiB nữa, cùng 128 KiB inbound RPC payload danh nghĩa và 2 MiB app, là 14,125 MiB payload minh họa, chưa có header/allocator/kernel/crypto/parser. Không phải RSS hard bound: HWM là message theo peer, physical allocation có thể share/copy và một principal có thể mở nhiều connection. Không lấy 8 principal làm 8 connection.

G0.3.3 phải đo trường hợp một và nhiều physical connection/principal, reader không đọc, full-size reply/PUB và malformed multipart. Ghi peak RSS/FD, app charged/reserved/high-water, BUSY/drop và khả năng nhả bộ nhớ sau close. Chỉ sau dữ liệu này mới quyết budget process/supervision phù hợp; không tuyên bố Runtime được bảo vệ OOM bằng HWM.

## 2 Chu kỳ và ngưỡng suspend

Lấy bộ ba MONOTONIC M1 → BOOTTIME B → MONOTONIC M2. Một sample hợp lệ khi M2≥M1 và bracket ≤1 ms; offset thật nằm trong [B−M2, B−M1]. Baseline interval giữ cố định từ bootstrap trước Runtime start/consumer nhận current, không cập nhật trôi theo mỗi sample.

Đo tại bootstrap, trước mỗi capture/encode hoặc enqueue successful reply/PUB, trước accept successful reply/event, trước mỗi phép đánh giá usability của cache, và timer riêng chu kỳ 100 ms khi idle. Timer chỉ bảo dưỡng liveness: nếu bị scheduler trì hoãn, event-driven check vẫn phải chạy trước sử dụng dữ liệu. Namespace identity/boot mode cũng được xác nhận tại các điểm này; lỗi sample không dùng lại kết quả “healthy” cũ.

Discontinuity nếu interval mới nằm cao hơn baseline hơn 5 ms (`new.lower > baseline.upper + 5 ms`) hoặc thấp hơn hơn 5 ms (`new.upper < baseline.lower − 5 ms`). Equality không latch. Bracket không đạt hoặc read/overflow/identity lỗi làm clock check unavailable và vô hiệu current; không gán tắt thành suspend. Fault latch không tự clear bằng Hello hoặc đổi baseline; restart Runtime/IPC và required first-progress mới cho dữ liệu usable lại.

Ngưỡng có nghĩa các dịch chuyển nhỏ có thể chưa bị latch. Để không báo data trẻ hơn, producer cộng guard 7 ms vào từng age trước seal, consumer cộng guard 7 ms vào effective age một lần khi đánh giá (5 ms threshold + hai bracket tối đa 1 ms). Guard không cộng dồn mỗi lần đọc lại cùng packet. Baseline cố định giữ được tích lũy của nhiều suspend nhỏ; toàn bộ phép cộng/trừ phải kiểm overflow. Đây là budget thiết kế cần boundary tests, không phải detector đã được chạy.

## 3 Kernel board tham chiếu và compatibility

Đã đọc **hai boot_hdmi.fex**, không chỉ suy từ tên folder, trong bộ `D:/Linux/TL536/TLT536-EVM(Buildroot-2022.05)_V1.3/4-Software documentation/Linux/Kernel/image/v1.2/`. Đọc chuỗi kernel và giải nén embedded IKCONFIG trong memory; không mount, flash hoặc thực thi image.

| Biến thể image tham chiếu | Version trong image | Embedded config | SHA-256 boot_hdmi.fex |
| --- | --- | --- | --- |
| linux-5.10.198-v1.2-gd616499_bsp-v1.2-ga2aeaab | 5.10.198-gd616499 | CONFIG_TIME_NS=y, CONFIG_NAMESPACES=y | `aa9b78e636102493b2b0584919854cb3ae5e4ef1c0096a0dc8d1243d3eb7f2a5` |
| linux-5.10.198-rt97-v1.1-ga649c42_bsp-v1.2-ga2aeaab | 5.10.198-rt97-ga649c42 | CONFIG_TIME_NS=y, CONFIG_NAMESPACES=y | `a1f8c89b51f65060b86242ae9868b073ecabcdf3823ae8c46f3e69bba7f5d492` |

Evidence tại `build/evidence/g0.3-contract-review2/reference-kernel.json`, được ignore. Hai artifact có capability build cho time namespace; chưa chứng minh image đang boot, procfs permission/layout hoặc board cuối cùng. User đã nói TL536 chỉ là mẫu và board có thể đổi, nên kernel production vẫn chưa chốt. Target admission phải ghi uname/build hash, config TIME_NS, namespace readable, clock support và launch policy trên target thật; version ≥5.6 riêng nó chưa đủ vì config/backport/permission khác nhau. [Linux namespace documentation](https://man7.org/linux/man-pages/man7/time_namespaces.7.html).

Contract bổ sung hai mode tường minh: `time_namespace` mặc định, và `host_boot_only` cho deployment bare metal cũ với profile/launch policy đã được duyệt. Mode thứ hai chỉ so boot ID và MONOTONIC/BOOTTIME, không hỗ trợ container, time namespace hoặc migration; cần bằng chứng kernel không virtualize hai clock (feature/config đã xác minh), không chỉ uname thấp. Không auto-select vì `/proc/self/ns/time` thiếu hoặc EACCES. Hai peer phải cùng mode được bootstrap cho phép; request/Hello không được đàm phán downgrade. Với kernel có TIME_NS, giữ mode mặc định; không bật host_boot_only để né lỗi permission.

Host_boot_only là đường compatibility được thiết kế trước codec, chưa là implementation hoặc approval cho một target chưa chọn. Muốn enable phải chốt deployment profile và duyệt rõ trước integration; không để engineer tự fallback khi G0.3.3 gặp lỗi. Nếu chưa có evidence/profile cho mode đó thì target chưa admitted, nhưng vẫn phát triển host bình thường.

## 4 Auth phải qua spike trước codec

Đọc source 4.3.5 chỉ cung cấp giả thuyết, không là kết quả runtime. Chuyển đầu G0.3.2 thành **G0.3.2A auth feasibility spike**, rồi mới G0.3.2B codec. Spike pin libzmq/libsodium, dùng C API PUB/SUB + ZAP REP, không cần cppzmq/Protobuf hoặc Runtime integration.

Phải có positive delivery control và handshake observation để “không nhận data” không pass giả vì SUB chưa sẵn sàng. Thử missing handler, ZAP deny/error/stall, unknown client key, wrong server pin, handler unbind trong khi PUB còn sống và đúng thứ tự stop. Một case cố ý thiếu handler phải **ghi quan sát thực tế**, kể cả có data lọt; chỉ case production-like có wrapper mới yêu cầu không lọt. Không đổi expectation để làm pass theo suy đoán source.

Nếu provider/build không hỗ trợ CURVE, deny/error vẫn cho fresh data qua, hoặc không giữ được fail-closed lifecycle bằng API stable, dừng trước codec, sửa auth design và trình scope mới. Native G0.2 pass hoặc một no-delivery timeout không thay gate này. Phạm vi, version/commit, file, test và điều kiện đạt ở [kế hoạch spike](g0.3.2a-zap-spike-plan.md).

Sau review, người dùng đã duyệt A ngày 24/11/2026. [CP1 native](../releases/g0.3.2a-zap-spike-native.md) xác nhận missing/unbind ZAP cho unknown key nhận fresh nonce; controller giữ REP đến sau listener CLOSED đạt trên pin đã chốt. Contract nâng thiết kế 1.2, vẫn chưa có wire/transport Runtime sản phẩm; scope B chưa duyệt. Evidence review tài liệu bên trên là mốc trước implementation, không thay evidence CP1.
