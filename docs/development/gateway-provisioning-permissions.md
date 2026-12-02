# Provisioning và isolation service development

Theo [plan](gateway-provisioning-permissions-plan.md). Scope native/QEMU; production variant vẫn bị chặn. Config/schema device không đổi, tunnel chưa triển khai trong checkpoint này.

## Ownership và provisioning

`sbk-edge-provision.py MANIFEST` là công cụ root chạy offline trước supervisor. Manifest v1 trỏ một root tuyệt đối đã tạo với owner root/mode 0755 và tối đa 128 entry. Entry directory khai báo UID/GID/mode; file lấy từ source regular có trần 1 MiB, mode và policy `preserve` hoặc `immutable`. `preserve` không overwrite file đã có; `immutable` yêu cầu bytes/owner/mode đúng, sai thì dừng. Không tự sửa quyền hoặc recursive chown store đã tồn tại. Identity UUID tạo riêng trong `identity.json`, root 0600, không bị factory reset nhóm config xóa.

Provisioner giữ flock một owner. File mới fsync trước publish no-replace, rồi sync directory. Store được tạo rỗng đúng owner; FileConfigStore của Manager tiếp tục là owner duy nhất của các transaction persistent. Key factory lab thuộc root, key phục vụ được phân phối vào vault 0700 riêng mỗi UID; private key không đưa vào JSON status hoặc Git. Credential lab chưa thay quy trình identity/certificate sản phẩm.

Layout nhiều UID là opt-in mới, không tự chuyển store đang chạy bằng root sang owner khác. Store/key đã tồn tại sai owner/mode bị chặn, không recursive chown hoặc khởi tạo lại để chữa lỗi. Fixture dùng subtree `deployment` riêng trên data disk và chỉ nghiệm thu provisioning ở layout đó; chuyển dữ liệu từ layout cũ cần maintenance và migration được kiểm riêng. Numeric UID/GID trên board phải chốt trong platform/deployment config. Tool không sửa `/etc/passwd` của máy phát triển.

Thao tác ghi đi qua directory descriptor với từng component `O_NOFOLLOW`, không dùng string path của service để ghi ra ngoài root. File tạm `.provision-new` bị gián đoạn được dọn có kiểm regular/owner/hardlink; nếu đã publish thì chỉ tháo hardlink tạm cùng inode, giữ active bytes. Directory/owner/mode sai vẫn fail closed, không tự sửa. Manifest phải do provisioner/operator tin cậy cung cấp; đây không là API upload file của người dùng Web.

## IPC khác UID

Chế độ cũ directory 0700/socket 0600 giữ nguyên. Opt-in filesystem mode 0750 chỉ cho server owner ghi directory, group đọc/traverse; socket sau bind chuyển 0600 → 0660. Server phải sở hữu directory và primary GID bằng group directory. Client kiểm group membership, directory owner/mode và socket UID/GID/mode; key vẫn bắt buộc đúng UID hiện tại, directory 0700/file 0600, regular một hardlink và không symlink. Public server/peer keys được copy vào vault đúng owner. CURVE/ZAP/role và pinned server key không đổi; cùng group chỉ được connect, không tự có quyền RPC.

## Supervisor credentials

Optional `credentials` mỗi service gồm numeric `uid`, `gid`, `groups`; phải do root launcher áp dụng trước exec. Không có field giữ hành vi lab cũ. Không chấp nhận UID/GID 0, groups có trần tám. Sau drop, rearm parent-death signal, set no-new-privileges và umask 0177. Manager/Runtime/Connector có capability rỗng; net-agent mới được khai báo subset `net_admin`, `net_raw`, `net_bind_service`, cấp ambient sau setuid. Không cấp sys_admin/setuid hoặc capability từ config tùy ý. Đây chưa là cgroup/seccomp/LSM sandbox.

Nếu Manager khác UID supervisor, deployment khai báo `maintenance_reader_gid` đúng primary GID Manager; marker root:group 0640 và thư mục root không cho group ghi. Manager đọc proof token/boot/parent PID như trước; chỉ supervisor persist/clear marker. Token là định danh transaction, không phải secret xác thực sản phẩm.

