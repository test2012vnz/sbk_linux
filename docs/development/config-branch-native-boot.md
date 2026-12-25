# Native boot issuer cho Manager config branches

Triển khai sau [startup resolver](config-branch-startup.md), theo
[kế hoạch](ota-config-cow-native-boot-plan.md). [Manager foreground](config-branch-startup.md#manager-foreground-trên-linux)
gọi issuer này khi khởi động COW. Issuer xác minh actual kernel boot,
signed executable và protected metadata.

## Root install context

`capture_root_install_context` chỉ chạy với euid0/authority_uid0, đường dẫn
bootstrap absolute và leaf cố định `install-context.json`. Mở private root và
`owner.lock` strict existing; giữ exclusive flock tới khi snapshot cuối cùng
được release. Không create/repair/chmod root, lock hoặc record. Capture actual
`PinnedConfiguration` kiểm Root ownership/regular-single-link/no-symlink,
root/mount namespace và byte/file identity. `check(window)` fencing replacement,
in-place change, root/namespace và clock/cancel; không refresh snapshot age.

JSON `sbk.update.committed-install-context` v1, fields `format`, `version`,
`context_id` nonzero32hex, `revision` positive decimal string, `slots`. Tối đa
16KiB/8slot, keys/depth/events/types/duplicate đóng. Slot gồm `slot`,
`release_sha256`, `generation`, `operation_id`, `job_id`. Gen0 chỉ factory anchor
với op/job null; gen>0 bắt buộc nonzero32hex op/job, sha64 và dynamic slot ID.
Context lưu installation identity từng slot; reinstall chỉ thay slot đích,
giữ lineage source/fallback. Không lấy gen/job từ selection hoặc manifest.

Đây là **contract publication của Root install owner** sau verified install
readback và trước enable target/trial. [Metadata publisher](config-branch-root-publication.md)
đã có native component; actual Root journal producer/gate chưa nối. Không expose
writer nhận JSON/op/job từ RPC. Root publisher phải dùng cùng owner.lock và
transaction/reset/reader gates, không coi ghi metadata là install receipt.
`operation_id` định danh installation ổn định, khác nonce của mỗi activation
attempt. RAUC generation adapter dùng actual installed.job làm installation
operation; cả gen/job/release/operation phải bind durable install record, không
mint lại khi startup. Context và selection phải durable trước
NOR activation effect, không đợi boot enabled rồi mới ghi mapping.
Publish recovery không được sửa gen/operation để hợp
thức hóa receipt cũ hoặc mất unresolved journal.

## Issuer và ownership

Target `sbk::edge::config_branch_bootstrap` tách khỏi core ConfigOwner; chỉ target
Linux này link NOR boot/release verifier. `capture_config_branch_native_boot`
nhận actual `ObservedLinuxBoot` và `VerifiedReleaseFiles` private-constructor,
tự capture kernel/self system và so executable identity với component signed
`manager`. Current reference slot/role, boot UUID, actual slot và release manifest
digest phải đồng nhất. Issuer đọc PT_NOTE từ descriptor đã đối chiếu khớp
digest của Manager. Chỉ nhận capability chính xác cho branch registry 1–2,
boot selection 1 và committed install context 1. Protected context và protected selection là hai root
riêng, lock theo thứ tự context→selection, đọc pinned existing và đối chiếu exact
generation/op/job/release. Parse selection tính raw SHA, không normalize.

Recheck boot/system/release/context/selection trước issue. Grant private class
giữ tất cả pins và Root metadata locks, deadline là min operation/boot/system/
release expiry; operation tối đa30s. `valid()` chỉ đọc UpdateWindow clock/stop/
suspend và expiry, không filesystem I/O; clock phải sống lâu hơn grant. Handoff
chạy serial trước worker trong privileged Manager bootstrap, sau đó drop UID và
mở actual Manager roots bằng quyền owner đúng. Caller release grant sau owner
start/handoff để Root publisher có thể tiếp tục, không giữ như authorization
lifetime của service. Root writers phải tôn trọng cùng locks; privileged bypass
hoặc Root metadata tampering ngoài owner contract không được coi là supported.

Kết quả có authority và immutable selection document để gọi startup resolver.
Entrypoint tường minh giữ authority qua handoff sau khi drop UID/GID. Rollout
reader floor, global reset/reservation và privileged writer authority còn mở.
Linux bootstrap đặt no_new_privs, xóa ambient capabilities và supplementary
groups, chuyển cả real/effective/saved UID và GID, rồi để trống các tập
capabilities. Hàm này chỉ chạy trước khi có worker. Lỗi ở bất kỳ bước nào bắt
caller kết thúc tiến trình trước khi mở IPC.

## Kiểm thử

Focused native tests dùng actual Root-owned private roots/locks/pinned files,
adversarial context, exclusion, replacement, unsafe links/permissions và clock/
cancel. Root-positive cases yêu cầu UID0; CI unprivileged phải ghi skip riêng.
Missing native boot/signature objects bị từ chối, không tạo lock hoặc grant.
Host không có actual NOR boot nên chưa kiểm positive authority issuance; chỉ
QEMU/target cùng signed Manager executable và committed producer mới chứng minh
được luồng này. Kết quả thực tế ghi SESSION/evidence, không suy native parser
pass thành actual boot/production pass.

Checkpoint VMware ngày 05/12/2026 chạy riêng drop UID/GID với đúng
CAP_SETUID và CAP_SETGID trong sandbox, source bind read-only. Tiến trình con
xác nhận UID/GID dịch vụ, no_new_privs, cả ba tập capabilities trống và các
lệnh đổi lại UID/GID 0 bị kernel từ chối.

CP1 ngày04/12/2026:17/17 native (Root/context và negative issuer10, startup7),
Root-positive chạy UID0 không skip. Rerun3 negative case UID65534 đạt, không
cộng thành20 distinct test. Incremental cuối12,389s, tests0,084s/1,824s; initial
build34,746s giữ evidence riêng. Source17 SHA/cache/ELF/XML/log/nonroot tại
`build/evidence/config-branch/native-boot-cp1/attempt1/`. Native disk guard
floor3,75GiB/growth64MiB không dừng, C cuối4.251.635.712B. Chưa positive actual
boot grant, publisher/privileged entry, ARM/QEMU/sanitizer/new CI/Git.

Bootstrap cần local signature-verification inputs cho current release trước
capture boot cuối; không download hoặc phụ thuộc mạng để boot. Current/fallback
proof artifacts và verifier/keyring phải được giữ theo OTA retention/quota tới
khi release không còn là boot/recovery reference. Wiring/measurement của nguồn
proof offline này nằm trong gate foreground/QEMU tiếp theo, chưa nghiệm thu ở
component checkpoint hiện tại.

Đợt QEMU trên VMware ngày 05/12/2026 bổ sung capture NOR mới sau khi xác minh
chữ ký và hash component. Với trust v2, mẫu NOR đầu chỉ chọn archive theo slot;
mẫu cuối được issuer đối chiếu lại với signed current reference trước handoff.
Không kéo dài freshness 500 ms hoặc tái sử dụng grant đã hết hạn. Diagnostic
`manager_branch_boot_authority_<code>` giữ mã `ReleaseFilesError` khi issuer từ
chối. Ba boot B → A → cold A trên VMware đã cấp grant thật, hạ UID/GID21001,
mở revision1 và giữ identity/credential. Dùng instruction clock với sleep
pacing, không suy timing vật lý. Xem
[báo cáo](../../build/evidence/qemu-vmware-rl09-cow-startup/startup-report.json).

Manager `run-config-cow` nhận startup schema1 và2, dùng chung parser hiện có
với `run-config`. Schema2 cần `time_store` hợp lệ và không nhận `time_policy`
legacy; store không được overlap site/polling. Boot grant, signed executable,
branch selection và bước hạ UID/GID giữ nguyên. Thay đổi chỉ nối managed
time-policy persistent vào composition COW; không tự migrate hoặc thay store.
Supervisor giữ schema/version trong receipt ở mọi phase. Positive boot schema2
và full health catalog phải ghi evidence riêng, không suy từ test actor.

LAB Manager sau native COW handoff bổ sung `listening.config_branch` gồm
branch ID và toàn bộ ConfigVersion đã được owner kiểm khớp. Đây là quan sát,
không phải startup grant hoặc nguồn selection mới. QEMU target-boot probe
đối chiếu với committed selection, plan, installed reference và NOR trial
counter qua reboot; revision đơn lẻ không thay bằng chứng đúng fork. Probe
không confirm health, không ghi lại counter. Đang triển khai, chưa có kết quả
positive cho target fork sau activation; ba startup factory của signed
cohort chứa Manager mới đã đạt, xem checkpoint QEMU tương ứng.
