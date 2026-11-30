# VP03.4 CP0.3 — thiết kế memory envelope cho IPC

Ngày lập: 29/11/2026

Trạng thái: **CP0.3A–E đã hoàn tất thiết kế và đo baseline. CP0.3F đã triển khai profile IPC tùy chọn 256 MiB**, qua CP1 trên WSL và smoke QEMU x86_64. Nghiệm thu ngân sách RAM của sản phẩm cần composition toàn stack và board thực tế. [Kết quả CP0.3F](vp03-cp0.3f-256mib-low-memory-profile-plan.md).

[CP0.3G](vp03-cp0.3g-256mib-encoding-and-pressure.md) ghi giới hạn hiện hành 32 KiB và kết quả đo lại. Các số CP0.3A–F được giữ để đối chiếu.

## 1. Mục tiêu

Xác định riêng ba lớp bộ nhớ của IPC để không nhầm giới hạn ứng dụng với giới hạn transport:

1. Bộ đệm encoded và scratch do ứng dụng sở hữu, được ghi vào `ByteBudget`.
2. Message đang chờ trong queue/pipeline của libzmq ở các đầu kết nối.
3. Bộ nhớ kernel socket, allocator, metadata, thread và các thành phần crypto.

CP0.3 tính envelope danh nghĩa theo số route, HWM hai đầu và reply cap; đối chiếu phép tính với libzmq 4.3.5 đã pin; xác định phương án quản lý tải; và bổ sung pressure evidence. Thiết kế ban đầu không đổi production behavior. Sau đó người dùng ủy quyền toàn CP0.3, nên CP0.3A–E đã thêm test fixture và technical docs; không đổi production source, schema, wire, HWM, dependency hoặc CMake target.

## 2. Hiện trạng đã xác nhận trong source

| Thành phần | Hiện trạng |
| --- | --- |
| Application ledger | 2 MiB cho mỗi process, gồm 16 KiB control reserve; đây là giới hạn app-owned encoded buffers |
| Runtime RPC | Tối đa 8 principal/domain × 4 live sessions = 32 route; pending queue tối đa 32 tổng và 4/principal |
| Runtime RPC message | Reply cap 256 KiB; ROUTER HWM4; DEALER mặc định SND/RCVHWM4 |
| Runtime status | PUB HWM2; SUB HWM2; payload tối đa 256 KiB; 32 subscriber là profile 8 principal × 4 session, nhưng PUB hiện không enforce subscriber/session cap |
| Manager IPC | Tối đa 8 principal; tối đa 4 session/principal khi không có credential source, hoặc 1 session/principal khi source bật |
| Manager message | Request tối đa 4 KiB; reply thường 128 KiB; credential opt-in tối đa 160 KiB |
| Manager HWM | ROUTER HWM4; DEALER mặc định HWM4; credential opt-in đặt DEALER HWM1 |
| Credential delivery | Tối đa một bundle outstanding toàn Manager server; binary bundle tối đa 128 KiB; slot được giữ tới ACK |
| Context socket cap | `shared_context()` đặt `ZMQ_MAX_SOCKETS=64` cho mỗi process; listener monitor, ZAP broker, DEALER, SUB và control sockets cũng dùng slot |
| Transport | ZeroMQ 4.3.5, CURVE/ZAP, IPC; `MAXMSGSIZE` nhận plaintext cap cộng 33 byte CURVE overhead |

Số route RPC trên là trần policy hiện tại, không phải số client dự kiến của một board hoặc số route chắc chắn đồng thời mở được. PUB status chưa có admission counter, nên 32 subscription là sizing profile chứ không phải giới hạn thực thi. `ZMQ_MAX_SOCKETS=64` có thể làm giới hạn thực thấp hơn vì monitor/auth/client sockets cùng dùng context. Runtime và Manager là service owner riêng; nếu chạy ở process riêng thì mỗi process có ledger/context riêng. CP0.3B–E đo topology process, RPC và PUB riêng/cùng Runtime; chúng vẫn là transport fixtures, không thay service-level admission hoặc HIL.

