# RL09 — phục hồi source khi candidate chưa được xác nhận

Trạng thái: C++/regression đạt checkpoint native Debug; chưa nghiệm thu QEMU
cho nhánh mới. Giữ baseline/cohort legacy nguyên byte.

## Vấn đề và mục tiêu

R8 kiểm post-confirm fallback, chưa kiểm candidate lỗi trước confirmation.
Trong source hiện tại, NativeSource::health_boot_order chỉ promote khi có
fallback_observation, mà observation đó cần last-good của candidate. Sau
signed install/activation, candidate chưa confirm và hết attempt, source cũ
có thể boot với candidate đứng đầu BOOT_ORDER. Preserve giữ thứ tự ấy trong
health proposal, nhưng strict after-stamp đòi running slot đứng đầu. Đây là
nguy cơ từ code review, cần regression và QEMU riêng trước khi kết luận.

Mục tiêu: source thực sự khỏe được native confirm, candidate lỗi vẫn counter0,
cold boot source được và bắt đầu install generation tiếp theo. Không gia hạn
deadline1000ms, không cấp lại trial cho candidate và không gọi receipt lịch sử
là current-boot confirmation. Bản O v5 frozen vẫn là đối tượng compatibility
spike riêng; sửa code hiện tại không làm O trong slot còn lại tự được sửa.

## Phạm vi và cách triển khai

1. `tests/lab/rauc_generation_source.hpp`: phân loại nhánh trước confirm sau
   khi đã đọc journal có owner lease, verified install/activation receipt và
   kiểm current boot/slot/NOR. Chỉ chọn source promotion khi chưa có last-good
   ở generation hiện tại, running đúng original source, boot khác install
   boot, activation classifier là activated, target counter0, source counter
   đã tiêu thụ và marker/order/stable digest khớp activation thật. Chưa có
   last-good đơn thuần không đủ điều kiện. Không suy policy từ config/client.
2. `tests/lab/rauc_health_native.hpp`: dùng classification đã capture để chọn
   existing promote_exhausted_fallback, cùng nhánh post-confirm hiện có. Khi
   prepare phải kiểm lại actual NOR và strict planned after state như hiện
   tại. Cần đối chiếu finalize/same-boot resume: classification không được
   biến thành quyền mới sau khi receipt/plan đã tồn tại.
3. `tests/unit/update/rauc_install_record_test.cpp`: gom regression hai slot,
   candidate boot, exhausted source, still-bootable peer, order/marker/tail
   tamper, wrong boot/slot và pending/committed proof. Chứng minh strict after
   stamp khớp proposal sửa; existing post-confirm/historical recovery giữ.
   Không thêm test chỉ so assignment của bool nội bộ.
4. Fresh QEMU fixture/runner mở rộng từ generation lab, dùng actual current
   Owner/helper và signed payload mới, pin closure/source/ELF/images. Không
   dùng legacy runner hard-pin O như bản hiện tại. Signed install→activate→
   fault trước Owner→source confirm→cold source→install kế, 256MiB/hai NIC.
   Giữ original images; lấy raw journal/NOR/receipt/good và config/archive/
   identity provenance như R8. Việc chuẩn bị image phải có cap disk/RAM và
   dùng lại build/dependency còn hợp lệ.

Classification dự kiến chỉ là state nội bộ được suy từ bằng chứng đã capture.
Trước khi code, kiểm consumer của generation binding/native digest để chốt
có cần binding bổ sung hay không. Không tự thêm persistent field/record hoặc
nâng schema nếu không cần; nếu phải thay wire/format, cập nhật kế hoạch và
reader compatibility trước writer. Chưa có migration phá hủy dữ liệu.

Sau đối chiếu source: classification là flag ephemeral trong View, được đặt
sau existing activation readback đã validate; không serialize hoặc thay
generation binding/native digest. Native owner tự chọn policy, kiểm actual
before/after NOR trong prepare; client không gửi lựa chọn này. Sau physical
effect, plan readback branch trả view không có flag và vẫn giữ cùng binding,
để resume original operation qua receipt thay vì cấp quyền mới. Existing
post-confirm observation giữ nguyên semantics/format. Regression kiểm cả
trước plan, pending plan, after-effect và sau durable proof.

## Checkpoint và điều kiện hoàn thành

