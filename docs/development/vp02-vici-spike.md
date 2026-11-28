# VP02.3A — Spike VICI và XFRM

Ngày 27/11/2026. Guest Ubuntu x86_64 chạy QEMU/KVM, kernel `6.8.0-147-generic` và strongSwan `5.9.13-2ubuntu4.24.04.5`. Spike dùng hai peer, một CHILD SA và thiết lập XFRM của VP01. Chạy trên host Ubuntu x86_64 đã có cache VP01 bằng `bash tools/qemu/run-vp01-smoke.sh vici`. [Môi trường VP01](vp01-ipsec-lab-plan.md#5-smoke-test-trong-guest-x86_64) · [Fixture spike](../../tests/integration/ipsec_vp02_vici.sh).

## Kết quả đã kiểm

| Phép kiểm | Kết quả |
| --- | --- |
| Quyền socket | `charon.vici` thuộc root/root, mode `0770`, dưới thư mục mode `0700`. Root đọc `get-conns` thành công. UID 65534 kết nối đường dẫn socket trong guest nhận `EACCES`. |
| Readback cấu hình | `get-conns` xác nhận tên riêng nạp qua VICI. `list-conns` trả endpoint, identity, authentication class, selector và một số tham số lifecycle. Đổi mỗi IKE proposal từ AES-256-GCM sang AES-128-GCM và nạp lại cùng tên vẫn cho cùng raw readback từng byte. |
| Unload | `unload-conn` trả success và `get-conns` hết tên đã unload, trong khi CHILD SA cùng hai ESP state vẫn còn. `terminate` riêng thu hồi SA. |
| Readback dataplane | `list-sas` có IKE/CHILD ID, trạng thái, peer identity, selector, hai SPI và hai XFRM if_id. Đã đối chiếu SPI và if_id của hai ESP state bằng `ip xfrm state list nokeys`, cùng policy và route protected/underlay. |
| Timeout | Chặn UDP IKE trong namespace hub. `swanctl --initiate --timeout 1 --raw` trả body `success=no` nhưng process exit `0`. IKE vẫn `CONNECTING` và chưa có ESP state. Sau khi bỏ chặn, lần initiate đã gửi trước đó tự cài CHILD SA mà fixture không gọi initiate lần thứ hai. |
| Restart | Stream VICI cũ nhận EOF. Path socket cũ còn tồn tại và trả `ECONNREFUSED`. Guest chỉ xóa pathname socket riêng sau khi đợi đúng tiến trình cũ thoát. Daemon mới báo inventory và SA rỗng. Load lại kết nối và initiate phục hồi ping. IKE `uniqueid=1` xuất hiện ở cả daemon đầu và daemon mới với SPI khác nhau. |

Fixture và guest trả exit 0, snapshot mạng chung trong guest khớp trước/sau. Lượt ban đầu dừng vì kỳ vọng pathname tự biến mất. Lượt đạt phân biệt EOF, pathname stale và một lần kết nối thực sự tới daemon mới. Log và manifest 34 đầu vào nằm ở `build/evidence/vp02-vici/20261127T031519Z-428/`.

VICI command response và event stream có semantics riêng. `list-conns` là readback từng phần, `unload-conn` là thay đổi định nghĩa, còn timeout của `swanctl` là hết thời gian đợi. [VICI strongSwan 5.9.13](https://raw.githubusercontent.com/strongswan/strongswan/5.9.13/src/libcharon/plugins/vici/README.md) · [Phép initiate](https://docs.strongswan.org/docs/5.9/swanctl/swanctlInitiate.html) · [Phép terminate](https://docs.strongswan.org/docs/5.9/swanctl/swanctlTerminate.html).

## Lựa chọn client cho adapter

Đề xuất `davici` v1.7 làm ứng viên tích hợp Linux. Client C bất đồng bộ phù hợp worker điều phối và có license LGPL-2.1. Native WSL đã build từ upstream tag `v1.7`, commit `c8f55cc8df7d2333422dc9233b30bd0eb9917883`, đạt **10/10** upstream test. Shared library có SONAME `libdavici.so.0` và khai báo duy nhất dependency động trực tiếp `libc.so.6` trên build đã kiểm. Spike giao tiếp với `charon` qua `swanctl` và probe UNIX socket, còn smoke `davici` ↔ `charon` trong guest là đầu ra của VP02.3B.2. [API davici](https://github.com/strongswan/davici) · [Commit v1.7](https://github.com/strongswan/davici/commit/c8f55cc8df7d2333422dc9233b30bd0eb9917883).

APT trong guest không báo candidate cho `libdavici-dev` hoặc `libdavici1`. Tag v1.7 có chữ ký nhưng GPG trả `NO_PUBKEY` với fingerprint `497D87FD0D987EF35A1C318FC5E306A6E81CB21D`. Bản tar 1.4 ở kho strongSwan cũng dùng khóa đó. Build lab đối chiếu exact tag và commit từ upstream HTTPS. Kết quả kiểm nguồn, chữ ký, ABI và upstream test ở `build/evidence/vp02-vici-dependency/`. Chốt nguồn build, license notices và ABI target trong phạm vi packaging. [Kho bản phát hành davici](https://download.strongswan.org/davici/).

## VP02.3B — Kế hoạch adapter Linux

1. **VP02.3B.1 — Lifecycle và test fake.** Thêm interface và lifecycle IPsec nội bộ ở `apps/net-agent/` và header tương ứng dưới `include/sbk_edge/net_agent/`, nối admission trong `network_apply.cpp` và `network_participant.cpp`, thêm target source qua CMake và ca hồi quy ở `tests/unit/net_agent/`. Dùng một executor sở hữu transaction. Mỗi lần reconcile giữ full desired version, phiên Manager, socket epoch và deadline monotonic. Khi mất xác minh hoặc hết hạn, đóng quyền VPN, hủy chờ tại client, đánh dấu kết quả lệnh chưa rõ và đọc lại trước lần thử tiếp theo. Chỉ phát `applied` khi các ranh giới commit/readback đúng revision. CP1 kiểm fake backend với lỗi load, SA tới muộn sau timeout, epoch cũ tái sử dụng ID, sai SPI/route và hủy trong khi chờ receipt. Giữ reader/wire hiện có của VP02.2.
2. **VP02.3B.2 — VICI/XFRM trong guest.** Đưa client C vào leaf Linux bằng source pin và dependency khai báo rõ trong CMake. Chạy smoke `davici` ↔ `charon` trên guest trước khi nối lifecycle thật. Thêm XFRM link/route và metadata SA/policy ở `platform/linux/`. Tích hợp `linux_network_backend.cpp` và firewall backend hiện có để áp guard, XFRM và policy trong một executor. Mỗi socket có tối đa một command đang chờ. Nếu mất response, tạo epoch mới và reconcile có giới hạn. Dùng load ACK, tên connection do agent sở hữu và fingerprint cấu hình gắn với session. Kết hợp `list-conns` với `list-sas` và kernel readback, kết thúc SA bằng đúng ID trong epoch đang sở hữu. Scope chỉ thực thi trong lab, chỉ dùng metadata XFRM đã loại khóa.

VP02.3B.1 đã đạt CP1 với backend giả. VP02.3B.2 đã pin `davici` và đạt smoke với `charon` trong guest. Backend Linux đã áp cấu hình WAN/LAN tĩnh, route và XFRM, mở ACL cho probe được phép, rút quyền khi route mất và dọn khi tắt tunnel. QEMU dùng fixture cấp receipt để tách phần adapter khỏi recovery của Manager. [Checkpoint VP02.3B.2](vp02-ipsec-integration-plan.md#10-kết-quả-vp023b2-ngày-27112026).