### Cách tính danh nghĩa

Với mỗi hướng queue, dùng phép sàng lọc:

`payload_nominal = active_routes × effective_HWM_per_pipe × negotiated_reply_cap`

Trong source libzmq đang pin, HWM của pipe kết hợp HWM gửi của socket sở hữu pipe với HWM nhận của peer. HWM là message count, không phải byte count; trạng thái message đang truyền, cách schedule các route và việc peer đọc chậm có thể làm quan sát khác phép nhân danh nghĩa. Vì vậy không dùng công thức này như hard cap cho RSS hoặc kernel memory.

| Queue | Giả định hiện hành | Payload danh nghĩa |
| --- | --- | ---: |
| Runtime RPC | 32 route × (ROUTER SNDHWM4 + DEALER RCVHWM4) × 256 KiB | 64 MiB |
| Runtime status PUB | 32 subscriber × (PUB SNDHWM2 + SUB RCVHWM2) × 256 KiB | 32 MiB |
| Manager, credential source bật | Tối đa 8 route; credential client 160 KiB/HWM1 hoặc client thường 128 KiB/HWM4; chọn cohort tạo tổng lớn hơn | tối đa danh nghĩa 8 MiB |
| Manager, credential source tắt | 32 route × (ROUTER SNDHWM4 + DEALER RCVHWM4) × 128 KiB | 32 MiB |

Theo mô hình trên, tổng payload queue danh nghĩa Runtime + Manager là khoảng **104 MiB** khi Manager có credential source, hoặc **128 MiB** khi source tắt. Đây là phép sàng lọc dùng trần route policy, chưa khấu trừ socket slots cho monitor/auth/client; CP0.3 cần tính khả năng topology đồng thời với giới hạn 64 socket. Nó chưa cộng kernel socket memory, bản sao ở thời điểm chuyển queue, per-message metadata, allocator fragmentation, crypto, inbound requests, các client khác hoặc process runtime nền. Global credential slot giảm outstanding secret bundle xuống một bundle, nhưng không thu nhỏ queue của các reply cấu hình thường.

## 3. Bằng chứng đã có và giới hạn

- CP0.1: 8 peer không đọc, ROUTER HWM4, DEALER HWM1, frame 160 KiB; 56 reply chưa đọc, 7/route, tổng 9,175,040 byte. Kết quả vượt phép nhân danh nghĩa 8 × (4+1) × 160 KiB = 6.25 MiB, cho thấy HWM không tạo byte cap chính xác.
- CP0.2: cùng frame/peer profile nhưng mỗi backing có charge. Qua 10 lượt có 35–36 reply chưa đọc, tổng 5,734,400–5,898,240 byte; app ledger là 1,966,080 byte; RSS delta mẫu 6,056–6,088 KiB. Các route gặp budget rejection trước khi fixture thấy HWM blocked. Kết quả cho thấy backing callback có thể được gọi sau khi libzmq chuyển/copy message khỏi vùng app-owned, trước khi peer đọc.
- `ByteBudget` tiếp tục bảo vệ app allocations và pending encoded reply. Nó không nhìn thấy byte queue đã được libzmq/kernel nhận ownership.
- Các giá trị CP0.1/CP0.2 là Linux WSL fixture, không phải kết quả full process, QEMU, board hoặc HIL.

Xem [Manager IPC technical](manager-config-ipc.md), [contract Manager IPC](../architecture/manager-config-ipc-contract.md) và [SESSION](../../SESSION.md) để biết command, test result và lịch sử.

## 4. Phương án thiết kế

### A. Giữ ZeroMQ, định nghĩa queue envelope theo topology — đề xuất cơ sở

