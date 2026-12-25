# Image và deployment packaging

Recipe, template và policy đóng gói theo image/backend; tách khỏi business logic. Các vùng dự kiến gồm Buildroot, systemd/lifecycle, mạng, IPsec và OTA. Không lưu image/bundle lớn, signing private key hoặc credential thật trong Git.

[Kế hoạch build production](../docs/development/production-build-plan.md) mô tả app payload, toolchain/ABI, staging allowlist, dependency/SBOM, debug package riêng và quan hệ với image/OTA. Đây là thiết kế chưa triển khai recipe hoặc release workflow; packaging hiện chưa tạo image production.

## Connector ARM64 cho QEMU

Component CMake `Connector` cài executable và cấu hình mẫu. Runner QEMU lấy executable từ component đã cài, tạo tarball và SHA-256, rồi kiểm ELF/ABI của binary cùng sysroot. Khóa CURVE, dữ liệu SQLite và config thiết bị được provision riêng. [Lệnh build và nghiệm thu](../tools/qemu/README.md#connector-iec104-trên-qemu-arm64).

## Foreground service phát triển

Deployment đã có optional `requires`, `network_ready` và maintenance marker bền vững để gate startup LAN/reset. Manager và supervisor phải trỏ cùng `maintenance_file` private trên data volume. [Startup/reset và giới hạn](../docs/development/startup-polling-reset.md).

Component `RuntimeService` cài Runtime foreground, supervisor và config mẫu. `GatewayDevelopment` cài Manager lab có polling owner. Runner `--manager-runtime-polling` tạo `gateway-development-arm64.tar.gz` và checksum rồi stage binary từ gói. Cấu hình/keys/store provision riêng, PTY binding cấp lại mỗi boot. Production guard vẫn giữ. [Contract, build và giới hạn](../docs/development/manager-runtime-polling.md).

`RuntimeService` còn cài `sbk-edge-provision.py`, nhận manifest v1 tạo file/default/identity dưới deployment root tường minh, giữ config đã sửa và reject sai owner/key. Supervisor hỗ trợ credentials numeric khác nhau cho từng service, IPC group endpoint và maintenance marker root-owned có group đọc. [Provisioning, quyền và lệnh QEMU](../docs/development/gateway-provisioning-permissions.md). Đây là composition development đã opt-in; chưa tạo tài khoản hoặc cgroup/seccomp trên board thật.

Service còn có opt-in health reporting; supervisor tổng hợp proof còn hạn, full scope khớp và observed healthy window, tách khỏi startup readiness. [Contract và giới hạn candidate cho OTA sau](../docs/development/service-health.md).

`RuntimeService` cài thêm policy JSON time service và chrony client template. Manager time_policy/Connector time_ipc opt-in dùng key time_reader riêng; không tự cài daemon hoặc chỉnh clock host. Địa chỉ NTP trong template cần thay theo công trình; RTC từ hardware inventory và trust policy. [Ownership, schema, build/test và phần chưa kiểm chứng](../docs/development/time-service.md).

`UpdateDevelopment` cài sbk-edge-update-lab; runner `--ota-confirmation` đưa binary đã strip vào gateway-development-arm64.tar.gz, stage từ gói và kiểm ABI/hash như các service. Admission/keys/journal/Backend marker provision riêng trên store, không nằm trong gói. Updater chỉ dùng Backend file tường minh, chưa install/activate image production. [CLI, permissions, recovery và giới hạn](../docs/development/ota-file-backend.md).

## Runtime production và Manager Web trên Linux x86_64

Bật `SBK_EDGE_ENABLE_MANAGER_WEB=ON` cùng variant `production` và
`BUILD_TESTING=OFF`. Build `sbk-edge-runtime-production` và
`sbk-edge-manager-web`, sau đó cài các component `Runtime`,
`ManagerWeb` và `ProductionService` vào cùng một prefix. Runtime
vẫn cài riêng được khi tùy chọn Web tắt.

Component `ProductionService` cài supervisor, provisioner manifest v1
và mẫu deployment. Chỉnh đường dẫn trong mẫu theo prefix và layout,
cấp config/keys/assets offline và khởi chạy bằng Python chuẩn của hệ
thống. Ví dụ từ staging có owner root, với profile và khóa đã cấp.

```sh
python3 -I -B "$prefix/libexec/sbk-edge/sbk-edge-provision.py" "$manifest"
python3 -I -B "$prefix/libexec/sbk-edge/sbk-edge-supervisor.py" --run-production-ports "$deployment"
```

Tệp deployment, binary và các thư mục tổ tiên tới chúng phải thuộc
root và chặn quyền ghi của group/other. Tệp trạng thái 0600 nằm trong
thư mục riêng root 0700. Runtime sở hữu hardware/IPC config 0600 và
directory IPC 0750. Manager sở hữu HTTPS config, khóa TLS và danh sách
tài khoản mode 0600, cùng cert và HTML mode 0644. Các vault CURVE dùng
0700/0600 theo UID. Drogon dùng thư mục con `work/` mode 0700 do
Manager sở hữu ngay cạnh HTTPS config. Launcher đặt umask 0077 cho
Manager để thư mục do Drogon tạo có thể được chính UID Manager truy cập.
Giá trị numeric trong mẫu phục vụ fixture VMware.
Đổi UID của store đã triển khai cần migration riêng.
[Mẫu deployment](service/production-ports.example.json)
· [Contract launcher](../docs/development/runtime-core-variants.md#launcher-production-hai-uid).
