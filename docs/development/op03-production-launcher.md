# OP03 qua launcher production trên Ubuntu VMware

Build native x86_64 với `SBK_EDGE_BUILD_VARIANT=production`,
`BUILD_TESTING=OFF` và ba cờ `SBK_EDGE_ENABLE_CONFIG_OWNER_PRODUCTION`,
`SBK_EDGE_ENABLE_MANAGER_WEB`, `SBK_EDGE_ENABLE_OP03_PRODUCTION` bật. Cài
các component `Runtime`, `ManagerWeb`, `ProductionConfigOwner` và
`ProductionService` trong cùng prefix. Triển khai và bằng chứng ở đợt này
thuộc phạm vi Ubuntu VMware.

## Cấu hình và quyền

- Thêm `op03: true` vào manifest cổng schema 1 của `--run-production-ports`.
  Thêm một service `manager-config` chạy `sbk-edge-manager-config
  --op03-config /đường-dẫn/startup.json`. Runtime khởi động theo profile
  production hiện hành. Launcher từ chối ghép MX05 hoặc WAN vào profile
  OP03. Cấu hình bỏ `op03` giữ các mode cũ.
- Startup Manager do Root sở hữu, GID Manager đọc với `0640`. Cấu hình
  khai `hardware_config`, `store`, `binding`, `board_id`, `socket`,
  `web_uid` và `schema_version: 1`. Hardware profile cũng là tệp Root
  bảo vệ. Board ID của mỗi fixture được cấp ổn định trước khi seed kho.
  Kho ext4 `0700` thuộc Manager, dùng metadata ConfigOwner hiện hành,
  có binding và confirmed hợp lệ với network schema 1. [Schema startup](../../schemas/op03-launcher-v1.schema.json).
- Web giữ config `op03.socket` và `op03.manager_uid`. Launcher đối chiếu
  hai đầu và chỉ cho Web mang thêm GID Runtime và GID Manager. Socket dir
  `0750`, socket `0660`, lock `0600`. Web đi vào socket và UID hai đầu xác
  minh bằng `SO_PEERCRED`. Web không có đường filesystem tới store.
  Authority Web của Manager chỉ nhận read, query và `save` đánh dấu restore
  site/storage. ConfigOwner kiểm lại byte và metadata mạng trên worker.
- Manager chạy non-root với `NoNewPrivs`, không capability. Web cũng
  không capability. Fixture đặt `ip_unprivileged_port_start=443` trong
  namespace mạng thử sau khi xác minh namespace cách ly. Web vẫn kiểm
  admin, cookie, Origin và bind LAN bằng IP SAN/CA như contract hiện có.

## Khởi động, phục hồi và kiểm thử

Launcher bắt đầu Web khi Runtime và Manager báo sẵn sàng. Nếu Manager
thoát, launcher khởi động lại Manager với cùng store. Web giữ PID và
phiên. Preview RAM cũ hết hiệu lực sau restart. Tra kết quả theo mã
operation và tài khoản đã gửi. `saved` biểu thị revision đã lưu. Active
và confirmed có thể khác nhau cho tới khi luồng apply hiện hành xác nhận.

Fixture `tests/pl10/op03_production_launcher_test.py` nhận bốn đường dẫn
gồm prefix production, prefix fault, source và ext4 scratch. Fixture chạy
root trong user/network namespace riêng với nhiều UID/GID được map bằng
`newuidmap` và `newgidmap`. `P3_OUTSIDE_NETNS` chỉ namespace mạng host dùng
để so, `P3_IP` và `OP03_NFT` có thể chọn binary mạng thử. Với các biến
`OP03_FIREFOX`, `OP03_GECKODRIVER` và `OP03_CERTUTIL`, ca production dùng
Firefox có CA fixture. Ca fault dùng launcher thật với binary Manager
development bật `SBK_EDGE_ENABLE_OP03_FAULT_FIXTURE`. Hook này không có
trong production và chỉ nhận marker protected của fixture. Hai ca dừng
tại lúc ghi document và sau sync binding, rồi đọc lại theo cùng mã thao tác.

[Biên nhận VMware](../../build/evidence/op03-production-launcher-vmware/receipt.md) ·
[Contract Web OP03](op03-web-https-lan.md) ·
[Phương án đã duyệt](op03-production-launcher-plan.md)
