# RL09 — triển khai reader trước writer qua OTA

## Trạng thái04/12/2026

Supported baseline hiện là exact OTA Owner9dc đã qua pre-confirm source recovery
và post-confirm fallback R9 theo [quyết định baseline](ota-supported-baseline-decision.md).
Native COW model/import/registry/worker/IPC và [directory factory](config-branch-directory-factory.md)
đã đạt checkpoint riêng; actual COW reader rollout/protected selection chưa có.
Giai đoạn kế tiếp phải đo/kiểm đúng Manager cùng Root executable trong các
installed slot, nối startup chọn physical branch và global reset/capacity16,
rồi mới cho writer. Factory hoặc manifest declaration không thay actual reader
proof. Các mục O/R/W bên dưới là thiết kế/negative legacy spike của install
journal trước baseline này, không phải evidence COW reader đã hoạt động.

## Lịch sử legacy spike và thiết kế install reader

Sau legacy spike: đường O v5 trong tài liệu này chưa đạt recovery gate và
được giữ làm thiết kế/lịch sử, không triển khai codec bridge để né lỗi O.
Thứ tự P0 tiếp theo theo [supported baseline decision](ota-supported-baseline-decision.md):
nghiệm thu baseline phục hồi trước, rồi chốt reader-first cho schema COW thực.

Trạng thái: thiết kế dựa trên source, chưa code hoặc test pass của reader-first.
Gate [post-confirm fallback R8](ota-post-confirm-fallback-qemu-checkpoint.md) đã đạt CP2;
tiếp theo kiểm actual O executable/recovery trước codec bridge.
Spike có [kế hoạch riêng](ota-legacy-recovery-spike-plan.md). Post-R2 đã hoàn
tất6actual boot với O v5: B1 được native confirm, ba startup fault rồi source
A0 reject `install NOR primary scope`; journal/NOR không đổi. Experiment exit0
nhưng recovery_supportedfalse, đã freeze98artifact/5diskhash. Đây là native
negative evidence, không còn chỉ suy từ source. Pre-R3 terminal watchdog,
pending intent/no plan/receipt/NOR unchanged; pre-confirm experiment vẫn
incomplete, không suy exact native reason. [Technical](ota-legacy-recovery-bootstrap.md).
Giữ nguyên frozen source/binary/image R8; cấu hình vẫn RAM 256 MiB/hai
Ethernet WAN/LAN, chưa tunnel/board/HIL hoặc production admission.

Đã pin actual Owner v5/tám format từ readonly `release-A0.ext4` của R7:
image SHA `9d334a988203bd85fc7c5d9c1a30f71c03b4d6f83d692fbce788a0a1ca21b57f`,
helper 21.147.232 byte SHA
`cf6d6530e9149e8c54d661ba21a5e809560dce11621cd9c8e41f3c2c074a0901`.
Đối chiếu hash/size với `inputs.json` gốc, đo ELF note và kiểm image nguyên
hash sau extraction. Evidence `build/evidence/ota-post-confirm-fallback/reader-first-old/`.
Measurement đầu từ chối mode 0600 đúng contract executable; sau khi đối chiếu
artifact gốc, đặt owner read/execute để đo, không chạy ELF. Static measurement
không chứng minh old executable parse candidate hoặc rollout đã hoạt động.

## Vấn đề cần giải quyết

Checkpoint fallback hiện dùng Owner note v6/chín install format ở cả hai
slot từ đầu. Nó không chứng minh nâng cấp được một cặp slot cũ note v5/tám
format. `rauc_journal_readers.hpp::parse_install` hiện yêu cầu v6; floor mới
đòi peer đọc và khai báo writer của cả chín format kể cả khi format thứ chín
chưa tồn tại. Candidate W mới từ source O cũ phải bị từ chối, không bỏ gate
để làm rollout thuận tiện.

Parser declaration đã hỗ trợ `write:null`, nhưng scanner hiện chỉ nhận một
install note/type và không có capability activation theo retained readers.
Chỉ build một bridge có parser mới nhưng v5 note cũ không đủ: reader mới không
có bằng chứng ELF về format thứ chín. Chỉ tắt writer mới vĩnh viễn cũng không
đủ: khi writer mới hỏng và trở về bridge, bridge cần ghi observation của boot
fallback rồi xác nhận health, không được âm thầm bỏ bước này.

## Mô hình release dự kiến

| Release | Khả năng đọc | Khả năng ghi và điều kiện |
| --- | --- | --- |
| O: artifact cũ đã freeze | Tám format/v5 | Tám format cũ; không hiểu observation |
| R: bridge | Tám format cũ + observation v1 | Baseline tám format; observation chỉ khi chứng minh mọi slot còn được boot đều đọc được nó |
| W: writer mới | Chín format | Chín format, vẫn kiểm full actual reader floor trước mutation |

