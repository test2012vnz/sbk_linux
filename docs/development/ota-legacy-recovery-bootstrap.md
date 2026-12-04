# Bootstrap lab để chạy native Owner cũ

Đã triển khai CP0 trong `tools/qemu/ota_legacy_recovery.py` cùng test/CMake.
Đây là một phần của [spike recovery](ota-legacy-recovery-spike-plan.md).
Actual O --serve đã chạy; post-R1 chứng minh native rejection ở source,
chưa nghiệm thu old recovery/reader-first. Xem kết quả và giới hạn bên dưới.

## Contract và ownership

`build_initramfs(destination, members, executable=...)` nhận absolute output
trong resolved parent, dict tên→immutable bytes và tập executable. Tên là
relative ASCII path tối đa128ký tự/8level, không dot-component/backslash,
absolute path, file/dir collision hoặc subtree của console. Bắt buộc init
và bin/busybox0755; file khác0644 trừ explicit executable set. Giới hạn
64file,128entry sau suy directory,6MiB/file,8MiB expanded và4MiB compressed.
Expanded budget kiểm trước tạo buffer; không unbounded allocation.

Newc070701 có UID/GID/mtime0, inode riêng/nlink1 cho regularfile, directory0755,
cố định dev/console character5:1/0600. Không cho caller thêm node/symlink/
hardlink tùy ý; console chỉ là archive bytes, không tạo device trên host.
Format/padding/trailer theo [Linux kernel documentation](https://www.kernel.org/doc/html/latest/driver-api/early-userspace/buffer-format.html).
Gzip mtime0 và thứ tự xác định; không thêm cpio/package dependency.

Artifact ghi private temporary cùng parent, fsync rồi link no-replace và
fsync directory; cleanup temporary mọi đường. Existing output/symlink giữ
nguyên, parent alias bị reject. Nếu lỗi durability sau publish, caller phải
inspect output trước retry, không coi exception là chưa có file. Metadata
trả hash/size/count với production_admissionfalse; không là xác minh ELF/ABI
hoặc native authorization. Runner phải pin actual ARM64 busybox, kernel,
old image/ELF và dynamic closure riêng.

`legacy_boot_script()` tạo overlay riêng từ paired-kernel/transient script;
default script không đổi. Tải initramfs trước saveenv/counter mutation, giữ
length bằng Hush local, khôi phục fileaddr/filesize trước saveenv để loader
scratch không vào NOR. Handoff dùng ramdisk_addr_r:length. Loader lỗi hoặc
handoff anchor khác expected thì fail. Địa chỉ RAM/boot thực phải kiểm CP1;
text unit không chứng minh U-Boot/kernel đã thực thi. Không đổi journal/
reader note/health/deadline hoặc production API/ABI.

## CP0 đã kiểm chứng

WSL Ubuntu24.04: bootstrap **7/7unit**, không skip. Libarchive.so.13 đọc
độc lập compressed archive, xác minh content/mode/UID/GID/mtime/nlink và
console metadata. Kiểm reproducibility giữa hai dict order, unsafe path,
console subtree, file/entry/expanded/compressed cap, no-replace/symlink và
handoff guard đều đạt. Test dùng sentinel busybox chỉ để kiểm serialization,
không phải runnable ARM64. Libarchive test skip nếu library không có; host
của checkpoint này có library và không skip.

Generation/health policy35/35 đạt. CMake đăng ký ota-legacy-recovery-bootstrap,
CTest **1/1group** đạt; reconfigure qua target help, không compile C++/ARM
hoặc full matrix. Evidence `build/evidence/ota-legacy-recovery/bootstrap/`
gồm checkpoint.json, exact source hashes/argv và logs.

```sh
python3 -B tests/unit/update/qemu_legacy_recovery_test.py -v
ctest --test-dir <native-build> -R '^ota-legacy-recovery-bootstrap$' --output-on-failure
```

Các kết quả trên là checkpoint CP0. CP1 bên dưới đã bổ sung guest/runner;
chưa dùng kết quả CP0 để nhận native O hoặc old recovery pass.

## CP1: guest và native callback đã triển khai

Initramfs static ARM64 busybox từ baseline cũ mount đúng slot root ro,noload,
stage harness vào tmpfs/run rồi readonly bind, move dev/proc/sys và switch_root.
Old root image/helper/apps/kernel không bị thay. Harness bind readonly
configs/packaging/tests fixtures của old root, không copy credential thành
nguồn cạnh tranh. Scope JSON closed schema/case/version và Owner SHA cố định;
kiểm readonly/root/ARM64/actual slot/RAM/two NIC ở guest.

`gateway_image_boot.py --qemu --legacy-recovery-lab` là opt-in test; native host
không nhận flag. Composition có keyword-only generation_context/native_confirm,
defaultNone giữ luồng hiện hữu. Provider legacy chỉ chọn scenario/actions;
actual frozen `/bin/rauc-health-owner-lab --serve` tự xác minh native facts.
Không dùng parser mới đóng vai O hoặc chuyển source sang file health. Factory
A0/g0 dùng bootstrap file gate riêng như trước; source/g1 bắt buộc native Owner.

State/fault schedule lưu ngoài Root journal. Pre-confirm fault một lần vì
activation chỉ cấp1attempt; post-confirm cần proof B1 thật rồi fault3lần.
Kernel boot UUID/root/counters/sector snapshot và RAM/NIC được quan sát mỗi
boot. Callback ghi before/after Root namespace/NOR và service PID/health.
Chỉ hai native rejection cụ thể của O được phân loại unsupported ở source.
NOR phải không đổi và existing Root record không được sửa/xóa. Admission và
intent mới, đúng current boot/native digest/job/image/deadline, được giữ lại
và báo pending; không gọi journal unchanged khi đã thêm record. Không cho
plan/receipt/unknown record trong delta của rejection. Timeout/clock/generic
error là experiment chưa đạt. Không xóa pending transaction để lấy pass.

Runner dùng fresh private files, original signed payload và source image
A0/B1/A2 đã pin. Factory inactive B tạo từ staging cũ đã đối chiếu closure,
khác B1 trước install thật. RTC fixture nằm trong validity của original lab
leaf certificate; vẫn kiểm chữ ký/thời hạn, không dùng time override ở mode
thường. Hai cohort trước/sau confirm có argv/source manifest/sourceZIP riêng.
Exit0 của experiment không tự là recovery pass: report phân biệt
probe_completed, recovery_supported và reader_first_rollout_verifiedfalse.

## Kết quả CP1 hiện tại

Shell syntax đạt,12unit bootstrap/selector/closure đạt, generation policy35/35
đạt. CTest bootstrap + default gateway-image-startup-process đạt2/2 trước
closure fix; sau fix CTest bootstrap1/1 đạt. Default composition không đổi
kể từ phép kiểm default. Không compile C++/ARM hoặc full matrix.

Pre-R1 đã boot kernel/initramfs và vào old root, nhưng thiếu module
nb03_iec104_master ởtests/qemu nên dừng trước gọi O. Freeze8artifact/5diskhash,
originalinputs nguyên hash; không gọi là old recovery failure. Manifest R1
thiếu common driver, supplement chỉ đo sau terminal, ghi rõ giới hạn.

Đã sửa closure bằng AST transitive qua integration/qemu, giữ relative path,
reject local import ambiguous/relative/outside và trần48module/512KiB mỗi
source. Không flatten tên hoặc fallback ngầm sang old test modules. Driver
cũng được pin explicit trong manifest mới. Pre-R2 và post-R1 đã terminal1,
không còn VM đang chạy. Pre-R2 raw-audit signed install/một fault, source A0
A1/B0 chạy actual O --serve, reader gate v5 compatible, Main214; host watchdog
900s kết thúc trước kết quả. Quiescent audit trên bản sao cho thấy admission+
intent mới, chưa plan/receipt, NOR còn before. Exact proposal hash chỉ khớp
BOOT_ORDER B A cho running A, trong khi strict after-stamp đòi A B. Đây là
deduction từ source/raw hash; pre-R2 chưa thu được native stderr reason.

Post-R1 có B1 native confirmation thật rồi ba fault startup. Source A0
chạy actual O và reject `install NOR primary scope`; Root journal/NOR không
đổi, services healthy. Guest wrapper để LegacyRejected thoát do __main__ và
named import tạo hai class identity: native negative outcome đã có bằng chứng,
nhưng toàn experiment chưa hoàn tất/report. Freeze pre-R2:30artifact/5image;
post-R1:83artifact/5image; original inputs không đổi.

## Checkpoint harness R3

Đã alias entrypoint vào named module trước callback import và thêm observer
keyword-only/defaultNone trong gateway_rauc_health. Observer chỉ nhận fixed
status fields, native start binding và hai known request-error code; unknown
stderr được thay bằng `other`. Legacy observer deduplicate, giữ tối đa16event.
Known source request rejection thoát qua finally cleanup/reap Owner/Main rồi
mới đọc raw state; không gia hạn deadline hoặc đổi native Owner/image.
Native SHA là digest của captured native material, không phải SHA của JSON
admission; so đúng digest giữa start event/admission/intent/proof.

Host verifier độc lập đối chiếu raw rejection delta. Nhánh positive bắt buộc
scoped confirmation cùng boot/slot/job/operation, raw intent/receipt/plan/good,
image pair, predecessor revision, native digest và deadline tối đa1000ms.
Không suy recovery pass chỉ từ boolean guest hoặc exit0.

CP1 chọn lọc đạt **17unit +35generation policy**, CTest **3/3group**, gồm default
gateway-image-startup-process. Audit lại frozen post-R1 B1 proof (proposal
reconstruct khớp exact historical receipt hash, không phải readback mới) và
pre-R2 pending delta đạt; original images giữ nguyên. Evidence tại
`build/evidence/ota-legacy-recovery/harness-r3/`. Lần audit đầu phát hiện giả
định sai về native SHA; đã sửa theo contract captured digest và kiểm lại.
Không compile C++/ARM/full matrix. Fresh pre-R3/post-R2 là bước CP2 tiếp theo,
không resume các disk lỗi. R8/original v5 giữ nguyên; reader-first vẫn mở.

## Post-R2 đã hoàn tất: old recovery không được hỗ trợ ở ca đã thử

Natural exit0 sau **671,427s**, đủ6boot: signed install/activation B1, native
B1 confirmation, ba startup fault thật rồi source A0. Host raw-audit0–5 đạt,
bao gồm B1 scoped proof + intent/receipt/plan/good với actual boot/image/NOR.
Actual old O --serve ở source reject `install NOR primary scope` trước
admission; before/after journal và NOR nguyên, không thêm pending operation.
Wrapper identity đã được kiểm end-to-end, không còn exception thoát wrapper.

`probe_completed=true` và `recovery_supported=false` là hai kết quả riêng.
Không gọi đây là recovery pass hoặc reader-first pass. Freeze **98artifact,
5owned image hashes**, source/old baseline/payload/kernel nguyên hash; evidence
`build/evidence/ota-legacy-recovery/post-r2/`. Source boot UUID
`32a01ad4-2a33-4e73-bdfe-4036dea2d076`; sampled MemAvailable127404KiB và max
all-process PSS68707KiB không phải peak hoặc production reservation.

Pre-R3 đã terminal1 do host watchdog900s ở source. Actual old Owner/Main đã
start; observer ghi unclassified request-error (`other`) và Main pending.
Freeze30artifact/5diskhash, original inputs giữ nguyên. Audit disposable copy:
admission+intent mới, chưa plan/receipt, NOR khớp before; operation
`5d7c76cdf03d6029eead331c1722922a`, boot
`954707c1-b528-4060-8ef4-ad453003cb46`. Existing Root records nguyên hash,
services còn healthy. Evidence `build/evidence/ota-legacy-recovery/pre-r3/`.
Đây là incomplete experiment, không phải recovery_supportedfalse hoặc exact
native rejection. Không tăng deadline/rerun để gọi nó là pass; post-R2 là
negative evidence độc lập cho post-confirm branch. Hiện không còn legacy VM.
