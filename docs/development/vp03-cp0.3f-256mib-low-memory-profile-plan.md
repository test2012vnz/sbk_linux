# VP03.4 CP0.3F — profile low-memory 256 MiB

Ngày lập: 29/11/2026

Trạng thái: **đã duyệt và triển khai profile IPC tùy chọn 256 MiB**. CP0.3F kiểm riêng IPC. Nghiệm thu gateway đầy đủ cần image sản phẩm, cấu hình dịch vụ và board thực tế.

Tài liệu này lưu baseline CP0.3F ở 64 KiB. Xem [CP0.3G](vp03-cp0.3g-256mib-encoding-and-pressure.md) để lấy giới hạn hiện hành và phép đo mới.

## 1. Mục tiêu

Xây profile tùy chọn cho board có 256 MiB RAM vật lý, giảm lượng IPC có thể chờ và vẫn giữ nguyên profile hiện tại làm mặc định. Phạm vi CP0.3 chỉ chứng minh giới hạn IPC; VPN daemon, Buildroot rootfs và toàn bộ service composition phải được đo riêng trước khi công bố 256 MiB là cấu hình sản phẩm.

Phân biệt RAM vật lý ghi trên board với `MemTotal` Linux nhìn thấy sau carve-out. Báo cáo QEMU/board phải ghi cả hai, cùng `MemAvailable`, RSS từng process, socket memory nếu đọc được và trạng thái OOM.

## 2. Bằng chứng hiện tại

- `ByteBudget` giới hạn 2 MiB app-owned encoded buffer **trên mỗi process**; nó không bao gồm queue libzmq, kernel socket, decoded object, allocator, thread, VPN hoặc service nền.
- Envelope danh nghĩa Runtime + Manager hiện là 104–128 MiB theo trần route/HWM/frame đã ghi ở [CP0.3 memory envelope](vp03-cp0.3-memory-envelope-plan.md). HWM là message-count và có overshoot; đây không phải hard RSS bound.
- Runtime IPC có tối đa 32 route theo sizing profile; status PUB không enforce số subscriber. Manager có tối đa 8 principal, tối đa 4 session/principal khi không phát credential hoặc 1 khi có credential source.
- CP0.3A–E là pressure fixture trên Linux host/WSL, không phải phép đo toàn bộ gateway, QEMU 256 MiB hay board/HIL.

## 3. Chính sách cho profile 256 MiB

Profile là **opt-in**; profile/default hiện tại và wire format không đổi.

| Phần | Giá trị | Lý do và điều kiện |
| --- | ---: | --- |
| Runtime RPC | Tối đa 4 principal, 1 session/principal; pending tối đa 8 tổng, 2/principal | Giảm số route và decoded request đang chờ |
| Runtime RPC reply | 64 KiB; request giữ 4 KiB | Cần regression snapshot lớn nhất với inventory hợp lệ trước khi chốt |
| Runtime status PUB/SUB | Tắt trong profile 256 MiB; consumer dùng RPC polling | PUB hiện không có subscriber admission; tránh queue trạng thái không bounded theo peer |
| Manager IPC | Tối đa 8 principal, 1 session/principal; pending tối đa 8 tổng, 1/principal | Giữ các owner cần thiết nhưng bỏ session nhân lên |
| Manager reply thường | 64 KiB | Phải kiểm các projection/config hợp lệ lớn nhất và giữ lỗi resource-limit rõ ràng |
| Manager credential delivery | Giữ cap 160 KiB và một bundle outstanding toàn server | Credential multipart không nằm trong reply cap thường; không giảm nếu chưa có format/size evidence |
| ZeroMQ HWM | Giữ giá trị hiện tại | CP0.3 chưa chứng minh HWM nhỏ hơn tương thích; HWM không được coi là byte cap |
| App-owned ledger | Giữ 2 MiB/process ở CP0.3F | Thay ledger là quyết định riêng; đây không phải ngân sách RAM tổng |

Với HWM hiện tại, phép sàng lọc candidate cho Runtime RPC là khoảng 2 MiB (4 route × 8 × 64 KiB), Manager thường khoảng 4 MiB (8 route × 8 × 64 KiB), cộng credential outstanding và overshoot. Đây chỉ là payload estimate; pressure test phải đo thực tế. Mục tiêu thử nghiệm ban đầu là unread payload IPC tổng không quá 16 MiB trong topology đã nêu, không thay thế đo `MemAvailable`/socket memory.

Tắt status PUB/SUB là trade-off sản phẩm: client 256 MiB cần poll RPC theo deadline/backoff và không nhận event stream. Nếu yêu cầu status push, phải thiết kế subscriber admission thực thi được trước; không dùng danh sách key hoặc HWM làm bằng chứng cap số connection.