- Giữ 2 MiB là application ledger; đổi ngữ nghĩa tài liệu/metrics để gọi rõ đây là `app-owned encoded budget`.
- Đặt trần active route theo deployment service topology, không dựa riêng vào trần 8 principal × 4 session. Giữ ID principal/role và policy auth hiện tại.
- Tính và công bố per-domain cap gồm active routes, HWM hai đầu, negotiated frame cap, inbound cap và status subscribers. Áp dụng cùng bảng cho Runtime, Manager, client và board-level aggregate.
- Không hạ HWM xuống 1 mặc định: regression đã cho thấy ROUTER HWM1 làm timeout response/multipart. Mọi thay HWM phải qua compatibility regression và pressure test.
- Lưu lại payload queue đo được và RSS/kernel memory riêng. Không tuyên bố HWM là hard RSS cap; có headroom cho overshoot đã thấy trong CP0.1.

Ưu điểm: không đổi wire hoặc schema, tương thích với peer hiện tại. Hạn chế: giới hạn là envelope dựa trên topology/HWM đã kiểm chứng, không phải ACK xác nhận từng byte đã được peer consume.

### B. End-to-end byte credit/consume ACK

- Thêm feature version tùy chọn cho client/server; server cấp reply credit theo byte và giữ logical outstanding credit sau khi libzmq nhả backing.
- Client ACK sau khi nhận, decode và tiêu thụ reply; ACK gắn server/session/request identity, idempotent và có bound.
- Hết credit thì không dispatch reply lớn; trả BUSY nhỏ bằng control reserve hoặc chờ trong queue bounded. Timeout, disconnect, restart và ACK mất phải có trạng thái/recovery rõ ràng.
- Peer không hỗ trợ feature tiếp tục dùng cơ chế legacy với route/HWM envelope cũ; không âm thầm chuyển wire.

Ưu điểm: giới hạn được logical reply bytes chưa được client xác nhận tiêu thụ. Hạn chế: thay wire/client/server, tăng round trip, tạo trạng thái outstanding và cần xử lý ACK mất, retry, reconnect, client crash và compatibility OTA. ACK không làm biến mất kernel bytes đã gửi; nó điều khiển lượng payload đang được phép outstanding.

### C. Chỉ dựa vào HWM hiện tại

Không đề xuất làm chính sách production nếu không có route cap, frame-cap matrix và đo combined. CP0.1 cho thấy HWM4/1 đã giữ số payload đáng kể và HWM không phải byte budget chính xác.

### Khuyến nghị

Giữ A làm bước đầu: xác định service topology thực tế và đặt envelope per-domain/per-process, sau đó đo trên cùng libzmq/OS configuration. Không biến 2 MiB thành tổng queue bằng cách đổi tên metric. Nếu yêu cầu product là hard cap 2 MiB cho payload chưa consume hoặc envelope A vượt headroom RAM của board, lập plan riêng cho B và thay wire bằng feature negotiation.

Mục tiêu khảo sát hiện là board 256 MiB RAM vật lý, chưa phải mức release được nghiệm thu. Vì vậy 104/128 MiB chưa phải ngân sách release được phê duyệt; chúng là phép sàng lọc theo cực đại policy hiện tại để chỉ ra chỗ cần thu hẹp.

## 5. Kế hoạch pressure test sau khi thiết kế được chốt

### Topology

1. **Component:** Runtime RPC, Runtime PUB/SUB và Manager IPC chạy riêng để xác định từng domain.
2. **Combined in-process:** Manager + Runtime listeners dùng cùng `shared_context()`/`ByteBudget`, tái dùng D4 fixture và mở rộng theo route/frame cap.
3. **Combined multi-process:** một process Manager, một Runtime, các client chậm, cùng CURVE/ZAP và Unix IPC; đây là topology gần production hơn nếu deployment giữ service tách process.

Không gộp số đo từ các topology thành một RSS. Mỗi process có `smaps_rollup`, `VmHWM`, FD và cgroup memory riêng; board aggregate cộng process, cgroup/socket memory và system reserve theo đúng môi trường.

### Scenario

