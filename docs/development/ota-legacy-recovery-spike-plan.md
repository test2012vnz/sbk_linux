# RL09 — spike native recovery của bản O cũ

Ngày03/12/2026, scope theo ủy quyền tự động; trình trước thay source.
R8 CP2 đã đạt và frozen. Mục tiêu là đo khả năng actual O đọc/phục hồi,
không thay old binary hoặc coi self support query là candidate parser pass.

## Artifact và ràng buộc

Baseline `/var/tmp/sbk-edge-generation-v5-r7/` còn đủ release-A0/B1/A2,
payload/journal/boot và kernel gốc. Owner O SHA
`cf6d6530e9149e8c54d661ba21a5e809560dce11621cd9c8e41f3c2c074a0901`,
A0 SHA `9d334a988203bd85fc7c5d9c1a30f71c03b4d6f83d692fbce788a0a1ca21b57f`.
O chỉ khai báo tám format/v5. Dùng image/ELF/signature thật, không rebuild O.
Các input gốc và R8 giữ nguyên byte/hash. Mọi writable disk/NOR/journal là
file mới trong private lab; không ghi block host, tunnel hoặc board thật.

Host preflight đối chiếu manifest/hash/size toàn closure, ELF ARM64 và
factory/slot/kernel facts trước boot. Scenario/config của test không là
native admission. Actual O --serve tự lấy boot/image/startup/journal/NOR;
không inject context/proof hoặc nới native reader/health/deadline gate.

## Triển khai và checkpoint