OTA staging phải ghi theo luồng vào inactive slot/eMMC, không giữ toàn bộ image trong RAM. UpdateBackend/OTA chưa được triển khai trong CP0.3 nên yêu cầu này chưa có bằng chứng source hoặc target.

## 4. Phạm vi triển khai đã duyệt

### Component/API

- Thêm kiểu policy opt-in tại `libs/ipc/include/sbk_edge/ipc/resource_profile.hpp`; các giá trị cấu hình là profile, không thêm danh sách count lặp vào `hardware.json`.
- Bổ sung lựa chọn profile vào `QueryServerOptions` tại `libs/ipc/include/sbk_edge/ipc/query.hpp` và `ServerOptions` tại `libs/ipc/include/sbk_edge/ipc/manager_config/server.hpp`.
- Runtime áp giới hạn session/pending/negotiated frame tại `libs/ipc/transport/query.cpp`; status publisher/client negotiation được tắt rõ ràng theo profile tại `libs/ipc/transport/listeners.cpp` và `libs/ipc/transport/query_client.cpp`.
- Manager áp session/pending/reply caps ở `libs/ipc/manager_config/server.cpp`; negotiation/codec giữ cap credential riêng tại `libs/ipc/manager_config/types.hpp` và `libs/ipc/manager_config/codec.cpp`.

### Regression và evidence

- Thêm case low-memory/default compatibility trong `tests/unit/ipc/query_test.cpp`, `tests/unit/ipc/status_transport_test.cpp`, `tests/unit/ipc/manager_config_test.cpp`.
- Mở rộng `tests/unit/ipc/manager_config_pressure_test.cpp` cho slow readers, reconnect, max legal snapshot/config và credential delivery trong profile mới.
- Chạy CP0 trước cho target IPC bị ảnh hưởng; khi policy hoàn tất, CP1 chạy các executable IPC liên quan. Không chạy full matrix sau mỗi sửa nhỏ.
- Pressure evidence phải kiểm đúng cap, fast-peer liveness, BUSY/resource-limit, deadline, hết credit sau disconnect, RSS/FD/unread payload và không lặp hoặc replay credential.
- Nếu có QEMU fixture phù hợp, giới hạn guest 256 MiB và chạy đúng binary/profile; kết quả chỉ là IPC/lab evidence. Chỉ nghiệm thu toàn gateway sau khi service composition, rootfs, VPN và updater được tích hợp.

### Tài liệu

Cùng đợt source phải cập nhật `docs/architecture/manager-config-ipc-contract.md`, `docs/development/manager-config-ipc.md`, tài liệu Runtime query/status liên quan, tài liệu CP0.3 này và `SESSION.md`. Mô tả riêng profile mặc định, profile low-memory, hành vi poll khi tắt PUB, lỗi vượt cap và kết quả test.

## 5. Tương thích, rủi ro và gate

- Mặc định hiện tại giữ nguyên; profile low-memory chỉ bật qua composition/config đã chọn. Không đổi schema persistent, Protobuf wire, marker hay dependency.
- Client yêu cầu status subscription trong profile 256 MiB phải nhận feature negotiation thất bại rõ ràng; client hỗ trợ RPC polling dùng được. Không fallback ngầm hoặc báo status event đang hoạt động.
- Projection vượt 64 KiB có thể nhận `resource_limit`; phải chứng minh giới hạn này không cắt cấu hình hợp lệ cần dùng hoặc điều chỉnh candidate trước khi phát hành.
- CP0.3F không thể chứng minh RAM tổng 256 MiB vì chưa có board vật lý/rootfs/service composition. Acceptance gateway cần board xác định, Linux `MemTotal`, stress toàn stack gồm IPsec, 2 Ethernet, Modbus/IEC104, OTA/update và workload nền; ghi OOM và headroom.
- Candidate headroom ban đầu: giữ ít nhất 20% `MemTotal` khả dụng trong workload acceptance. Đây là tiêu chí đề xuất để duyệt cùng chính sách polling/cap, không phải số đo đã đạt.

## 6. Điều kiện hoàn tất CP0.3F

1. Người dùng đã duyệt chính sách ở mục 3, gồm tắt PUB/SUB và cap 64 KiB.
2. Source profile opt-in giữ nguyên default và pass regression/pressure đã nêu.
3. Technical docs và `SESSION.md` phản ánh đúng source/test.
4. Kết luận chỉ là IPC low-memory profile pass; không gọi 256 MiB là minimum production cho tới khi có composition, QEMU target phù hợp và board/HIL.

## 7. Cách bật profile

Đặt `resource_profile` thành `sbk::edge::ipc::ResourceProfile::low_memory_256_mib` khi composition tạo `QueryServerOptions`, `QueryClientOptions` và `manager_config::ServerOptions`. Runtime client đặt `status_subscription=false` và gọi `Query::snapshot` với deadline và nhịp polling của service. Với cấu hình Manager có credential provider, giữ cách thương lượng feature và ACK theo contract hiện hành.

