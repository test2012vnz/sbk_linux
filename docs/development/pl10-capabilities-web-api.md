# PL10 capabilities — adapter Manager và API lab

Ngày 07/12/2026. Phạm vi triển khai là thư viện C++ đọc Runtime IPC, projection HTTP JSON, harness HTTP loopback để kiểm thử và nguồn trực tuyến trong Web demo. [Thiết kế CP0](pl10-capabilities-web-api-plan.md) giữ phương án tích hợp daemon Drogon/auth ở đợt sau.

## Source và ownership

Thư viện `sbk::edge::hardware_capabilities` nằm tại [Manager web](../../apps/manager/web/CMakeLists.txt). Public header là [hardware_capabilities.hpp](../../apps/manager/web/include/sbk_edge/manager/web/hardware_capabilities.hpp), namespace `sbk::edge::manager::web`. CMake/tests riêng tại [tests/pl10](../../tests/pl10/CMakeLists.txt) tạo build tree riêng và tham chiếu repo bằng `add_subdirectory`. Các CMakeLists của Manager gốc và tests gốc chưa gắn target này.

`HardwareCapabilities` sở hữu một QueryClient query-only và một worker poll. Mỗi query có deadline monotonic 350 ms. Thành công chờ ít nhất 250 ms trước query sau, lỗi chờ 1/2/4/5 giây. Standard và `low_memory_256_mib` cùng dùng đường này. Profile 256 MiB chỉ cần `query.sock`, giữ cap IPC 32 KiB hiện có. `status_subscription=true` bị từ chối ở constructor.

Worker chỉ publish sau khi payload là Snapshot, hợp lệ và còn tuổi. State là một shared immutable object, được thay nguyên khối bằng atomic. Getter pin state, lấy HostClockSample ngoài lock rồi encode. Không có IPC query trong getter. Enum, membership, age và provenance dùng validator/helper IPC hiện có. Snapshot/progress tuổi hiệu lực cộng đúng elapsed và consumer guard từ wire sample, không reseal theo lần read.

Trong cùng stream/view, sequence, revision và sampled time phải không lùi. Cùng cursor phải cùng payload/sample time. Identity mới thay cả snapshot. Lỗi query xóa current. Getter tự phát hiện snapshot stale dù worker đang chờ backoff. ClockGuard latch khi clock mất hoặc discontinuity, kiểm boot/time namespace ở projection. Stop chặn đọc mới, vô hiệu state, gọi stop client và join worker. Getter đang chạy chỉ giữ shared immutable message.

## JSON và phạm vi capabilities

Projection trả `CapabilitiesResponse{status, body}`. Body có `schema_version=1`, `state`, `snapshot`, `error`. Snapshot gồm source, identity, profile, sequence, status revision, lifecycle, tuổi/giới hạn tuổi, provenance và ports. Chỉ lọc các ResourceRecord RS485/Ethernet. Cổng giữ ID, required, resolve/reason, availability/health/reason, observation/progress age và `status_usable`.

Counter 64 bit và nanosecond được ghi thành chuỗi thập phân. UUID/hash là hex thường. Age/reason/progress absent giữ null theo contract. HTTP projection không xuất OS path, selector, MAC hoặc credential. Trần body là 128 KiB standard, 32 KiB low-memory. Bounded IPC DTO cho phép tối đa 128 cổng và 5 singleton, serialization vượt cap trả `response_limit` cho cả snapshot. Trần này kiểm body sau serialize DTO có giới hạn, không phải quota RSS tổng hoặc credit buffer HTTP sản phẩm.

200 có thể chứa terminal snapshot với trạng thái đúng và `status_usable=false`. Resource stale giữ quan sát cùng tuổi và unusable. Snapshot stale trả 503 với snapshot null. Các token được adapter tạo là `runtime_unavailable`, `snapshot_stale`, `clock_unavailable`, `upstream_invalid`, `response_limit`, `internal_error`, `shutting_down`. Poll failure hoặc projection không đủ admission được che thành unavailable tổng quát, getter kiểm lại tuổi/clock riêng.

JSONL Runtime lab v1 của đợt trước giữ nguyên. API dùng version/schema riêng và dữ liệu transient, không có migration persistent. IPC wire/public Runtime interface được dùng lại nguyên trạng. Provenance hiện được validator giới hạn ở lab mô phỏng.

## Harness HTTP và giao diện

[http_lab.py](../../tests/pl10/http_lab.py) là test bridge Python, bind cứng `127.0.0.1` và cổng được OS cấp. Nó gọi executable C++ [capabilities_lab](../../tests/pl10/capabilities_lab.cpp) qua pipe. Một pipe worker serialize các lệnh `read`, mailbox tối đa 4, deadline 500 ms. Pipe lỗi được giữ failed để không ghép reply muộn với request tiếp theo. Handler giới hạn 4 response active và 2 request/giây mỗi token, burst 2. Các lớp này có lifecycle/close trong fixture và không có install rule.

