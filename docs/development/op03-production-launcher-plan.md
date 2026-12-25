# OP03 qua launcher production trên Ubuntu VMware

Phương án đã duyệt. Mục tiêu là chạy Web và ConfigOwner bằng hai UID thực
khác nhau dưới launcher `sbk-edge-supervisor.py`, trong production prefix
native x86_64 chỉ dùng cho VMware. Web tiếp tục dùng mục **Bảo trì → Sao lưu & khôi phục**
qua HTTPS LAN 443. Phục hồi gồm site và chính sách storage, giữ byte và
metadata của `network.json`. Horus nằm ngoài phạm vi đợt này.

## Đầu vào và cách tích hợp

- Dùng profile `--run-production-ports`, giữ ba service `runtime`,
  `manager-config` và `manager-web`. Bổ sung mode opt-in
  `sbk-edge-manager-config --op03-config` với manifest và startup riêng
  do Root bảo vệ. Launcher xác nhận đúng binary, mode, UID/GID, nhóm phụ,
  đường dẫn và các cặp cấu hình trước khi chạy. Production prefix tắt flag
  OP03 vẫn dùng profile hiện có. CP0 chốt tên field và schema. Profile
  OP03 dùng kho metadata hiện hành với `network.json` schema 1, đã seed
  và confirm trên ext4 riêng. Thêm ca từ chối cấu hình mạng schema 2 trong
  composition này. Đường `--config` của WAN/COW và
  `--mx05-config` hiện hành giữ hợp đồng riêng.
- Entry point mới mở cùng `FileConfigStore`, `ConfigOwner` và
  `ConfigBackupServer` bằng UID Manager không capability. Startup root:group
  `0640` cung cấp board ID fixture đã provision, profile và binding. Thư mục
  store do Manager giữ ở `0700`. Khởi động chỉ phục vụ khi đọc được binding
  authoritative và mở được socket. Luồng này dùng lại transaction, reader
  floor, CAS, source-hold và apply gates tự có của ConfigOwner. Phân quyền
  Web trong Manager chỉ cấp đọc, query và ghi restore site/storage. Socket
  OP03 không được cấp quyền save thông thường, reset, apply mạng hoặc confirm.
- Socket nằm trong thư mục riêng do Manager sở hữu, group chỉ giúp Web
  kết nối. Đề nghị dùng lại GID Manager như launcher MX05. Thư mục socket
  `0750`, socket `0660`; lock `0600`. Các thư mục cha từ prefix tin cậy có
  owner và quyền được kiểm. Store và vault là thư mục riêng `0700`, Web
  không đọc được. Launcher đối chiếu UID Web ở cấu hình Manager, UID Manager
  ở cấu hình Web, group và cùng đường socket. Hai đầu kiểm `SO_PEERCRED`.
  Restart Manager chỉ thu socket cũ thuộc đúng UID trong thư mục đã provision,
  dưới lock. Không dùng chung group cho store, Web TLS private key hay file auth.
- Giữ route và quyền admin, cookie, Origin, IP SAN và CA hiện có. Trong
  VMware, để Web bind 443 mà không thêm capability, đặt
  `net.ipv4.ip_unprivileged_port_start=443` chỉ trong namespace LAN/WAN
  cách ly của ca thử. Kiểm namespace khác với VMware host trước khi đặt.
  Đợi Manager ready rồi mở Web. Nếu chỉ Manager restart, giữ PID Web,
  HTTPS và phiên admin. Trong lúc mất IPC, trả trạng thái tạm thời. Khi
  Manager lên lại, ticket RAM cũ hết hiệu lực và tra operation bền theo actor.

## Các mốc kiểm trên VMware