Giới hạn session là giới hạn ở lớp ứng dụng. Xác thực ZAP và policy tiến trình vẫn cần giới hạn số kết nối thật bằng cách chỉ cấp IPC identity cho service nội bộ được provision. Một identity được cấp có thể mở nhiều transport pipe trước Hello. HWM và phép tính payload không thay cho ngân sách RAM đo trên hệ thống.

Khi nghiệm thu board, lấy mẫu `MemAvailable` trong cả workload thay vì chỉ ở đầu/cuối. Mốc 20% trong kế hoạch này là ngưỡng khảo sát. Tiêu chí phát hành theo ngân sách 25% của dự án cho tới khi có quyết định điều chỉnh dựa trên board thực tế.

## 8. Kết quả CP1 trên WSL

Debug build bốn executable IPC. Codec/projection **40/40**, Runtime query **26/26**, status **39/39** và Manager IPC **51/51**. Log, JUnit và output build trong `build/evidence/vp03-cp0.3f/`.

- Snapshot từ inventory 64 RS485 và 64 Ethernet với ID 64 ký tự, cùng các tài nguyên khác, chứa 133 resource và encode thành **11.957 byte**. Reply Manager với projection 64 Ethernet tĩnh là **8.518 byte**. Cả hai qua cap 64 KiB. Test credential chuyển riêng bundle 128 KiB qua multipart, kiểm global slot, BUSY và ACK lặp.
- Bài thử API server cho thấy client polling nhận snapshot khi status socket bị tắt. Client cần subscription bị từ chối. Runtime từ chối session thứ hai của cùng principal khi session cũ còn hoạt động và cho phép kết nối lại sau cửa sổ idle. Lượt cuối của Runtime query có regression reconnect trong `ipc-query-final.log`.
- Bài thử pressure 2 tiến trình dùng 8 route Manager, 4 route Runtime, frame 64 KiB và HWM 4 ở hai đầu. Với 7 client Manager và 3 client Runtime dừng đọc, transport nhận vào hàng đợi **90 frame, 5,625 MiB payload**. Hai client đọc nhanh vẫn phản hồi. Hai process có RSS đỉnh theo mẫu **12.504 KiB** và **11.420 KiB**, hàng đợi gửi quan sát qua `ss` là **678.400 byte**. Sau khi đóng, ledger mỗi process về 0 và FD của parent về **4**. Bài này dùng frame tổng hợp ở trần cap và giả lập số route, còn admission thật được kiểm ở các bài server riêng.

Số byte được chấp nhận vào hàng đợi đã vượt phép nhân danh nghĩa cho 10 route chậm ở HWM 4+4. Giữ kết quả này làm dữ liệu sizing cùng RSS và socket memory, thay vì dùng HWM làm trần byte.

## 9. Smoke trên QEMU x86_64 256 MiB

QEMU 8.2.2, 2 vCPU, `-m 256`, kernel 6.18.33.2 và initramfs BusyBox tối thiểu. Bốn lượt boot riêng chạy **6/6** bài tập trung gồm snapshot 133 resource, giới hạn session/reconnect, polling, credential, pending và route pressure. Linux báo `MemTotal=213356 kB` và `SwapTotal=0 kB`. `MemAvailable` thấp nhất trong các mẫu đầu/cuối là **141.396 KiB**. Log kernel của các lượt đạt không ghi OOM.

Bài route pressure trên QEMU cũng có 90 frame chờ đọc, tổng **5,625 MiB**, hai client nhanh phản hồi và FD của parent về 4. RSS đỉnh theo mẫu ở hai tiến trình là **10.724 KiB** và **9.748 KiB**. Guest không có số đo `ss` hoặc cgroup. `MemAvailable` trong smoke là mẫu đầu/cuối. Dữ liệu này chưa đo đỉnh RAM toàn gateway trong suốt workload.

Lượt thử gộp cả bốn executable vào một initramfs báo lỗi giải nén vì thiếu chỗ. Launcher đã chuyển sang một executable mỗi lượt boot. Serial logs, hash kernel và executable, cùng version QEMU nằm tại `build/evidence/vp03-cp0.3f/`. Launcher cục bộ là `build/cp03f-qemu-smoke.sh`.

## 10. Nghiệm thu trên board

Profile đã qua CP1 IPC trên WSL và smoke QEMU. Điều kiện chốt 256 MiB cho sản phẩm là áp profile trong composition của image đích, chạy cùng IPsec, northbound, OTA và tải dự kiến, rồi ghi peak memory, headroom, latency cùng tình trạng OOM trên board.