Endpoint lab là `GET /api/v1/hardware/capabilities`. Harness dùng cookie `sbk_pl10_lab` với random token do fixture cấp trong bộ nhớ, mapping sang quyền đọc true/false. Thiếu token trả 401, thiếu quyền trả 403. GET có query/body trả 400, method khác GET trả 405, quá rate/admission trả 429. Kết quả reader trả 200/503, pipe deadline trả 504. Response API có no-store, JSON và không cấp wildcard CORS. Access logging tắt để giữ token/request khỏi log.

## Thời hạn đăng nhập Manager HTTPS

`POST /api/v1/auth/session` có ngân sách monotonic 3 giây từ khi gửi yêu
cầu vào hàng chờ đến khi hoàn tất kiểm PBKDF2-HMAC-SHA256 600.000 vòng và
trước khi cấp phiên. Quá hạn trả HTTP 504 `request_deadline` và không cấp
cookie. Giới hạn worker, rate, TLS, role và cookie giữ nguyên. Đăng xuất
giữ 2 giây và đường đọc giữ 500 ms. Cấu hình và dữ liệu tài khoản hiện có
dùng được trực tiếp. [Checkpoint RL10](rl10-ota-transfer-interruption-plan.md#sửa-thời-hạn-đăng-nhập-web-t04).

Test session trong `http_lab.py` chỉ phục vụ fixture loopback. Đợt PL10 tiếp theo
đã có [executable Drogon/HTTPS](pl10-manager-https.md), login/logout,
expiry/role thực, bounded admission và route public preload. Target/production
còn các gate riêng; không đổi wire IPC hoặc owner persistent.

Trong [Web demo](../../web_ui/web.html), chọn **Cổng truyền thông → Runtime trực tuyến** để fetch cùng origin. Tab **Nhập bản chụp** tiếp tục nhận JSONL v1. Hai nguồn dùng chung danh sách/tab/chi tiết. Fetch có AbortController 500 ms, một request đang chờ và khoảng chờ 1 giây giữa các lần. Response stream đọc với trần 256 KiB. Parser kiểm schema, ID/enum và metadata số/hex trước tạo model.

UI cộng elapsed từ đầu fetch bằng performance clock vào tuổi server, kiểm lại định kỳ 250 ms khi đang xem trực tuyến. Snapshot hết hạn xóa current, resource hết tuổi hiện dữ liệu cũ. Mất quyền/IPC/parse/timeout hiển thị chưa có dữ liệu. Rời trang hoặc về import/map hủy fetch và timer, generation của request ngăn reply muộn đổi lại nguồn đang xem. Source nhập tệp giữ nhãn mô phỏng tại lúc khởi động.

## Build và kiểm native

Từ root repo trên Linux, dùng build tree riêng. Khi dùng rootfs Noble trong VMware, bind dependency cache chỉ đọc và đặt đường dẫn host protoc/hash nếu cần dùng bản đã khóa. Recipe môi trường ở [Linux build](linux-build.md).

```sh
cmake -S tests/pl10 -B build/pl10-native -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build/pl10-native --parallel 2 --target \
  sbk-edge-hardware-capabilities-tests sbk-edge-hardware-capabilities-lab sbk-edge-ipc-lab
ctest --test-dir build/pl10-native \
  -R '^(pl10-capabilities-unit|manager-hardware-capabilities-process)$' \
  --output-on-failure --no-tests=error
```

Dùng đúng filter trên vì superproject còn nhìn thấy các test kế thừa của repo. Test executable mới gồm fixture snapshot từ loader/mock/registry hiện có, các ca age/overflow/enum/nullable/cap, clock fault ở getter và read/stop đồng thời. Process fixture thật chạy ba profile standard 1/1, 2/2, 3/4 và profile low-memory 2/2, kiểm HTTP quyền/expiry fixture/rate/no-view cùng IPC stop/restart.

[Browser test](../../tests/pl10/capabilities_browser_test.py) nhận reader binary, Runtime IPC lab binary, source root, thư mục JSONL fixture có thể đọc bởi Firefox và URL geckodriver loopback. Nó kiểm auth, inventory, detail, mất IPC và quay lại import JSONL cho cả ba profile. Test khởi tạo credential tạm trong thư mục riêng và dọn sau khi đóng các process.

Kết quả API lab CP1 tại [bằng chứng native](../../build/evidence/pl10-api-native-vmware-20261207/report.md).
Đợt tích hợp HTTPS ghi riêng ở [biên bản phần mềm PL10](pl10-software-native.md).
Benchmark target 256 MiB và board/HIL còn cần nghiệm thu tương ứng; PL10 tổng
thể còn mở theo roadmap.
