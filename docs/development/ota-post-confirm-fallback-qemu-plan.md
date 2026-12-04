# RL09 — nghiệm thu post-confirm fallback trên QEMU

Trạng thái: fixture đã triển khai; R8 đạt11boot/3signed install/7native
confirmation trên256MiB/hai NIC. Xem [CP2 và giới hạn](ota-post-confirm-fallback-qemu-checkpoint.md).
Các lượt lỗi trước giữ frozen evidence, không dùng old generation-v5 R7 để
thay post-confirm scenario. Tiếp nối [native/floor](ota-post-confirm-fallback-plan.md).

## Mục tiêu và phạm vi

QEMU ARM64 256 MiB, đúng hai Ethernet WAN/LAN; mọi NOR/rootfs/journal/payload
là file thử riêng. Dùng Owner/helper cùng source cohort, đo actual ELF note v6
và chín format trước stage. Giữ application package đã pin nếu bytes không đổi;
overlay toàn bộ integration closure có manifest/hash. Không ghi block host,
đổi mạng host, chạy tunnel hoặc dùng board thật.

Source dự kiến: `tools/qemu/ota_generation_lab.py`, runner signed-install,
`tests/integration/gateway_generation.py`, gateway boot/health integration,
`tests/qemu/generation-install-init.sh` và regression observer. Thêm module
fixture riêng nếu cần; tách metadata/scenario của LAB khỏi authority native.
Giữ scenario reciprocal v1 cũ và thêm marker/version rõ cho scenario mới;
không đổi nghĩa artifact R7 hoặc gọi scaffold là đã nghiệm thu.

Fixture v2 còn lưu tối đa 11 startup sector snapshot ×256 KiB và hai snapshot
trước action, ngoài Root journal. Host đọc file từ ext4 quiescent để đối chiếu
exact intent.before/receipt.after/plan/observation; snapshot trước action giữ
được health sector khi install/activation sau đó thay NOR. Quota riêng tối đa
13 snapshot, không là storage policy production. Boot đầu vẫn là provisioned
A0/file bootstrap gate như scenario cũ; bảy boot còn lại có native confirmation.

## Sequence bắt buộc

| Boot thực | Root đang chạy | Hành vi và bằng chứng cần có |
| --- | --- | --- |
| 1 | A0 | Native local health; signed install/activate B1 generation 1 |
| 2 | B1 | Native health/last-good g1 revision 1 |
| 3 | B1 cold | Health g1 revision 2; signed install/activate A2 generation 2 |
| 4 | A2 | Native health/last-good g2 revision 1 |
| 5 | A2 cold | Native health g2 revision 2; actual NOR A3/B3 |
| 6–8 | A2 | Fault fixture chặn trước gateway startup; U-Boot tự tiêu thụ A2→A1→A0, B giữ 3 |
| 9 | B1 | U-Boot chọn source, B còn 2; native observation pin g2 revision 2, health source/proof g2 revision 3 |
| 10 | B1 cold | Health source g2 revision 4; signed install/activate A3 generation 3 |
| 11 | A3 | Native health/last-good g3 revision 1, xác nhận install tiếp từ source đã phục hồi |

Mỗi boot là process QEMU riêng, boot ID mới, command/exit/log riêng. Không giảm
counter NOR trên host hoặc sửa rootfs A2 để tạo lỗi. Image A2 phải giữ nguyên
SHA từ trước confirm đến khi được thay hợp lệ bằng signed A3 ở boot 10.

## Fault fixture có khai báo

Fault schedule nằm trong payload immutable đã đo hash; marker trong image
chỉ rõ môi trường LAB và cutpoint `before_gateway_startup`. Guest kiểm actual
slot/root readonly và progress có version/bounds trước khi áp dụng fixture.
Khi A2 đã confirm đủ prefix, ba boot tiếp theo của A2 chủ động sync/unmount/
poweroff trước khi chạy gateway/health Owner. Không phát event hoặc receipt
healthy cho ba boot này; không có health grant hoặc NOR writer từ fixture.