R cần baseline ELF note v5 mà O hiểu, cộng extension note có type/format riêng
cho khả năng đọc/ghi có điều kiện. Baseline note chỉ mô tả writer hoạt động
trong cohort legacy. Extension bind baseline raw digest, full helper ELF,
format/range và prerequisite `all_retained_slots_read`; không là runtime
boolean hoặc path do caller cung cấp. Number/type và JSON exact keys của
extension sẽ được chốt trong CP0 codec, không giả định đã có wire này.

Binding full ELF là **kết quả scanner đo actual file**, không là hash tự nhúng
trong chính ELF. Extension chỉ pin raw baseline-note digest và capability/
prerequisite; scanner giữ cả raw note cùng full ELF digest trong một measured
artifact, kiểm file descriptor/name stamp không đổi. Không thiết kế trường
self-hash ELF vì sẽ tạo vòng phụ thuộc, không thay bằng hash manifest chưa
đối chiếu actual file. Candidate signature/image binding được kiểm ở tầng
install trước khi dùng phép đo làm admission evidence.

Owner R **phải** dùng gate thực để enforce prerequisite. Khi còn O trong tập
slot có thể boot, R không ghi observation hoặc định dạng mới. Khi cohort đã
chỉ còn reader R/W được đo, extension cho phép activation của format mới.
Không đánh giá extension từ metadata manifest đơn lẻ, bỏ qua staged writer
hoặc hạ declaration để né floor. W không kèm baseline legacy gây hiểu nhầm
cho O rằng W chỉ có thể ghi tám format; O phải tiếp tục từ chối W trực tiếp.

Scanner mới đo/giữ cả hai raw note và actual ELF digest; nếu có baseline và
extension thì kiểm subset/binding chính xác, reject duplicate/conflict/unknown
required capability. Scanner O đã freeze chỉ bỏ qua note type chưa biết và
vẫn kiểm baseline duy nhất. Cần xác minh hành vi này bằng **old executable
thật**, không chỉ copy parser vào test mới.

## Trình tự cần kiểm chứng

1. Cặp O/O boot nguồn O; direct signed W bị reject trước journal/NOR/install
   mutation. Candidate R có truthful legacy baseline được O chấp nhận.
2. Cài R vào inactive slot và thực sự boot R. Peer còn O: source/cold health
   dùng format cũ; mutation observation bị chặn. Không bật format mới do chỉ
   một service/slot đã được nâng cấp.
   Phải thử cả startup failure của R **trước confirm** và fallback về O
   **sau confirm R nhưng trước khi thay O**. Source archive R7 đã đối chiếu
   hash cho thấy O capture history/plan và kiểm activation lineage; chỉ thấy
   ELF note đọc được tám format chưa đủ chứng minh O phục hồi được các trạng
   thái này. Dùng actual O binary/image và raw journal/NOR, kiểm service health,
   khả năng tiếp tục update và không regrant operation cũ. Nếu O không phục
   hồi được thì rollout path chưa đạt: cần thiết kế đường recovery/bridge khác
   trước implementation cuối, không bỏ case hoặc nhận O/O→R/W pass thay nó.
3. Từ R, cài W thay O. Preflight đo R đang chạy và W candidate có chữ ký, không
   execute candidate. Trong khi target vẫn O/partial image, prerequisite ghi
   format mới chưa đạt. Chỉ sau readback full target W/slot identity và các
   native gates mới có cohort R/W hợp lệ. Có thể triển khai R/R trước nếu
   release policy chọn, nhưng không bắt buộc thêm một install chỉ để có R/R.
4. Boot W, confirm/cold boot; ghi format mới theo authority bình thường. Ép
   failed startup có khai báo; bootloader thật trở về R. R đo peer W và actual
   journal, ghi observation đúng original job/image và confirm source; không
   đổi terminal candidate job history.
5. Cold R và cài generation tiếp. Kiểm old O vẫn không đọc được branch mới
   hoặc bị vô tình đưa lại làm retained slot. Manual downgrade/image drift/
   thiếu note phải fail closed trước grant, không xóa record mới để né lỗi.

Tập retained reader lấy từ actual slot/layout/boot facts, không từ danh sách
client tự khai. Cặp source/candidate chỉ là cohort tương lai trong preflight;
không coi candidate chưa cài hoàn chỉnh là reader đang tồn tại. Publication
format mới phải kiểm lại **cả hai image hiện có** ngay trước effect, giữ
lease/CAS/original deadline và mọi input scope. Không giữ kết quả activation
capability qua thay image/boot/owner hoặc native context hết hạn.

## Phạm vi source dự kiến

- `tests/lab/rauc_journal_readers.hpp`, `rauc_root_reader_note.cpp`:
  baseline/extension codec và merged capability có điều kiện, không bỏ floor.
