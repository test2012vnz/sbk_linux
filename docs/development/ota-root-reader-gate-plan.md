# C3C — root journal reader gate và rollout

Ngày02/12/2026, theo quyền tự lập kế hoạch/triển khai P0 đã được duyệt. Đọc kế
hoạch tổng §13 và [C3B2](ota-no-effect-native-checkpoint.md). Kế hoạch ghi trước
source; không board/tunnel/host block write hoặc commit/push tự động.

## Vấn đề và mục tiêu

Root hiện ghi intent/receipt4, outcome1 và GC2 trong shared data. Fallback không
đọc được chúng có thể mất health confirmation. Existing storage_support trong
release manifest đã có prospective writer/read floors, nhưng native NOR LAB path
chưa capture/bind Root helper reader declarations và chưa gate các lần ghi này.
Không thêm một declaration hoặc support=true rồi coi đó là signed/native proof.

Mọi reader candidate/current/fallback phải đọc được actual inventory và mọi
prospective version mà các writer có thể tạo. Thiếu/unknown reader, extra/missing
format, unsupported note hoặc sai helper/image binding phải fail closed trước
Root journal mutation; install preflight cũng phải dùng candidate/current/fallback
source thực trước inactive write. Note/capability parser không tự cấp admission.

## Nhóm thực hiện

1. **C3C1 contract và executable declaration.** Root helper có ELF PT_NOTE riêng,
   closed format/version/family, sáu format IDs: admission1, intent2–4, receipt2–4,
   GC1–2, outcome1, installed receipt1–2. Read/write ranges khai riêng, writer có
   thể disabled rõ ràng cho bridge release; không suy từ version đang trên disk.
   Note reader bounded, không execute candidate. Pure assessment kiểm observed
   exact set/known absence, writer floors ba phía và unknown/incompatible rõ ràng.
   Root --reader-support exact mode chỉ in compile-time contract, không Root
   bootstrap/device access. Native unit/process/readelf/strip checks khóa note
   với output và giữ Root gate cho các mode còn lại.
2. **C3C2 actual sources và apply gate.** Image chứa helper path/size/hash và raw
   note digest, được full image/signed bundle binding bảo vệ. Native assembler
   đọc current/fallback file từ image đã verify qua platform read-only adapter,
   không dùng caller flag hoặc execute firmware khác. Root scan actual protected
   journal theo cùng lease, gate prospective writes trước GC/admission/recovery
   và recapture ngay trước grant. Candidate source/install preflight phải bind
   declared support tới actual artifact trước inactive write; không bỏ Root owner
   khỏi required set của storage assessment để xanh.
3. **C3C3 QEMU rollback proof.** Same-reader positive giữ confirm/no-effect/recovery
   hành vi. Actual legacy helper thiếu note hoặc fallback không đọc outcome/GC2
   phải bị chặn trước write, giữ raw shared state/NOR/inactive image theo đúng
   gate đang thử. Có manifest/note/hash mismatch cases, reader-first rollout và
   update qua lại với config/archive giữ nguyên khi đủ evidence. Không nhận
   metadata-only pass là actual fallback reader proof.

C3C1 dự kiến thay tests/lab/rauc_journal_readers.hpp, ELF note source riêng,
rauc_health_owner_lab.cpp exact query mode, tests/unit/update/root reader cases,
Python ELF reader/staging tools, tests/CMakeLists và technical/SESSION. Sau đó
C3C2–3 thay Root native source/owner/install/image packaging, protected metadata/
schema, integration coordinator/runner/verifier và release owner capture phù hợp.
Giữ wire1/2, durable records4/outcome1/GC1–2 trong nhóm1; không migration shared data.

## Kiểm thử và tương thích

Gom nhóm1 trước native CP1: closed/duplicate/truncated/misaligned ELF notes,
unknown versions/ABI/bounds, own writer/read mismatch, old reader floor, absent
format vẫn kiểm prospective writers, exact required set, declaration bị bỏ/đổi,
query không đặc quyền và strip vẫn giữ note. Parser không I/O/crypto admission.
Nhóm2–3 mới ARM/actual QEMU256MiB/two Ethernet và raw audit. Reuse unchanged
components; không full matrix mỗi chỉnh sửa, C3 milestone mới chốt full checks.

Legacy không có declaration không được mặc định hỗ trợ. Chưa deploy board thật,
baseline sản phẩm có thể provision reader-capable image từ đầu; nếu phải nâng
prototype/fleet cũ thì cần reader-first bridge hoặc recovery có evidence riêng,
không tự sửa fallback active slot hoặc giả old code đọc được format mới. Root
journal đang LAB-specific: không quảng bá format này thành production contract
chỉ bằng đổi tên hoặc thêm manifest. Cross-boot unresolved sector/normalization,
redundant NOR/powercut, production install/admission/service recovery/storage
pressure, full matrix và board/HIL còn gate tiếp theo của OTA/P0.

## Tiến độ đã kiểm chứng

Nhóm1 đạt CP1 R2: declaration/assessment/ELF/file boundaries, native query không
đặc quyền, strip giữ PT_NOTE,24 native và24 ASan/UBSan cases,10 Python/3 actual
native contract cases. ARM helper build/strip/measurement đạt; chưa execute ARM
hoặc chạy full-system QEMU. [Checkpoint](ota-root-reader-gate-checkpoint.md) và
[technical](ota-root-reader-gate.md) tách rõ contract/measurement với authority.
Tiếp tục nhóm2 actual current/fallback/candidate sources và gate trước các lần
ghi; nhóm1 không được dùng làm bằng chứng rằng Root/install gate đã được nối.

C3C2A đã nối actual installed A/B readonly sources và health-journal gate, đạt
native39/ASan39,4 contract groups và QEMU256MiB/two NIC A→B(no-effect)→fallbackA→coldA,
raw audit/9 offline corruption sets. [Checkpoint](ota-root-slot-readers-checkpoint.md)
không nhận gate sau install là admission trước inactive write. Tiếp tục
[C3C2B signed candidate](ota-root-candidate-reader-plan.md), rồi C3C3 legacy/
reciprocal/repeated update. Production/powercut/unknown GC stage còn gate riêng.