Private fixture progress/boot IDs được lưu riêng ngoài journal của Root owner,
bounded và atomic/fsync. Chúng phục vụ scenario/verifier, không cấp quyền
native hoặc thay bằng chứng U-Boot/NOR thật. Schedule không thay đổi khi QEMU
đang chạy; host kiểm readonly payload hash sau cả lượt. Slot B1 được phép chạy
gateway khi U-Boot đã chọn nó; không đổi topology để ép startup thành công.

Thêm image A3/signed bundle thứ ba. Payload job selection ở init lấy từ
scenario đã validate; boot 10 bind job 3, giữ original job 2 cho recovery
incident. Tránh ghi hash phụ thuộc vòng giữa A/B: policy vẫn bind từ payload
readonly như thiết kế hiện hành. A3 khác A2 bởi release/image metadata đã pin;
giữ kernel/ABI/layout và shared-compatible data policy của lượt thử này.

## Verifier và tiêu chí đạt

- Kiểm đúng 11 boot IDs/slot selections, counter từng boot từ serial U-Boot
  cùng actual NOR; fault boots không có native health effect hoặc proof mới.
- Kiểm artifact/helper source/hash, signed candidate gate, actual images trước/
  sau từng install, native root/device identity và AArch64/256 MiB/hai MAC.
- Observation pin raw previous proof/install/activation/health, boot mới,
  A exhausted/B consumed, marker/order/tail và phép restore counter chính xác.
  Đối chiếu độc lập trên sector/file quiescent; không chỉ tin event `passed`.
- Recovery incident phải giữ original g2 job/target release A2 và running image
  B1. Chỉ boot 9 source health mới được nhận g2 revision 3; không suy candidate
  đang chạy/đạt từ health source, không sửa terminal install job history.
- Kiểm original operation window, exact intent/plan/receipt/good và revision
  chain qua source cold boot/next generation; không regrant intent cũ hoặc
  replay control. Giữ pending/deadline/recovery failure fail closed.
- So sánh persistent config/revision, polling/time/archive branch, hardware
  profile và identity digest qua mọi successful boot. Không xuất secret/raw
  identity trong report. Đây là shared-compatible preservation, chưa là COW.
- Cuối lượt đọc actual root images A3/B1, final NOR generation/marker/order/
  A3/B3/tail, journal closure không staging. Đo RAM sampled cùng phạm vi rõ,
  không gọi sampled PSS là peak/hard bound hoặc board resource guarantee.

Observer regression cần reject thiếu/duplicate fault boots, counter tự nhảy,
fault boot báo healthy, sai image/job/revision/marker, observation thiếu hoặc
không khớp proof. Test component/parser trước, một cohort QEMU sau batch;
không lặp full native matrix cho thay đổi chỉ ở harness/docs.

## Artifact, tài nguyên và giới hạn

### Bổ sung quan sát health trong install sau R3

R3 đạt boot A0/B1 và cold B1 đã native confirm; dừng trong signed install A2
vì `installed_tick` yêu cầu mọi snapshot `trial_candidate=true` tức thì. Audit
private-copy ext4 sau terminal cho thấy Manager/Runtime healthy, ba process
không restart; Connector có `time_ready=false`, Manager time vẫn valid. Chưa
biết đây là RPC timeout thoáng qua hay transport fence kéo dài; không gán
nguyên nhân sâu hơn khi chưa có bằng chứng. Install g2 intent/disarm đã durable,
chưa có install receipt; giữ negative cohort, không resume disk đó thành pass.

Phạm vi bổ sung theo ủy quyền tự động: helper quan sát LAB
`tests/integration/gateway_action_health.py`, caller gateway boot, khai báo
harness closure trong generation runner và regression Python. Sau current-slot
native confirmation, giám sát cùng PID/restart count qua inactive install.
Một health snapshot tạm thiếu chỉ được chờ tối đa **6 giây monotonic**, gồm
report cadence/reconnect và stable window hiện hữu; hết hạn, process chết/đổi
hoặc restart count đổi phải fail. Không dừng/reset deadline mỗi lần xuất hiện
snapshot degraded; chỉ kết thúc incident khi gateway báo trial-candidate thật.
Sau mỗi action phải chờ health phục hồi trước action/boot completion tiếp theo.
Không thay health producer, source freshness, native admission/proof, NOR
window, reader floor hoặc deadline/action timeout; event phục hồi không là
native health grant. Tối đa 16 incident mỗi boot, diagnostic có byte bound và
không lấy raw config/secret. Thêm bounded action-output diagnostic khi abort.