1. **CP0 bootstrap có giới hạn:** thêm `tools/qemu/ota_legacy_recovery.py`
   để tạo initramfs newc+gzip có byte/file/path cap, mode/UID/GID xác định,
   không symlink/hardlink tùy ý, không cài tool mới. Kiểm theo Linux kernel
   [buffer format](https://www.kernel.org/doc/html/latest/driver-api/early-userspace/buffer-format.html).
   Boot script lab tải initramfs trước mutation và dùng biến Hush cục bộ;
   giữ script thường/default byte-identical. Test contract riêng tại
   `tests/unit/update/qemu_legacy_recovery_test.py`, nối CMake test. Chỉ
   chạy Python/check byte-format và parser độc lập sẵn có; chưa là QEMU pass.
2. **CP1 native fixture:** thêm `tests/qemu/legacy-recovery-*.sh`,
   `tests/integration/gateway_legacy_recovery.py` và runner lab; điều chỉnh
   `gateway_image_boot.py` bằng opt-in explicit/callback test, default giữ.
   Initramfs mount đúng old root readonly, tạo tmpfs và readonly harness
   ngoài image. Original old helpers/apps/metadata/kernel/payload không đổi.
   Khởi động Manager/Runtime/Connector thật, capture config/catalog/health
   thật rồi gọi actual old Owner --serve. Không gọi parser mới thay O.
3. **CP2 hai cohort fresh riêng:** pre-confirm và post-confirm, RAM256MiB,
   đúng hai WAN/LAN NIC. Fresh factory A0 signed install/activate B1; ca
   trước confirm fault một lần trước native Owner: activation chỉ cấp một
   trial attempt nên B1→B0. Ca sau confirm phải có proof B1 thật rồi mới
   fault ba lần, B3→B2→B1→B0. Không tăng attempt để khớp fixture; cả hai
   ca đều do U-Boot tự tiêu thụ rồi boot A0.
   Native O ở source phải được gọi với latest generation thật; không để
   legacy scenario selector chặn trước Owner hoặc fallback sang file health.
   Nếu O reject thì lưu exact error + raw state, báo recovery chưa đạt;
   không xóa journal record hoặc thay failed boot bằng simulation.
4. Đối chiếu UUID/root/kernel/counters/image trước/sau, no-mutation khi
   reject, service PID/health, operation/receipt nếu có. Freeze argv/source/
   archive/disk hashes. Không resumerun lỗi hoặc sửa artifact gốc để lấy pass.
   COW/bridge implementation sau khi chốt đường bootstrap/recovery thực.

Scope dự kiến thêm runner `tools/qemu/run-ota-legacy-recovery.py` và các file
test nêu trên, CMake chỉ thêm test Python, technical component cùng SESSION.
Không đổi production API/schema/dependency hoặc format journal. Kernel ABI
và dynamic closure vẫn phải khớp image cũ; same ARM64 không tự đủ. Không full
Debug/Release/ASan/TSan cho thay đổi Python/harness; nâng checkpoint nếu đổi
boundary C++. Không tự commit/push.

CP2 không tự đóng reader-first: old O đọc bridge R/W phải kiểm bằng native
context ở rollout sau khi có artifact R. Nếu O không phục hồi được thì chốt
đường bootstrap/recovery có bằng chứng hoặc min-supported-version trước,
không dùng extension note của R để giả sửa được O đang nằm ở slot còn lại.

## Tiến độ CP0

Bootstrap module/CMake/test đã triển khai:7/7unit với libarchive độc lập,
CTest1/1group; generation policy35/35. Không compile C++/ARM hoặc thêm package.
Xem [technical/bootstrap](ota-legacy-recovery-bootstrap.md), evidence
`build/evidence/ota-legacy-recovery/bootstrap/`. Chưa native guest hoặc QEMU
actual O execution/recovery; tiếp theo CP1 theo scope trên. CP0 không thay
gate reader-first/recovery, không nhận self support query là candidate pass.

## Tiến độ CP1

Guest/runner/native callback đã triển khai, default host integration đạt,
bootstrap/selector/closure12unit đạt. R1 boot kernel/old root nhưng thiếu module
ởqemu nên dừng trước Owner, đã freeze; originalinputs không đổi. Closure đã
sửa transitive/giữ directory và pin common driver. Pre-R2 đã chạy actual
O --serve/paired reader gate compatible rồi terminal watchdog; post-R1 chạy
riêng có native rejection ở source nhưng wrapper lỗi. Harness R3 đã sửa và
đạt17unit/35generation policy/3CTest group. Post-R2 đã đủ6boot/freeze với
native negative result; pre-R3 watchdog/pending intent/no NOR effect, đã freeze.
Technical tại bootstrap; không còn legacy VM.
RTC fixture dùng original certificate validity, giữ verification; đây là
lab time, không là cơ chế cho production bỏ kiểm giờ. Không resumerun R1.

## Bổ sung theo dữ liệu pre-R2/post-R1, trước sửa harness

Hai VM đã terminal1 và frozen source/log/owned disk hash. Post-R1 có native
error `install NOR primary scope`, Root journal/NOR không đổi; exception
LegacyRejected thoát wrapper do module chạy hai identity __main__/named.
Pre-R2 host watchdog900s: có thêm admission+healthy intent, chưa plan/receipt,
NOR đúng before, dịch vụ vẫnhealthy. Reconstruct exact after hash chỉ khớp
BOOT_ORDER B A cho running A; old strict stamp đòi A B. Không coi timeout
tự nó là reader reject hoặc xóa pending intent để lấy pass.

Scope bổ sung vẫn theo ủy quyền tự động: đồng nhất module identity ở entry;
thêm diagnostic hook keyword-only/defaultNone trong gateway_rauc_health.py,
chỉ fixed status fields và known static request-error code, tối đa16event.
Legacy observer quiesce/reap Owner/Main qua cleanup hiện có trước raw snapshot.
Admission/intent mới có binding đúng có thể là pending transaction; báo đúng
root_journal_unchangedfalse, không yêu cầu giả không có mutation sau dispatch.
Existing record đổi/xóa, receipt/plan không rõ hoặc NOR đổi thì không phân loại
no-effect rejection. Host positive outcome cũng phải kiểm raw receipt/good.

Test thêm entrypoint exception identity bằng subprocess và các delta/diagnostic
boundary, gom một checkpoint Python/default composition; không C++ build hoặc
gia hạn deadline/health. Fresh cohort sau fix, không resume disk lỗi. Kernel/
old Owner/image không thay. Chưa reader-first/recovery pass của bản cũ.

## Quyết định sau spike

Không nhận O v5 là supported P0 OTA baseline do post-R2 đã chứng minh không
phục hồi được ở nhánh yêu cầu. Theo nhánh minimum-supported-version của kế
hoạch, chọn baseline có pre/post-confirm recovery để nghiệm thu trước bridge
cho COW. Exact release gate vẫn mở, không đổi negative result thành pass.
Xem [quyết định và các gate](ota-supported-baseline-decision.md).