- Chạy số route 1, 8 và trần policy đã chọn; mix client HWM4/HWM1 đúng capability.
- Gửi payload nhỏ, reply cap legacy, hard cap Runtime 256 KiB và Manager credential 160 KiB; giữ các reader dừng đọc theo từng pha.
- Bật status subscribers riêng; kiểm tra PUB queue/drop và freshness/invalidate khi consumer lag.
- Trong saturation, giữ một peer liveness/control đọc nhanh để xác minh slow peer không chặn route khác.
- Kết hợp tối đa một credential bundle với Manager RPC tải thường; dùng credentials fixture, không in secret hoặc digest nhạy cảm.
- Disconnect/reconnect, đóng client khi reply đang queued, server restart và stop sạch; đo FD/queue trở về baseline.
- Chạy hiện trạng trước, sau đó chạy candidate HWM/route cap. Không sửa HWM trong CP0.3.

### Số đo và điều kiện

- App: `ByteBudget.used/peak`, số reply encoded, pending/per-route, BUSY/resource-limit, publication drops.
- ZeroMQ/OS: accepted/blocked/unread messages theo route, FD, queue observability phù hợp với endpoint, `/proc/<pid>/smaps_rollup`, `/proc/<pid>/status` `VmHWM`; nếu môi trường hỗ trợ, cgroup `memory.current`/`memory.stat` và `ss -x -m` để tách socket memory.
- Service: latency peer nhanh, thời gian queue drain, reconnect và data freshness.
- Acceptance chỉ được chốt sau khi người dùng chọn RAM target/profile: measured peak + socket memory phải nằm dưới IPC reservation với headroom đã ghi; app ledger không vượt2MiB; queue count nằm trong envelope đã chốt; peer nhanh vẫn đáp ứng deadline; không leak FD/credit qua 10 stress repetitions.
- WSL/Linux native là CP1 evidence; QEMU xác nhận composition/runtime kernel tương ứng; board/HIL mới xác nhận kernel config, RAM pressure và socket-memory thực tế. QEMU pass không thay HIL.

## 6. Phạm vi file nếu triển khai sau CP0.3

Chỉ chọn sau khi hoàn tất design decision và có approval source riêng:

- Transport/HWM and metrics: `libs/ipc/transport/listeners.cpp`, `libs/ipc/transport/query.cpp`, `libs/ipc/transport/common.hpp` và public metrics header nếu cần.
- Manager sessions/reply admission: `libs/ipc/manager_config/server.cpp`; `client.cpp` nếu đổi HWM/client credit.
- Test: `tests/unit/ipc/manager_config_pressure_test.cpp`, `tests/unit/ipc/query_test.cpp`, integration/process lab tương ứng.
- Technical: `docs/architecture/manager-config-ipc-contract.md`, `docs/development/manager-config-ipc.md`, tài liệu VP03.4 và `SESSION.md`.
- Nếu chọn B, thêm `.proto`, codec/client/server feature negotiation, golden vectors/descriptor và compatibility tests; migration chỉ khi thêm cấu hình persistent. Đây là phạm vi mới so với A.

### Tương thích và rủi ro

- Giảm sessions/HWM hoặc reply cap có thể làm peer hiện tại nhận `BUSY`, timeout hoặc mất throughput; phải kiểm handshake/old peer/multipart/status riêng.
- Thêm consume ACK đổi wire semantics và yêu cầu tất cả client phiên bản mới hiểu feature; dùng feature optional và giữ đường legacy có giới hạn.
- `ZMQ_SNDHWM`/`RCVHWM` là message-based và có thể overshoot khi pipeline/transport đang truyền; mọi số “MiB” trong công thức chỉ là payload estimate cho đến khi được đo trên target.
- RSS không bao gồm toàn bộ kernel socket memory; cgroup/socket metrics cần tách. Không lấy một test process RSS làm board aggregate.

## 7. CP0.3 native deliverables

### 7.1 Decision hiện hành