| Mốc | Điều kiện đạt |
| --- | --- |
| CP0 · Tiền kiểm | Dùng layout production đã cài và fixture tách UID của P3/MX05. Xác minh VMware có quyền tạo namespace, chown và chuyển UID/GID thật. Dừng ca split UID nếu môi trường chỉ map được một UID. Kiểm trước UID/GID, root ownership của config, socket dir, ext4, dung lượng scratch và HTTPS LAN 443. |
| CP1 · Cách ly và quyền | Launcher parent/chạy service đúng UID/GID, nhóm phụ và `NoNewPrivs`; hai service không capability. Actor ngoài bị chặn ngay cả khi được đi tới socket để thử `SO_PEERCRED`. Web không đọc/ghi store hoặc thay socket; Manager không đọc khóa TLS/auth của Web. Manifest sai UID, khai group dư, cấu hình symlink, socket sai owner hay hết quyền đọc bị launcher từ chối. Kiểm CA/SAN, WAN, admin, viewer/operator, Origin sai, logout và hết hạn. |
| CP2 · Preview và restore | Firefox dùng CA thử để tải backup, chọn tệp, xem preview, xác nhận rồi tra mã thao tác. Bản sai board/schema/store hoặc network khác bị chặn. So revision, active/confirmed và hash trước/sau preview. Restore hợp lệ chỉ tăng một revision và chỉ đổi site/storage. Kiểm stale CAS, session khác, bấm lặp và query lại đúng actor. Đối chiếu SHA-256 và metadata của `network.json`, IPv4, route, nftables và HTTPS LAN. |
| CP2 · Ghi gián đoạn | Hai bản sao ext4 từ cùng fixture. Đánh dấu trước khi đổi binding và sau khi đồng bộ binding, rồi `SIGKILL` đúng PID Manager dưới launcher. Checkpoint trước commit mở lại bản cũ, báo `operation_unknown` hoặc `not_committed`; checkpoint sau commit mở lại bản mới, trả `saved` cho đúng operation và actor, không tăng revision thêm. Kiểm PID Manager đổi, Web vẫn phục vụ và ticket cũ bị từ chối ở cả hai lượt. |
| CP3 · Hồi quy | Chạy ca chuẩn bằng binary production. Tách log ca fault nếu dùng build fixture gắn hook tại ranh giới DurableFiles. Hook chỉ có trong bản test, dùng giao dịch FileConfigStore thật và launcher thật. Chạy lại OP03 native, HTTPS/Auth PL10, launcher/split UID P3 và MX05 nếu thay chỗ dùng chung. Lưu hash binary, log launcher, UID/capability đã đọc, filesystem, receipt và mức RSS. Dọn fixture sau khi lưu bằng chứng. |

Hai ca fault kiểm gián đoạn tiến trình trên ext4 VMware. Thử mất điện và
nghiệm thu firmware để cho lượt board riêng.

## Phân công và phạm vi file dự kiến

- **PL10** rà và phụ trách manifest, readiness/restart launcher, provision
  tách UID, fixture LAN/Firefox và hồi quy P3/MX05. Điểm xuất phát gồm
  `packaging/service/sbk-edge-supervisor.py`, `production-ports.example.json`,
  `tests/pl10/p3_production_launcher_process.py`, `p3_split_uid_test.py` và
  `mx05_production_launcher_test.py`. Tái dùng topology veth LAN và cách giữ Web
  chạy qua restart Manager từ `mx05_evn_lan_test.py`.
- **Manager** phụ trách mode `--op03-config`, bootstrap kho thử, authority
  giới hạn, socket readiness và ca fault. File dự kiến là
  `apps/manager/production_config_main.cpp`, `config_backup_server.cpp`,
  CMake/schema startup và fixture OP03 bên `tests/pl10/`. Dùng lại UI và
  API hiện có. Giữ schema backup và store hiện hành, không cần migration.

[Biên nhận OP03 Web](../../build/evidence/op03-web-vmware/receipt.md) ·
[Biên nhận launcher và HTTPS LAN của MX05](../../build/evidence/mx05-evn-arm64-vmware/report.md) ·
[Contract Web OP03](op03-web-https-lan.md) ·
[Fixture launcher MX05](../../tests/pl10/mx05_production_launcher_test.py) ·
[Fixture P3 tách UID](../../tests/pl10/p3_split_uid_test.py)
