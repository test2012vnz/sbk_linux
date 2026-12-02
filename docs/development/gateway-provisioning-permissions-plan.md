# Provisioning và quyền service

Ngày 30/11/2026, kế thừa quyền tự động triển khai của người dùng cho bước tiếp theo đã trình. Scope: provisioning idempotent, identity/config bằng file và quyền từng service; QEMU 256 MiB/hai Ethernet WAN/LAN. Không mở tunnel, OTA, time service hoặc flash board.

## Triển khai

1. `packaging/service/` thêm provisioner có manifest version, root deployment tường minh, bounded input, lock một owner, atomic create/fsync, không overwrite identity/config. File key immutable sai nội dung/owner/mode phải fail; không tự rotate hoặc sửa quyền store đã có. Provisioner root chỉ thao tác dưới root đã kiểm, không recursive chown máy phát triển.
2. Supervisor thêm optional credentials UID/GID/groups và capability allowlist cho net-agent. Không có credentials giữ composition cũ; có credentials phải drop identity trước exec, clear supplementary groups ngoài danh sách, rearm parent death signal và no-new-privileges. Manager/Runtime/Connector không có capability. UID/GID lấy config triển khai, không gắn model board.
3. `platform/linux/src/ipc_host.cpp`: thêm chế độ endpoint directory 0750 theo group, socket 0660. Directory không cho client ghi; owner server giữ lock. Kiểm membership, owner/mode socket và group; pinned CURVE vẫn xác thực server/role. Chế độ cũ 0700/0600 và key 0700/0600 của từng UID giữ nguyên. Không chia sẻ server/client private key cho service khác; public key được provision vào vault riêng.
4. Fixture native/QEMU dùng cùng provisioner và cấu hình UID riêng, cấp đúng PTY cho Runtime; net-agent có vault riêng và capability mạng có giới hạn nếu môi trường hỗ trợ. Network helper/upstream test vẫn cách ly. Startup/reset vẫn đi coordinator và maintenance marker, không đổi config/protobuf/store schema. Maintenance marker cần cho Manager đọc nhưng chỉ supervisor được sửa.

## File và tương thích

Thay packaging/service, Linux IPC host/header, regression IPC và supervisor, helper provisioning integration, CMake install/tests, QEMU runner/scenario và technical docs/SESSION. Thêm flag QEMU opt-in để giữ evidence cũ. Config provisioning là declarative file; identity/credential lab không được tái sử dụng làm credential sản phẩm. Không tự chốt UID/GID board thật hoặc mở production build gate.

## Checkpoint

CP0 regression provisioning (boot đầu/lặp/crash/unsafe input/config preserved), identity drop và IPC group owner/mode. CP1 process dưới UID khác nhau: telemetry 2,5 kW, access denied đọc secret/sửa config/archive ngoài owner, thiếu quyền chặn chức năng, reset giữ identity. ASan/TSan subset nếu sửa boundary C++; CP2 native tích hợp và QEMU 2 boot cùng data disk, WAN/LAN, reset/recovery, quyền thật qua kernel và RAM gate cũ. Không sửa runner khi nó đang chạy. Ghi rõ phần privilege/capability nào thực chạy, không suy native/QEMU thành production/HIL.

## Evidence đang tích hợp

Native `build/evidence/gateway-provisioning-permissions-native/`: provisioner sáu regression đạt (gồm hai cửa sổ interrupted file publish); credentials hai regression đạt. CP1 Debug **31/31**, ASan/UBSan **31/31** và Clang19 TSan **31/31** với strict halt-on-error, gồm IPC query boundary/group endpoint, provisioning/credentials, hai supervisor và process reset dưới ba UID. Đây là kết quả trước sửa fixture umask/env cuối; regression liên quan được chạy lại sau đó, không nhận full source mới từ baseline.

QEMU r1 chặn Manager startup do JSON fixture dưới umask 0077 chưa được chia quyền đọc. Không coi failure là pass. Đã cấp readonly riêng cho nonsecret fixture input/candidate, giữ key vault 0700/0600, thêm native strict-umask regression. Đã rebuild cả net-agent/key/simulator ARM executables để không dùng IPC host object cũ trong composition khác UID.

Native strict umask cuối đạt **1/1**, 47,65 giây. R2 tiếp tục chặn `netns_scope` vì net-agent không đọc được namespace PID1/root sau hạ UID. Bổ sung trusted init-netns FD pin có kiểm type/identity, không cấp SYS_ADMIN/SYS_PTRACE; unit âm kiểm regular file, namespace khác type/current/wrong identity. Các lượt r1/r2 giữ log failure riêng.

## Chốt CP2 ngày 30/11/2026

- Full Debug source cuối **924 đạt, 1 skip trên 925**, không failure, **204,83 giây**. Ca skip là credential-store lab opt-in ngoài scope. Không giảm test gate để đạt.
- ASan/UBSan và Clang19 TSan nhóm thay đổi cuối **6/6** mỗi loại, strict halt-on-error; thời gian **57,55/58,27 giây**. Kết hợp CP1 query boundary **31/31** mỗi sanitizer trước sửa fixture/env/namespace, không gọi là full sanitizer matrix mới.
- ARM64 Release build lại service và net-agent thành công. QEMU `build/evidence/qemu-arm64-service-permissions-256mib-r3/` đạt **2/2 boot, 19 pha (12+7)**, Cortex-A53/TCG, RAM **256 MiB**, đúng hai Ethernet WAN/LAN. Runtime/Manager/Connector UID **21002/21001/21003**, net-agent **21004**, capability chính xác **NET_BIND_SERVICE/NET_ADMIN/NET_RAW (0x3400)**, no-new-privileges. Manager/Runtime/Connector không capability, không lấy lại UID 0 trong native regression.
- Mỗi boot kiểm bốn thao tác bị từ chối: Connector đọc Manager secret, Runtime đọc Connector secret, Manager ghi archive và Connector tạo file trong polling store. Kiểm identity SHA-256 giữ nguyên, polling epoch/revision **1** giữ qua reboot sau reset hai lần. Provisioning chạy lại không đổi key/config đã có. Runtime giữ PID khi mất/khôi phục LAN, Connector resume đúng gate, WAN deny/down/up đạt. Master LAN mọi pha **2,5 kW/quality 0**.
- Không swap/OOM. Min sampled MemAvailable **95.304 KiB**; max sampled PSS Manager/Runtime/Connector/supervisor **7.711/7.293/5.741/13.334 KiB**. Đây là số đo scenario, không là reservation production hoặc sức chứa mọi app tương lai.
- Checksum hai package và **227 source/package input** hiện hữu trong runner manifest đã khớp. Namespace proof input bổ sung trong `qemu-proof-inputs.sha256`; đã strip binary net-agent hiện tại ra scratch và đối chiếu đúng hash binary staged trong guest. `qemu-verification.json`, các log native và source snapshot manifest ở native evidence. Không thay file của runner đang chạy.

Checkpoint hoàn tất cho development native/QEMU. Thêm gate CI `service_permissions` bằng root trong runner cách ly, nhưng chưa push/chạy hosted cho source mới; không nhận CI cũ của `354f35c` cho thay đổi này. Chưa commit/push. Không sửa AGENTS/Web/UI/user manual ngoài scope. Board/HIL, real provisioning identity/certificate, migration layout cũ, init/cgroup/seccomp/LSM, GPIO và eMMC mất nguồn vẫn cần target/các checkpoint riêng. Bước tiếp theo: health của config apply/telemetry để làm nền cho time service và OTA; tunnel tiếp tục hoãn.