- Chọn **A làm baseline**: giữ ZeroMQ, 2 MiB là app-owned encoded ledger; route/HWM/reply cap phải được sizing theo deployment. Không đổi wire, HWM hoặc policy production trong CP0.3.
- Không chọn B (consume ACK) ở checkpoint này: native data chưa chứng minh yêu cầu product cần hard end-to-end byte cap; B đổi protocol/lifecycle và cần feature negotiation/OTA compatibility riêng.
- Shared ledger không bảo đảm fair-share giữa Manager/Runtime hoặc giữa RPC/PUB. CP0.3E cho thấy fast route vẫn tiến triển trong fixture, nhưng không tạo quota tối thiểu/fairness guarantee.
- HWM là message count, không hard byte/RSS cap. Không dùng kết quả Linux/WSL để đặt board reservation.

### 7.2 Test evidence đã chạy

- **CP0.3A:** combined Manager/Runtime same process, test pressure 10/10; payload unread 4.39–5.83 MB; app peak 1.97–2.06 MB; fast peers hoạt động. [Plan/evidence](vp03-cp0.3a-combined-pressure-source-plan.md).
- **CP0.3B:** Manager/Runtime process riêng, 8 route/domain, 10/10; payload unread Manager 5.0 MB, Runtime 5.75–6.75 MB; RSS/FD/`ss`/cgroup được tách per process/scope. [Evidence](vp03-cp0.3b-multiprocess-pressure-plan.md).
- **CP0.3C:** RPC 8 Manager/32 Runtime route, 10/10; unread payload 5 MB và 20–22.5 MB; toàn slow route bị app-budget refusal, fast route hai bên sống. [Evidence](vp03-cp0.3c-max-route-pressure-plan.md).
- **CP0.3D:** PUB/SUB 32 subscriber, 10/10; 31 slow subscriber giữ 62–63 frame/15.5–15.75 MiB; fast subscriber nhận đủ, RSS delta 30.1–31.9 MiB. [Evidence](vp03-cp0.3d-pub-subscriber-pressure-plan.md).
- **CP0.3E:** RPC+PUB cùng Runtime process/budget, 10/10; status giữ 62 frame/15.5 MiB và RPC 8.5–12 MiB unread; 28 slow RPC route budget-refused, fast RPC/SUB sống. [Evidence](vp03-cp0.3e-runtime-rpc-pub-combined-plan.md).
- Build `sbk-edge-manager-config-tests` và `sbk-edge-ipc-status-tests` đạt; focused pressure + credential-slot đạt **8/8**, full status target **38/38**. Không chạy full matrix/QEMU/board vì CP0.3 chỉ thêm test fixture và technical docs.

### 7.3 Điều kiện production còn mở

- 256 MiB RAM vật lý là mục tiêu profile tiết kiệm đang khảo sát; board, Linux `MemTotal`, kernel/socket configuration, process/cgroup reservation, background workload và headroom chưa được đo. Chưa thể gọi đây là mức RAM sản phẩm đã nghiệm thu.
- Baseline vẫn dùng tối đa 4 session/principal và PUB không enforce subscriber cap. Profile tùy chọn 256 MiB áp 1 session/principal và tắt PUB. Composition chọn RPC polling trên profile này.
- Đã có smoke IPC trên QEMU x86_64 256 MiB. Nghiệm thu toàn hệ thống cần rootfs, IPsec, protocol services, updater và các phép đo board/HIL, nhiệt độ và storage.
- Phase board cần chọn profile ngay từ composition và kiểm tra giới hạn transport trong topology thật. Giới hạn session ứng dụng cho phép sizing số route được phục vụ. Process isolation và provisioning giới hạn ai có thể mở transport pipe.

### 7.4 Kết luận checkpoint

CP0.3F giảm envelope IPC cho board 256 MiB và đã chạy smoke trong QEMU. Chi tiết component và phép đo nằm ở [Manager IPC technical](manager-config-ipc.md), [IPC contract](../architecture/manager-config-ipc-contract.md) và [CP0.3F](vp03-cp0.3f-256mib-low-memory-profile-plan.md). Nghiệm thu gateway đầy đủ thuộc mốc tích hợp image và board.