Child có credentials không kế thừa environment root tùy ý: giữ PATH hệ thống/LC_ALL và các biến library/sanitizer phục vụ development có allowlist. Không đưa HOME/token môi trường launcher vào service. Mọi FD ngoài stdin/stdout/stderr đóng theo `Popen` trước exec.

Net-agent kernel lab trước đây đọc `/proc/1/ns/net` cho mỗi preflight. Khi UID đã hạ, ptrace permission có thể chặn đọc namespace của root. Trusted QEMU launcher mở init-netns FD trước drop và truyền bằng `--init-netns-fd`; bootstrap pin duplicate CLOEXEC, kiểm NS_GET_NSTYPE là network namespace, dev/inode khớp supervisor đã xác minh và khác namespace đang chạy. Nếu procfs còn đọc được thì identity đó cũng phải khớp. Pin chỉ được thiết lập một lần trước threads; mutation vẫn yêu cầu current target khác init/supervisor, marker link, capability và readback như cũ. Không cấp SYS_ADMIN/SYS_PTRACE, không dùng FD để setns. Đây là API của backend lab opt-in, không nhận từ RPC hoặc client Web.

## Kiểm thử

`gateway-provisioning-files` cần root trong Linux test cách ly; kiểm idempotence, custom config, immutable key, sai owner và symlink. `gateway-service-permissions-process` dùng UID/GID fixture 21001–21004 (không sửa `/etc/passwd` của host), chạy ba service riêng và kiểm kernel từ chối quyền ngoài owner. UID fixture không mặc định là UID trên board. Kết quả thực chạy sẽ ghi trong plan/SESSION sau checkpoint; chưa nhận production/HIL hoặc capability mạng đã pass trước khi có evidence.

Kết quả checkpoint cuối: full Debug **924 đạt/1 skip trên 925**, ASan/UBSan và TSan CP1 **31/31** mỗi loại, nhóm thay đổi cuối **6/6** mỗi sanitizer; native strict umask đạt. QEMU **2 boot/19 pha** trên 256 MiB/hai Ethernet WAN/LAN đã kiểm UID riêng cả bốn service, net-agent effective capability **0x3400**, bốn thao tác file ngoài quyền bị kernel từ chối mỗi boot, identity giữ qua reset/reboot và telemetry 2,5 kW. Evidence và giới hạn tại [plan/checkpoint](gateway-provisioning-permissions-plan.md). Hosted CI mới chưa chạy; board/HIL, cgroup/seccomp/LSM và production identity không được nghiệm thu từ bài này.

`gateway-service-credentials` kiểm real/effective/saved UID/GID, supplementary group, capability rỗng, no-new-privileges và không thể lấy lại UID 0. Native không root trả skip 77 rõ ràng. QEMU opt-in:

```sh
bash tools/qemu/run-arm64-wan-lan-256mib.sh --direct-virtio --service-permissions ARM_BUILD KERNEL_RELEASE NEW_EVIDENCE
```

Flag này bao gồm startup/reset. Shared fixture provision vào subtree `deployment`, Runtime được cấp đúng PTY vừa tạo ở boot đó; nonsecret JSON input được đặt readonly cho service, không dùng quyền của key vault. Net-agent fixture nhận UID riêng và ba network capability; DHCP/netns cần kernel thật trong guest. Host/QEMU dùng cùng code provision/drop identity và file owner, không mô phỏng permission bằng mock.

OTA catalog opt-in C2C2C thêm updater UID21005/group21001 chỉ để traverse Manager endpoint, private catalog key vault riêng và principal role64. Manager giữ public key, không private key của updater. Ba file permission probe riêng nằm trong catalog evidence, giữ nguyên bốn probe/checkpoint cũ ở trên. Không cấp quyền ghi config store hoặc network capability cho updater. [Contract và trạng thái kiểm thử](ota-config-catalog-ipc.md#c2c2c-manager-executable-và-updater-typed-client).

Managed time-policy T2B2 provision thêm time-store0700 thuộc Manager và seed0644
root-owned/preserve. Factory identity giữ enrollment IDs ổn định; Manager run-config2
dùng seed chỉ khi empty, không có writer mới trong provisioner. Shared fixture kiểm
Runtime/Connector bị từ chối đọc store và giữ bytes qua factory reset, counter
time_store_denied_operations tách khỏi bốn probe cũ. [Deployment/giới hạn](time-policy-deployment.md).