Gom source/test/technical một đợt; incremental Debug cho root-reader test và
Owner bị ảnh hưởng, chạy regression trực tiếp cùng nhóm post-confirm liên
quan. ASan theo parser/lifetime boundary thực sự thay đổi; không full matrix
cho sửa policy thuần. ARM build một lần khi chuẩn bị fresh QEMU; không rebuild
application khác nếu link/input không đổi. TSan chỉ khi thay concurrency.

CP2 phải có actual source confirmation, candidate counter vẫn0, cold boot và
generation tiếp, không chỉ boolean guest hoặc pass model. Freeze artifact/
source hash và cập nhật technical/SESSION. Trước CP2 chỉ ghi model/native
checkpoint tương ứng; không chốt RL09, reader-first, COW/GC/reservation hoặc
board/HIL. Không commit/push mới trong phạm vi tự động hiện tại.

## Checkpoint native đã đạt

Incremental Debug build hai target root-reader-source-tests và health-owner
đạt trong38,853s. Component **206/206 C++** đạt16,655s, gồm8regression mới ở
hai chiều slot; Owner CLI/process contract **1/1group** đạt. Kiểm source
manifest không đổi trong lượt. Evidence `build/evidence/ota-pre-confirm-source/cp0/`.
Không full matrix/ASan/TSan/application rebuild. Đây là component/native model,
chưa actual ARM64 pre-confirm recovery, cold source hoặc next install pass.

ARM64 Owner incremental build đạt79,011s, một compile/một link sau regenerate
build graph; ELF AArch64 SHA `9dc15240f2fdb7ee5d283bbbb5e59fa04e77ea8ce291662a40c4f50a60ea6151`
(chưa strip). Đo ELF note thực xác nhậnv6/chín install format, không chạy target.
Evidence `build/evidence/ota-pre-confirm-source/arm64/`. Chưa tạo/cài signed
payload chứa ELF này hoặc chạy QEMU nhánh mới; không dùng legacy post-R2 làm
bằng chứng của code vừa sửa.

## Phạm vi fixture CP2 trước khi triển khai

Gom `gateway_preconfirm_recovery.py`, `ota_preconfirm_recovery.py`, Python unit
và opt-in `--generation-preconfirm` trong runner/generation prepare. Điều chỉnh
`generation-install-init.sh` cùng `gateway_image_boot.py` bằng explicit marker,
giữ default/R8 path. Không sửa harness dùng chung khi pre-R3 còn live; đợi
terminal/freeze để bảo toàn source pin của cohort cũ.

Năm boot mới: A0 install/activate B1 → B1 fault trước Owner → A0 native confirm
g1r1 → cold A0 native confirm g1r2 rồi install/activate B2 → B2 native confirm
g2r1. Job/policy chọn theo step từ readonly fixture, không theo parity generation
hoặc hard-code trong business code. Chỉ fixture mới chọn chuỗi này. Mỗi boot
có startup sector; cold source có thêm sector trước action để audit proof g1r2
trước khi activation g2 thay NOR. Fault không được gọi Owner hoặc đổi Rootjournal.

Dùng existing generation prepare/signing/kernel/app closure và ba release
image A0/B1/B2, không tự tạo bộ build/toolchain khác. Giữ Windows C floor6GiB
và kiểm free ext4 trước prepare. Source/argv/ELF/package/signature/image hash
phải freeze. Host verifier đối chiếu generation/role/image/job/policy thật,
intent/activation/readback/health plan/good, source revision2 làm predecessor
của install2, mọi boot UUID/counter và persistent_pair. Default audit giữ tham
số cũ; optional expected source role/release chỉ dành scenario mới.

Gom Python unit/standard generation policy/default process integration thành
một checkpoint, không build lại C++/ARM đã đạt nếu source/link inputs không đổi.
Sau đó fresh QEMU, không resume failed disk hoặc dùng old Owner O làm bản sửa.

Fixture CP1 đạt9unit mới+35generation policy+17bootstrap, CTest4/4group và
shell syntax; native/ARM results tái sử dụng, không rebuild. R1 CP2 natural
exit0/929,086s, đủ5boot/2signed install/3native health, source/cold/next B2 đạt.
Freeze157source/153artifact/12diskhash; archive676/1024record,19/128page giữ
lineage/pair. Xem [technical](ota-pre-confirm-source-recovery.md) và
[checkpoint](ota-pre-confirm-source-qemu-checkpoint.md). Chưa baseline release/RL09.
