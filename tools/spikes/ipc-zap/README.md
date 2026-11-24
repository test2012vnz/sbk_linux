# G0.3.2A CURVE/ZAP spike

Thí nghiệm auth Linux độc lập đã được duyệt ngày 24/11/2026. Dùng stable ZeroMQ C API với C++20, chưa có cppzmq/Protobuf hoặc tích hợp Runtime. [Báo cáo CP1](../../../docs/releases/g0.3.2a-zap-spike-native.md) và [kế hoạch](../../../docs/development/g0.3.2a-zap-spike-plan.md) ghi phạm vi, pin, kết quả và gate còn thiếu.

## Build và focused test

Chạy từ root repository trên Linux/WSL, cần C/C++ compiler, CMake ≥3.25, Ninja, Python 3, Autoconf/Automake/Libtool, make và pkg-config:

```sh
cmake -S tools/spikes/ipc-zap -B build/ipc-zap-spike -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/ipc-zap-spike --parallel 2
ctest --test-dir build/ipc-zap-spike --output-on-failure -R '^ipc-zap-focused$'
build/ipc-zap-spike/sbk-edge-ipc-zap-spike --info
```

Target đọc cùng `dependencies.lock.json`, xác minh SHA-256 trước extract/build. Archive cache tùy chọn ở `.cache/dependencies/<name>-<version>.tar.gz`; nếu không có thì tải immutable URL trong lock. libsodium Git snapshot chạy `autogen.sh -sb` để không tải thêm config.guess/config.sub; configure static với `--disable-opt`, không tự bật `-march=native`. Hai dependency được build/install trong `build/ipc-zap-spike/private/`, không cài runtime library hệ thống. libzmq bật CURVE và libsodium static, tắt draft/shared/upstream tests/perf. Root CMake không include spike; không có install rule cho executable này.

CTest có một group Z01–Z08, JSON ở `build/ipc-zap-spike/spike-results.json`. Có thể chọn nơi ghi evidence:

```sh
python3 tests/integration/ipc_zap_spike_test.py \
  build/ipc-zap-spike/sbk-edge-ipc-zap-spike \
  --output build/evidence/g0.3.2a-zap-spike/focused-results.json
```

Không cần chạy matrix toàn repo khi chỉ thay spike. CP1 hiện tại đã chạy group ở UID 0 và UID/GID 65534; kết quả host không suy thành CI/QEMU/board/HIL pass.

## Ownership và lifecycle

Harness tạo directory tạm 0700, sinh ba key pair server/allowed/unknown bằng C API, file 0600; không giữ private key sau fixture hoặc ghi key lên argv/log/evidence. Mỗi PUB server và SUB client là một process riêng; server có một context, main thread giữ PUB/monitor, ZAP thread giữ REP trong cùng context. Allowlist là key `allowed`, domain `sbk-edge.runtime.read.v1.status`, principal thử `reader-a`.

ZAP readiness được xác nhận trước bind PUB. Shutdown giữ REP bound, gọi close PUB, chờ monitor **ZMQ_EVENT_CLOSED** của listening FD trong tối đa 1 s, rồi dừng REP và terminate context. API close trả về chưa đủ làm evidence listener đóng. Reset cũng dùng cùng thứ tự; lỗi setup trước khi listener bind không chờ một CLOSED event chưa từng có. Handler processing catch giữ REP sống trong lúc controller đóng PUB; không unwind REP trước listener.

Policy `error` trả ZAP 500; `stall` giữ REP bound và chưa reply, handshake deadline hết hạn. Payload chỉ là fresh nonce, không chứa dữ liệu thiết bị. Các chế độ `missing`/`zap_missing` cố ý tháo auth khi PUB còn sống để đo hành vi thư viện. Chúng đã cho client ngoài allowlist nhận nonce trên pin này; executable là công cụ thí nghiệm, không deploy làm service.

## Cách xác định kết quả

- Positive control cần monitor handshake thành công, ZAP 200 đúng mechanism/domain và actual fresh nonce delivery. Queue/send thành công riêng lẻ không đủ.
- Negative control cần monitor auth/protocol/handshake failure và không nhận nonce; đồng thời peer hợp lệ nhận dữ liệu trong cùng fixture. Stall ghi handler đã nhận request nhưng không trả reply.
- Raw missing/unbind ghi kết quả thực tế, không coi fail-open của thư viện là test sản phẩm pass. Peer đã xác thực được quan sát riêng với new connection.
- Controller stop ghi timestamp API close, listener CLOSED được quan sát và REP close; publication sau stop phải báo socket đã đóng. Z08 chạy ba cycle, mỗi cycle có positive/negative control, kiểm FD plateau và FD cuối bằng baseline.

Giới hạn của spike: handshake 400 ms để fault test ngắn, PUB SNDHWM=4/SUB RCVHWM=4, payload ≤64 byte; đây không phải cấu hình transport theo contract sản phẩm. Mỗi child tối đa 25 s, harness 80 s, CTest 90 s; output ≤128 KiB/child và trace ≤8192 event, reap child kể cả failure. FD là số mẫu tại checkpoint, chưa là peak liên tục/RSS budget. Không đo 2 MiB encoded ledger, 256 KiB reply, clock namespace/suspend, ROUTER principal metadata, production ACL hoặc live key revocation.