CP0 regression: transient phục hồi, outage quá hạn (kể cả tới hạn mới nhận
healthy), PID/restart thay đổi, process exit, repeated degraded không gia hạn,
final-action cần phục hồi và incident quota. CP1 Python + shell syntax; reuse
C++ Debug/ASan/ARM vì source/flags không đổi. Fresh QEMU cohort/package R3 đã
pin, giữ failure log và actual images R3; đo lại signature/hash/harness closure.
Nếu health không phục hồi trong bound, dùng diagnostic phân biệt time RPC/
clock/service lỗi trước khi lập scope sửa sâu hơn. Chưa gọi R3 là lỗi product
đã sửa hoặc báo fallback pass.

### Bổ sung sửa clock của updater sau R2

Trong file-backend loop, exit 4 sau `update_ready` chỉ có nhánh
`LinuxClock::now()` thất bại. Hiện bracket MONOTONIC/BOOTTIME/MONOTONIC dài hơn
2 ms bị từ chối ngay, kể cả bị scheduler ngắt trong QEMU. Sửa private helper
`apps/update-agent/lab_clock.hpp` và caller `lab_main.cpp`: thử tối đa bốn
bracket mới khi bracket quá dài; không dùng lại sample cũ, không tăng ngưỡng
2 ms, không gia hạn deadline hoặc đổi suspend policy. Syscall lỗi, timestamp
không hợp lệ hoặc đồng hồ lùi vẫn fail closed. Thêm deterministic regression
trong `tests/unit/update/lab_clock_test.cpp`, nối vào target confirmation tests
hiện có qua `tests/CMakeLists.txt`. Đây là scope bổ sung theo ủy quyền tự động;
không thay API/schema/wire hoặc migration persistent.

CP0/CP1: incremental Debug + ASan/UBSan đúng target/updater; regression clock
và process confirmation/file-backend. ARM64 chỉ build updater bị ảnh hưởng,
đóng package mới có provenance, giữ các application khác và helper đã đo.
QEMU dùng cohort mới, không tiếp tục disk R2 đã boot/có thể có partial install.
Giữ nguyên log lỗi gốc; cập nhật technical và SESSION với kết quả thực tế.

Trước prepare kiểm free space Windows/WSL và live session. Chỉ dọn extracted
staging tạo lại được của run đã terminal nếu cần; giữ actual images, NOR,
journal/log, manifest và source archive dùng làm evidence. Không restart chỉ
vì observation timeout; tiếp tục poll đúng process/handle còn sống.

Sau khi R2 đã terminal, dọn 10 thư mục extracted/staged/bundle-content tạo lại
được của `/var/tmp/sbk-edge-generation-fallback-r1`: thu hồi 1.689.653.248 byte
allocated trong WSL; hash/size toàn bộ 65 file cấp cao giữ nguyên. Actual disk,
NOR, journal, signatures, inputs và log được giữ. Record
`build/evidence/ota-post-confirm-fallback/qemu-r2/staging-cleanup.json` tách
khỏi nghiệm thu OTA. Không compact VHDX; số thu hồi WSL không đồng nghĩa ổ C
Windows tăng ngay cùng dung lượng. R3 và dependency/package dùng chung không
nằm trong phạm vi xóa.

Freeze source inputs, argv/toolchain/dependency, helper ELF/note, image/NOR/
record hashes, per-boot status và verifier độc lập. Update technical docs và
SESSION ở checkpoint; không tự commit/push. Kết quả này không đóng reader-first
rollout từ image cũ, COW Manager, GC/high-water, storage reservation/fault cuts,
physical power-cut, HIL hoặc production admission.

Gate tiếp theo đã được phân rã trong
[reader-first rollout](ota-reader-first-rollout-plan.md); mới có kế hoạch và
actual old ELF được pin/đo, chưa implementation hoặc old-reader execution.
