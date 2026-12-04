# LAB phục hồi source trước confirmation

Đã triển khai generation capture/NativeSource và đạt component Debug206/206,
Owner process contract1/1; ARM64 Owner đã build/đo ELF note. Fixture năm boot
đã đạt CP2 QEMU năm boot; xem [checkpoint thực tế](ota-pre-confirm-source-qemu-checkpoint.md).
[Kế hoạch/phạm vi](ota-pre-confirm-source-recovery-plan.md).

## Native policy và tương thích

Sau install/activation được xác minh, nếu latest generation chưa có last-good,
original source đã boot lại với target counter0 và activation classifier vẫn
activated, View đánh dấu preconfirm_fallback. Stable NOR/markers/order và boot
consumption phải khớp activation thật; chỉ thiếu last-good không cấp policy.
NativeSource dùng existing promote_exhausted_fallback khi tạo health proposal,
giữ target0 và đưa running source lên đầu order. Actual before/after sector,
image/reader/health/channel/deadline vẫn phải qua native gate hiện hữu.

Flag chỉ là state nội bộ, không serialize hoặc nhận từ client. Pending plan,
after-effect readback, durable receipt/good và same-boot resume giữ generation
binding cũ, không tạo một quyền dispatch khác. Không thêm persistent format,
đổi version/ABI giao tiếp hoặc nới deadline1000ms. Code hiện tại không sửa
executable O v5 đã freeze trong các ca legacy.

## Fixture opt-in và ownership

`run-ota-signed-install-lab.py --generation-lab --generation-preconfirm` chọn
scenario riêng, loại trừ generation-fallback. Các argument tool/kernel/package/
helper vẫn như generation LAB thường. `--prepare-only` chỉ tạo image/manifest,
không boot. RAM256MiB, đúng hai WAN/LAN NIC, instruction clock chỉ dùng kiểm
chức năng, không làm evidence timing/throughput.

Root image chứa readonly `/etc/sbk-preconfirm-lab.json` có format/version1,
Owner ELF hash và production_admissionfalse. Đây là test selector, không native
admission. Python observer kiểm root readonly/ARM64/hash/slot/release, giữ tối
đa5boot UUID trong `/state/preconfirm-progress.json`, file0600/root, quota4096B,
atomic replace/fsync. Nó không ghi NOR hoặc Root journal và không cấp quyền
điều khiển. Quá trình lỗi không resume cohort để giả hoàn tất.

Luồng năm boot:

1. A0 cài signed B1 và activate một trial attempt.
2. B1 tiêu thụ attempt rồi fault trước gateway/Owner; Root journal không đổi.
3. Source A0 native confirm g1r1, B vẫn0, order A B.
4. Cold source A0 confirm g1r2, sau đó signed install/activate B2 (source vẫnA).
5. B2 native confirm g2r1; final A3/B3 attempt, order B A.

Policy bundle chọn theo step từ readonly fixture, không theo parity generation.
Manager/Runtime/Connector/updater vẫn là binary trong gateway package đã pin.
Callback native của fixture chỉ quan sát: Root request-error làm experiment
fail sau cleanup Owner/Main; không đổi nó thành một kết quả recovery_supported.
Config/polling/time/archive/identity persistent_pair phải bằng nhau qua bốn
boot chạy gateway. Snapshot sector lấy tại startup và trước action ở cold
source; snapshot sau không được giả là before-image của proof trước install2.

## Host audit và artifact

Host kiểm kernel/slot/UUID/counters/NIC/RAM và raw image hash sau mỗi boot.
Fault phải không có Owner/proof/service event và không thay Root journal/NOR.
Ba confirmation phải có scoped proof, intent/receipt/plan/good cùng boot/job/
release/operation, exact sector và predecessor chain. Install2 phải tham
chiếu raw source proof g1r2, không lấy proof của candidate lỗi hoặc revision cũ.
Audit expected source role/release là tham số explicit cho fixture mới; default
reciprocal/post-confirm audit giữ hành vi cũ.

Source ZIP/manifest, actual helper/package/image/kernel/signature input và raw
boot logs phải được pin. Host chuẩn bị chỉ dưới private `/var/tmp`, giữ C còn
ít nhất6GiB trước prepare và trước VM, filesystem WSL còn4GiB trước prepare.
Không ghi block host, đổi artifact legacy/R8, flash board hoặc mở tunnel.
Source code đã đạt206native/ARM không build lại khi chỉ sửa Python/harness.

CP2 chỉ ghi đạt sau cả source confirmation/cold boot/next install có evidence
thật. Chưa reader-first bridge, COW/GC/reservation/power-cut hoặc board/HIL.

## Checkpoint harness và QEMU

CP1 đạt9unit mới,35generation policy và17legacy bootstrap regression; CTest
**4/4group**, gồm default gateway startup process. Shell syntax đạt. Tái sử
dụng206native/Owner contract/ARM64 trước đó vì C++/link input không đổi;
không full matrix hoặc build lại application. Evidence
`build/evidence/ota-pre-confirm-source/harness/`.

Fresh cohort `/var/tmp/sbk-edge-preconfirm-source-r1` đã prepare xong, pin157
source input/ZIP và gateway package R7. Natural exit0/929,086s, đủ5boot,
2signed install/3native confirmation; source/cold/next B2 đã raw-audit.
Freeze153artifact/12diskhash; archive quick_checkok,676/1024record,19/128page,
lineage/config/polling/time/identity giữ nguyên. Không service incident hoặc
transport recovery được ghi. Command/status/log và archive audit tại
`build/evidence/ota-pre-confirm-source/qemu-r1/`. C sau cohort7,26GiB; chưa
compact hoặc xóa images. Đây vẫn là LAB, không đóng release/RL09/board gates.
