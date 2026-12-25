# PL10 — Manager HTTPS và quyền đọc capabilities

Phạm vi phần mềm ngày 10/12/2026: executable Drogon `sbk-edge-manager-web`,
đăng nhập/đăng xuất, quyền `hardware.read`, adapter Runtime IPC và Web hiện có.
Listener mặc định bind `127.0.0.1`, chỉ HTTPS TLS >=1.2. Chế độ LAN
opt-in bind theo một interface và địa chỉ IPv4 cụ thể. PL10 không mở transport thiết bị
hoặc cấp quyền control. Extension OTA của RL10 trong cùng executable vẫn
opt-in và có nghiệm thu riêng.

MX05 CP2b có extension LAB riêng cho API xem cảnh báo và ACK. Manager
giữ cảnh báo trong RAM, PL10 cung cấp HTTPS và quyền phiên.
[Contract MX05 CP2b](../architecture/mx05-pl10-web-lab.md).

PL10 cũng đọc trạng thái cổng Linux qua Manager HTTPS v2 khi chọn nguồn
P3. Mục **Linux · lab VMware** dùng carrier của veth và metadata PTY.
[Cấu hình, quyền và kết quả P3](p3-linux-ports-vmware.md).

Mục **Ethernet · Runtime production** dùng GET
`/api/v3/hardware/capabilities` khi `runtime.capabilities_source` là
`"production_runtime"`. Nguồn này yêu cầu Unix IPC minor 3 cùng
`production.ports.read` và `snapshot.full`. Manager tiếp tục chỉ bind
loopback HTTPS ở đợt VMware. API v1, API v2 và JSONL vẫn phục vụ các chế
độ tương ứng. [Schema v3](../../schemas/api/hardware-capabilities-v3.schema.json)
· [Runtime production IPC](runtime-core-variants.md#6-ipc-trạng-thái-cổng-production).

Trên Ubuntu VMware, Manager khác UID Runtime vẫn đọc được v3 khi cùng
nhóm IPC, dùng đúng khóa CURVE và pin chứng thực Runtime. Firefox xác
minh CA trên loopback. Khi Runtime mất, giao diện bỏ trạng thái cũ và
hiển thị lại khi có epoch mới. Khi Manager restart, cookie phiên cũ
bị từ chối. [Kiểm thử hai UID](runtime-core-variants.md#kiểm-thử-hai-uid-trên-vmware).

Mỗi hàng Ethernet phân biệt admin up, carrier và danh tính binding đã
xác minh. Cổng optional chưa có tài nguyên hoặc RS485 chưa hỗ trợ hiển
thị unavailable với reason. Metadata cổng hết 600 ms bị ẩn, snapshot
hết 1 giây trả 503. Manager xóa mẫu khi Runtime trả unavailable; khi
kết nối im lặng, mẫu đang giữ tiếp tục già đi theo monotonic clock.
V3 giữ quyền đọc phiên, `Cache-Control: no-store`, deadline và trần
response 32/128 KiB. Payload chỉ có ID logic và trạng thái phần mềm.

## Truy cập bằng IP LAN của board

Horus phục vụ HTTPS và kết nối Runtime qua IPC. Trình duyệt chạy trên
máy tính cùng mạng quản trị, mở
`https://<IP-LAN-của-Horus>:8443/web.html#gw-ports-horus`. Trên bản có
hỗ trợ LAN, thêm `lan` vào cấu hình startup version 1. Ví dụ dưới đây
là phần cần ghép vào cấu hình hiện có. Điền tên interface đã được gán
vai trò LAN quản trị và IPv4 từ cấu hình công trình.

```json
{
  "listen_port": 8443,
  "origin": "https://192.0.2.1:8443",
  "lan": {"interface": "lan0", "address": "192.0.2.1"}
}
```

Manager xác minh IPv4 unicast đã gán trên interface đang UP và ghim
listener vào interface đó bằng `SO_BINDTODEVICE` trước `listen()`.
Lỗi cấu hình, thiếu IP SAN đúng địa chỉ hoặc lỗi ghim socket làm
dịch vụ dừng. Origin phải khớp IP và cổng. Cổng HTTPS mặc định 443
dùng origin không có hậu tố cổng. Khi có `lan`, loader từ chối các
extension MX05 và OTA. Bỏ `lan` để quay lại loopback với origin
tương ứng. Runtime IPC, quyền Web và dữ liệu persistent giữ nguyên.

Trong cấu hình mạng đích, chủ sở hữu firewall cho phép đúng interface,
subnet quản trị, IP LAN đích và cổng HTTPS. Mẫu rule nftables với địa
chỉ ví dụ là `iifname "lan0" ip saddr 192.0.2.0/24 ip daddr 192.0.2.1
tcp dport 8443 accept`. Manager không chỉnh firewall. Dùng IP ổn định
và CA được máy tính tin cậy. Khi IP đổi, đồng bộ cấu hình, rule và IP
SAN, rồi restart Manager. Bản bench đã phát hành trước đợt này vẫn
dùng loopback. Kiểm và cài bản mới trên board theo đợt riêng.
[Checklist Horus](../boards/sbk-edge-horus/compact-ab.md#pl10-trên-cùng-board).

Ngày 15/12/2026, bài `pl10-https-lan-process` đã chạy native trên
Ubuntu VMware với Firefox qua IPv4 LAN, API v4 và một đường WAN riêng.
Đạt TLS/IP SAN, phân quyền, kiểm Origin cho đăng nhập/đăng xuất, đổi
carrier, 503 và đọc lại epoch mới. WAN được kiểm trên cả địa chỉ WAN
và đường route tới IPv4 LAN. Hồi quy loopback v1 đạt 7/7 nhóm và
WebSession/WebBoundary đạt 10/10. [Kết quả VMware](../../build/evidence/pl10-https-lan-vmware-20261215-r1/report.md).

## Build và dependency

```sh
cmake -S tests/pl10 -B build/pl10 -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DSBK_EDGE_ENABLE_MANAGER_WEB=ON
cmake --build build/pl10 --parallel 1 --target sbk-edge-manager-web \
  sbk-edge-ipc-lab sbk-edge-web-session-tests sbk-edge-web-shutdown-tests \
  sbk-edge-hardware-capabilities-tests sbk-edge-hardware-capabilities-lab
ctest --test-dir build/pl10 --output-on-failure \
  -R '^(pl10-capabilities-unit|manager-hardware-capabilities-process|pl10-web-session-unit|pl10-web-provisioning|pl10-https-auth-process|pl10-trantor-shutdown)$'
```

Không chạy CTest không filter trong superproject này vì graph còn nhận các test
của repo. Root option mặc định OFF; bật ON cũng build/install target ManagerWeb
từ root. Cần Linux, C++20, OpenSSL >=3.0 SSL/Crypto, zlib và uuid dev.
Drogon 1.9.14, Trantor theo commit submodule, JsonCpp 1.9.6 khóa commit/archive
SHA-256 trong `dependencies.lock.json`. Upstream test/example/ORM/YAML/Brotli/ctl
bị tắt trong cấu hình leaf.

Trantor có [backport lifecycle](pl10-tsan-closeout.md) cho race quit/destructor
được phát hiện khi chạy HTTPS dưới TSan. Archive/commit gốc giữ pin; dependency
lock pin thêm manifest và patch SHA. Build cần công cụ `patch`, áp dụng vào
source copy riêng, kiểm hash trước/sau, kể cả khi dùng FetchContent source
override. Không sửa cache dùng chung. Phải rebuild framework/consumer cùng
header đã patch vì private layout EventLoop đổi; không đổi HTTP/IPC contract.

## Provision và chạy

[Schema cấu hình](../../schemas/manager-web-v1.schema.json),
[schema tài khoản](../../schemas/web-users-v1.schema.json) và
[OpenAPI](../../schemas/api/manager-web-v1.openapi.json) mô tả interface.
Config/account là đầu vào startup riêng, không có GET/export tài khoản.

1. Tạo thư mục do UID chạy service sở hữu, mode 0700. Provision bằng
   `python3 tools/provision-web-users.py --output /absolute/private/users.json
   --account reader:viewer`. Công cụ hỏi mật khẩu trong terminal, không nhận
   mật khẩu qua argument, từ chối ghi đè. Mật khẩu 12..128 byte UTF-8.
2. Cấp chain PEM có SAN đúng hostname/IP của origin, còn hiệu lực; key PEM
   không mã hóa cho service đọc. Cert mode 0644, key 0600, parent 0700 riêng.
   Client phải tin CA. Lab dùng CA riêng trong profile test, giữ TLS verify.
3. Chuẩn bị config JSON 0600 theo ví dụ, sửa path/port cho môi trường đã
   provision. Trang HTML 0644 được preload, cap1 MiB. Khóa CURVE Runtime phải
   được ACL cấp đúng principal query của Manager.
4. Chạy `sbk-edge-manager-web --config /absolute/private/service.json` bằng UID
   đó, mở đúng origin. Event `starting` chưa xác nhận listener sẵn sàng;
   readiness dùng HTTPS probe có kiểm certificate.

```json
{
  "schema_version": 1,
  "listen_port": 8443,
  "origin": "https://localhost:8443",
  "tls_cert_file": "/srv/sbk-web/tls.pem",
  "tls_key_file": "/srv/sbk-web/tls.key",
  "auth_file": "/srv/sbk-web/users.json",
  "web_file": "/srv/sbk-web/web.html",
  "session_ttl_seconds": 900,
  "session_idle_seconds": 300,
  "runtime": {
    "endpoint_directory": "/srv/sbk-ipc",
    "secret_key_file": "/srv/sbk-keys/manager.secret",
    "public_key_file": "/srv/sbk-keys/manager.public",
    "server_key_file": "/srv/sbk-keys/server.public",
    "resource_profile": "standard"
  }
}
```

Service kiểm descriptor-walk của parent, owner/mode, regular file và final
`O_NOFOLLOW`, cap byte trước khi dùng; chặn path chứa NUL và file đặc biệt.
Config/account <=16 KiB, cert/key <=64 KiB.
JSON trùng khóa hoặc nesting >16 bị từ chối. Số config phải có biểu diễn nguyên
không dấu; float/exponent, bool, overflow/version sai bị chặn. Schema dùng
integer toán học nên backend còn siết biểu diễn. Origin phải khớp port;
idle <= TTL. TLS kiểm cặp key/cert và validity trước listen, pin descriptor
tới khi app dừng. Lỗi startup chỉ ghi stage cố định, không path/input/secret.
Certificate và tài khoản không hot reload.

## Phiên, quyền và giới hạn

Tối đa 16 tài khoản immutable, ID/salt không trùng. PBKDF2-HMAC-SHA256 600.000
vòng, salt ngẫu nhiên 16 byte, hash32 byte và so sánh constant-time. Username
hợp lệ không tồn tại vẫn chạy KDF; disabled trả cùng 401. Viewer/operator/admin
được đọc; restricted đăng nhập được nhưng đọc nhận403. Không lấy role từ
request/header. Quyền OTA riêng không suy từ quyền đọc PL10.

POST `/api/v1/auth/session` nhận đúng username/password; login mới thay phiên
cũ của account. Token256 bit ngẫu nhiên chỉ gửi qua cookie `__Host-sbk_session`,
Secure, HttpOnly, SameSite=Strict, Path=/, không Domain. Server chỉ giữ digest,
tối đa16 phiên trong bộ nhớ. TTL2..900s, idle1..TTL dùng steady clock; GET được
chấp nhận mới làm mới idle. DELETE xóa phiên và cookie, yêu cầu exact Origin,
không body/query. Restart làm mất mọi phiên. Đổi role/disable/account/cert cần
restart; chưa có quản trị account, revoke từ xa, persistent session hoặc SSO.

Hai worker, bốn việc kể cả đang chạy; KDF/IPC không chạy trong event loop
hoặc state lock. Login rate chung1/s burst4; đọc theo phiên2/s burst2.
Đầy queue/rate trả429 và Retry-After=1. Deadline gồm chờ queue: login3s,
logout2s, capabilities500ms. KDF hữu hạn không hủy giữa chừng, kiểm deadline
trước/sau. Tạo thread dở phải stop/join trước rethrow. Stop đóng admission,
drain việc đã nhận, stop reader rồi quit; destructor giữ thành viên sống tới
khi worker join. Không thực hiện I/O chậm dưới session lock.

Framework: 1 IO thread,32 connection/8 mỗi IP, idle5s, body4096 byte (login
thêm cap2048), keepalive32, pipeline một request đang xử lý theo semantics
Drogon đã pin. Đây không phải quota RSS256MiB của toàn process.

## Route và dữ liệu

Chỉ `/` và `/web.html` trả trang public preload. Không phục vụ file từ cwd:
file types rỗng, implicit directory index tắt, fallback404. Regression đặt
config/account/key, txt, symlink HTML và index trong cwd.
HTML có CSP chặn script/style/font bên ngoài, frame, base và form navigation;
giữ inline handlers/styles của demo, fetch same-origin. Chart/font CDN trong
file demo bị chặn khi service phục vụ; dùng font fallback và UI không cần
Chart. Web sản phẩm còn cần tách inline script để dùng nonce/hash CSP.

GET `/api/v1/hardware/capabilities` kiểm phiên lúc admission và thực thi;
chỉ GET, không body/query. Reader theo [projection contract](pl10-capabilities-web-api.md):
immutable identity/generation/revision/sequence và tuổi thực, không reseal stale
thành current, không expose selector/path/key. Response app có no-store,
nosniff/no-referrer; không cấp CORS. Lỗi app có envelope unavailable,
snapshot=null; framework có thể dùng body riêng khi từ chối malformed HTTP
hoặc body vượt cap. Không áp HSTS cho toàn localhost.

Web giữ JSONL import v1 và HTTPS online. Mất phiên/logout/IPC xóa live data.
Password được xóa khỏi form lúc submit/đóng; token HttpOnly không vào
localStorage/JSON/export. Không đổi IPC wire hoặc interface Runtime.

## Kiểm chứng và giới hạn

Kết quả cuối, source/dependency/binary hash, baseline composition và cleanup ở
[biên bản native](pl10-software-native.md). Chỉ công bố ca đã chạy ở đó.
Worktree có nhiều scope khác; PL10 dùng source riêng và baseline ngoài PL10,
không suy rằng OTA/OP02 mới đã qua test. Native low-memory kiểm contract,
không chứng minh RSS/timing board.

PL10 tổng còn tích hợp zone LAN/target với identity/CA/time/service hardening,
cross-build ABI và profile matrix trên board/driver thật, HIL. Không đóng gate
đó bằng Firefox hoặc host mock.

## Nguồn đọc cổng Horus

Manager chọn `runtime.capabilities_source=production_uart` để yêu cầu
IPC minor 4. GET `/api/v4/hardware/capabilities` dùng cùng phiên,
quyền hardware.read, giới hạn 500 ms và `Cache-Control: no-store`.
`node_present` là `true` khi còn mới và xác minh được metadata,
`false` khi quan sát còn mới báo thiếu node, và `null` khi chưa xác
minh, quá hạn hoặc là cổng Ethernet. RS485 giữ `admin_up=null` và
`carrier=unknown`. Snapshot lỗi/hết hạn trả 503. Web tại
`#gw-ports-horus` hiển thị ID và tuổi cùng trạng thái nguồn, rồi đợi
snapshot với epoch mới khi Runtime restart. [Schema v4](../../schemas/api/hardware-capabilities-v4.schema.json) ·
[Mẫu cấu hình và cách chạy](../../board_profiles/sbk-edge-horus/README.md).