- `tests/lab/rauc_reader_source.hpp`, `rauc_reader_inventory.hpp`, candidate
  reader/wire: đo actual note/ELF, pin binding, giữ evidence của old/new.
- `rauc_generation_source.hpp`, `rauc_health_native.hpp`, fallback publisher,
  install/trial callers: explicit policy theo measured capabilities. Không
  fallback sang mock hoặc âm thầm bỏ observation để báo source healthy.
- Target bridge riêng ở `tests/CMakeLists.txt`; artifact W bình thường không
  giả baseline. Test target chỉ tạo LAB files/images, không block host.
- Python root-reader packager/scanner và QEMU generation fixtures: đo/đóng gói
  đúng artifact, source/archive/command/hash riêng, giữ scenario R4 bất biến.

Compatibility: giữ nguyên baseline v5 byte schema và existing v6; extension
có namespace/version riêng. Bản cũ không được forced parse format mới. Mọi
writer phải có declaration đúng với policy đã enforce, cùng full actual peer
floor; cần review điều kiện này trước implementation để không under-declare
potential writes. Chưa có data COW hoặc migration business config trong scope.

## Checkpoint và điều kiện đạt

### Gate sớm: recovery của executable O đã freeze

Đối chiếu source ZIP v5/R7 (SHA đã pin ở evidence old-reader) cho thấy một
rủi ro độc lập với codec note: `rauc_generation_source.hpp::capture`, dòng
99–101, khi có last-good thì gọi strict `stamp(sector,{running})` **trước**
kiểm matches_boot. Sau failed startup, U-Boot có thể chọn source nhưng vẫn
giữ candidate đầu BOOT_ORDER. O cũ chưa có observation/promotion cho peer
exhausted; đường source này có thể reject trước native health. Các nhánh
plan trước đó cũng phải được kiểm, không suy chỉ một đoạn source là kết quả
chạy executable thật. Inference này đã được actual post-R2 xác nhận ở nhánh
post-confirm source; không suy nó bao phủ mọi branch hoặc chứng minh rollout
không thể thực hiện bằng một cơ chế bootstrap/recovery khác.

Trước khi đầu tư codec bridge, chạy compatibility spike riêng dùng actual
O binary/images, journal tám format và bootloader thật: startup fault trước
confirm và source fallback sau confirm, kiểm exact rejection/receipt/NOR.
Đã đọc main() trong frozen source O: `--reader-support` chỉ in support_text
của chính executable rồi return0 trước Root/context guard; không nhận đường
dẫn candidate hoặc parse peer. Chạy mode đó chỉ chứng minh O executable chạy
được, không đạt gate actual O đọc R/W. Phải dùng native Owner `--serve` với
paired image/boot/startup context thật và quan sát gate trước mutation; không
thêm API vào O đã freeze hoặc dùng parser mới đóng vai binary cũ.
Không sửa O đã freeze hoặc chuyển source sang file/mock health để lấy pass.
Nếu O thật không phục hồi được, phải thiết kế đường bootstrap/recovery có
bằng chứng và giới hạn phiên bản rõ trước rollout cuối; extension note của
R không tự sửa executable O còn nằm trong slot. Không bỏ hai case này hoặc
đóng reader-first chỉ từ parser/baseline gate pass. Spike thực hiện sau khi
R8 terminal/freeze, không đổi frozen cohort đang chạy.

CP0 codec/model: parser bounded, dual-note binding, legacy subset, unknown/
duplicate/conflict/null writes; simulated O/O, O/R, R/R, R/W và image bị đổi.
Thêm counterexample bridge chỉ-read không thể confirm source và gate chặn
conditional writer khi chưa thay old target hoàn chỉnh. Không nhận metadata
simulation là bằng chứng rollout thật.

CP1 actual ELF/native: build bridge/W theo batch, kiểm Debug/ASan các component
liên quan, chạy O reader executable đã freeze trên image R/W và reader mới
trên O/R/W. Cùng lifetime/cap/memory bounds, source manifest và no-pending.
Chỉ nâng mức TSan nếu đổi concurrency; không full matrix sau mỗi sửa nhỏ.

CP2 QEMU: RAM256 MiB, đúng hai NIC, signed install O→R→W, actual boot/cold,
format publication, failed startup, fallback R, source health/cold/install tiếp.
So raw journal/NOR/proof/images, hardware/config/polling/time/archive/identity
digest và report incident. Fault cuts trước/sau image verification/capability
activation phải không để old reader boot vào journal ngoài khả năng đọc.

Technical component và SESSION đi cùng source/evidence. Rollout chỉ ghi đạt
sau old executable và QEMU sequence đều có bằng chứng; không đóng RL09,
COW/GC/storage reservation/power-cut/board/HIL chỉ từ bridge build thành công.
