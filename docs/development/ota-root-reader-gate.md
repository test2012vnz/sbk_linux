# Root journal reader contract và offline ELF measurement

Triển khai theo [plan C3C](ota-root-reader-gate-plan.md). Đây là NOR QEMU LAB family,
không là production admission, chữ ký hoặc bằng chứng fallback đọc được dữ liệu
thực. C3C1 cung cấp declaration/parser/assessment và phép đo executable.
[C3C2A](ota-root-slot-readers.md) đã nối actual slot source và health-journal gate,
đã đạt QEMU same-reader health-owner checkpoint; signed-candidate install gate và rollout
proof thuộc C3C2B–3, chưa được nhận là hoàn tất.

## Declaration trong executable

Root helper chứa ELF64 little-endian PT_NOTE có owner `SBKEDGE\0`, type0x53424b52,
descriptor JSON `sbk.edge.qemu.root-journal-support` version1, family
`sbk.edge.qemu.nor-journal`. Section `.note.sbk.edge.root-readers` được linker đưa
vào PT_NOTE; kiểm thực tế và sau strip là gate checkpoint, không suy từ attribute.
Query đúng một argument `--reader-support` in cùng compile-time descriptor cộng
newline trước Root/bootstrap/device/state checks. Thêm argument không vào query;
các mode owner/updater vẫn có Root/QEMU LAB checks. Query không cấp quyền.

Sáu format IDs và read/write range hiện hành:

| Format ID | Read | Có thể ghi |
| --- | --- | --- |
| sbk.edge.native-health-admission | 1 | 1 |
| sbk.edge.nor-guard-lab-intent | 2–4 | 2–4 |
| sbk.edge.nor-guard-lab-receipt | 2–4 | 2–4 |
| sbk.edge.native-health-gc | 1–2 | 1–2 |
| sbk.edge.nor-guard-lab-no-effect | 1 | 1 |
| uboot_signed_install | 1–2 | 1–2 |

`uboot_signed_install` là event ID trong installed receipt hiện hữu, không thêm
trường format/migration vào receipt. Ranges là family ceiling bao gồm các LAB
path cũ còn hỗ trợ; native healthy path vẫn ghi intent/receipt4 như trước. Writer
disabled phải ghi `write:null`, không suy từ thiếu field hoặc inventory absent.
Mỗi range liên tục, endpoint integer1..65535; own read phải chứa own write. Exact
six IDs, fields, duplicate keys kể cả escaped keys, type/version/family được
validate; không chấp nhận trailing NUL, BOM, trailing document hoặc descriptor
>4096 bytes. Không signature/authentication từ declaration này.

## Pure compatibility assessment

`root_journal_readers::assess` nhận candidate/current/fallback theo index0/1/2,
exact six inventory facts có stable format ID. `present:nullopt` nghĩa là đã
kiểm chắc chắn không có format đó; không biểu diễn unknown bằng absence. Unknown
inventory/missing declaration không được xem là compatible. Mỗi reader phải đọc
actual range và mọi prospective writer range của cả ba phía, kể cả inventory
absent; disabled writer không bỏ read requirement. Incompatible đã chứng minh
không bị missing declaration khác đổi thành compatible; diagnostics tối đa16.
Manually constructed Support cũng validate lại, không chỉ tin parser.

Đây chỉ là assessment cho Root NOR LAB family. Không tự chứng minh catalog các
owner khác đầy đủ, không migrate/xóa dữ liệu, cấp Root quyền ghi hoặc cho phép OTA.
Shared data rollback phải giữ tổng các gate owner đã có, không thay bằng subset.

## ELF và phép đo file

C++ `elf_note` là pure byte parser; Python `ota_root_readers` cung cấp offline
parser tương ứng và `measure(path,machine=183)` cho packaging. Chỉ ELF ET_EXEC/
ET_DYN, machine ARM64(183) hoặc native x86_64(62) và đúng expected machine nếu caller
chỉ định. Không dùng section table hoặc execute input. Program headers tối đa128,
offset/alignment/arithmetic bounds được kiểm; tổng PT_NOTE data tối đa64KiB,
descriptor tối đa4KiB. Duplicate target note, malformed/truncated segment hoặc
unknown support trả unavailable/exception; không guess reader legacy.

`measure` mở regular executable với NOFOLLOW/NONBLOCK/CLOEXEC; reject hardlinks,
group/world write và file lớn hơn128MiB (bao gồm host debug ELF). Note đọc bounded,
whole-file SHA stream64KiB trên cùng fd. So inode/size/mode/UID/GID/link count/
mtime/ctime của fd trước/sau và path sau đo; thay file hoặc nội dung trong lúc đo
phải fail. Không follow leaf symlink, không mở FIFO để chờ data, không chạy input.
Đây chưa là authenticated path walk từ readonly slot: assembler C3C2 phải bind
ancestors, actual slot/image/hash/signature/ABI; không tin JSON do caller gửi.

Kết quả measurement version1 bind fixed `bin/rauc-health-owner-lab`, file size/SHA,
raw descriptor SHA và decoded support. Chưa ghi metadata đó vào signed images
trong C3C1; không được nhận phép đo host này là actual startup/install gate.

## Kiểm thử và giới hạn

Grouped native CP1 build Root helper và `sbk-edge-root-journal-reader-tests`, chạy
direct GTest, `ota-root-journal-reader-files` và `ota-rauc-health-owner-contract`.
Contract kiểm actual ELF/readelf, strip giữ note và exact query ở UID không đặc
quyền. Python fixture là fake ELF có note, được đo mà không execute; malformed
ABI/count/offset/size, duplicate note/key, writer floors/known absence và file
race là boundary cases. [Checkpoint C3C1](ota-root-reader-gate-checkpoint.md) đã đạt
24 native +24 ASan/UBSan cases,10 Python file cases và3 actual native process
cases. ARM64 helper build/strip/measurement cũng đạt; chưa execute ARM hoặc chạy
full-system QEMU, chưa có actual slot/install source gate trong checkpoint này.

Không đổi wire, journal/receipt/outcome/GC schema hoặc dữ liệu đã lưu. Legacy thiếu
note là unknown; reader-first bridge/rollout cần scope và evidence thực tế tiếp
theo. C3C2A đã capture actual installed A/B và gate health-journal/GC/admission/
recovery/grant; actual signed candidate trước inactive write, cross-version/
reciprocal update và cross-boot unresolved sector vẫn mở. Không full matrix sau
vòng nhỏ, không board/tunnel/host block write.
