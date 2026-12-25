# Horus R1 · gói bench PL10

Gói staging chạy hai executable ARM64 với userspace
`horus-r1-headless-05` và kernel Linux 6.1.118 R1. Kiểm
`uname -m`, `uname -r`, `/etc/sbk-edge/image-release.json` và
`sha256sum -c SHA256SUMS` trước khi chạy. Dùng một thư mục staging có
quyền thực thi cho UID thường, ví dụ `/data/horus-pl10-current`.
Nếu board có dịch vụ PL10, dùng cổng bench và endpoint riêng.

## Định danh cổng

Sao chép ba tệp `*.example.json` sang thư mục cấu hình riêng của tài
khoản test. Lưu `hardware.json`, `runtime-ipc.json` và
`manager-web.json` dưới `/data/horus-pl10-private`. Xác nhận revision
carrier, tháo/cắm từng RJ45 rồi đọc `ip -j link show` để điền hai MAC
đúng jack. Điền từng node UART thật theo mapping đã đo, ví dụ
`/dev/ttyS2` chỉ khi đã đối chiếu. Đọc `stat`,
`/sys/class/tty/<tty>/dev` và `readlink -f /sys/class/tty/<tty>/device`
để đối chiếu node ký tự, số major/minor và parent thiết bị.
`rts_active_high` trong mẫu phải điền theo cấu hình cổng đã xác minh.
ID logic giữ ổn định khi đổi selector. Endpoint Web báo metadata và
carrier. Pin DE/RE, baud, dữ liệu Modbus và điện áp thuộc phép thử PL02.

## Cấp đầu vào riêng cho một lượt bench

Giữ cấu hình và credentials thuộc UID chạy test. Đặt thư mục private,
`rpc` và `keys` mode 0700 cho bench cùng UID. Đặt config, file users,
khóa CURVE và TLS private key mode 0600. Gói dùng hai cặp CURVE Z85, mỗi
file đúng 40 byte. Trên máy provisioning có PyZMQ, tạo mới dưới thư mục
`keys` thuộc quyền người cấp phép. Chuyển từng file đã cấp quyền sang
đường dẫn cấu hình dự kiến.

```sh
umask 077
python3 - /absolute/private/keys <<'PY'
from pathlib import Path
import sys
import zmq

directory = Path(sys.argv[1])
for name in ("runtime", "manager"):
    public, private = zmq.curve_keypair()
    for suffix, value in (("public", public), ("secret", private)):
        with (directory / f"{name}.{suffix}").open("xb") as output:
            output.write(value)
PY
```

Đặt TLS cert/key đã cấp với SAN `localhost` và chain tin cậy bên trình
duyệt. Dùng công cụ `tools/provision-web-users.py` từ repo trên máy
provisioning để tạo một `viewer` và một `restricted`, rồi chuyển file
users riêng sang board. Tài liệu HTTPS trong repo hướng dẫn định dạng
và ACL. Nếu đổi staging path, sửa `web_file` thành đường dẫn thực,
file HTML 0644. Nếu dùng UID/gid khác nhau, xác minh quyền thư mục,
khóa và endpoint trên board trước khi đưa vào sử dụng.

## Chạy, xác minh và quay lui

Mở hai console thuộc UID bench, giữ foreground để thu log và gửi
SIGTERM khi xong.

```sh
/data/horus-pl10-current/bin/sbk-edge-runtime-production \
  --hardware-config /data/horus-pl10-private/hardware.json \
  --ipc-config /data/horus-pl10-private/runtime-ipc.json

/data/horus-pl10-current/bin/sbk-edge-manager-web \
  --config /data/horus-pl10-private/manager-web.json
```

Bản bench đã phát hành dùng HTTPS loopback để kiểm API cục bộ. Khi
chuẩn bị bản hỗ trợ LAN, điền `lan.interface` và `lan.address`, đổi
`origin`, dùng chứng chỉ có IP SAN và cấu hình firewall ở LAN quản trị.
Horus chạy server. Trên máy tính cùng mạng quản trị, mở
`https://<IP-LAN-của-Horus>:8443/web.html#gw-ports-horus`, rồi
kiểm chưa đăng nhập và restricted bị chặn. Với viewer, đổi carrier,
mở chi tiết UART rồi kiểm mất nguồn và đọc lại sau restart Runtime.
so boot epoch và tuổi với log hoặc GET `/api/v4/hardware/capabilities`.
[Cấu hình HTTPS LAN](../../docs/development/pl10-manager-https.md#truy-cập-bằng-ip-lan-của-board).

Khi kết thúc, lưu log đã bỏ dữ liệu xác thực. Dừng Manager rồi Runtime,
bỏ staging, credentials và cấu hình riêng của lượt test
sau xác minh. Nếu chạy thay bộ staging cũ, dừng gói bench và khởi động
bản trước với cấu hình tương ứng. Các executable chạy trực tiếp nên
quy trình này không cần thay firmware, layout hay cấu hình service ở
boot.
