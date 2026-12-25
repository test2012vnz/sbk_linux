# OTA U3C2A: staging artifact native trên Linux

Private incoming directory được normalize0700 bằng owner FD đã fstat kiểm EUID/
directory/no group-other-special bits trước tạo file. Điều này xử lý inherited
umask0177 vốn làm mkdir0700 thành0600, không thay global umask hoặc chmod path.
Native nonroot repro đã tái hiện unsafe2 trước sửa;25 staging units và actual
UID21005 gateway import/acquire ở [C4D5](ota-installed-catalog-checkpoint.md) đã đạt.

C4D5 dùng chung `valid_staging_limits` giữa native open và installed-trust parser:
512MiB artifact maximum,1GiB root quota,64KiB metadata reserve; serialized index
`sbk.edge.staged-artifact.v1` không đổi. Named version1 được installed assessment
khai vào update.state reader floors khi acquire ready, không bỏ qua persistent
index. Chi tiết [installed catalog](ota-installed-catalog.md); native checkpoint
đã đạt, ARM/QEMU/board mới và install/boot A/B vẫn chưa kiểm ở scope này.

Ngày01/12/2026, [kế hoạch U3](ota-release-admission-plan.md). Đã có adapter C++20 `sbk::edge::update_staging`, public header `sbk_edge/platform/linux/ota_staging.hpp`. Đây là lưu artifact và lifetime trước bước chữ ký/admission; chưa là installer hoặc VerifiedBundleView.

## Contract và ownership

Một updater owner gọi API tuần tự, không mutex/callback nghiệp vụ trong state lock. `open_artifact_staging(root, limits, io)` nhận root đã provision: canonical absolute≤1024 ký tự, private0700/euid, không symlink ở mọi thành phần, ancestor do root/euid sở hữu và không group/other-write, trừ trusted sticky directory như /tmp. Không tự tạo root hoặc format/mở block device. `owner.lock` regular0600/euid/single-link/zero-size, flock exclusive nonblocking. Root chỉ có lock và tối đa một directory incoming/ready/discarded; entry lạ chặn API.

`ArtifactIdentity` gồm job128-bit, SHA256 của toàn bundle và bytes chính xác; job/hash không zero. Đây là expected identity do job owner giữ, không load metadata trên disk rồi tự coi nó đúng. `StagingLimits` bắt buộc truyền: maximum_artifact_bytes, quota_bytes và reserve_free_bytes. Trần kỹ thuật512MiB/artifact và1GiB/quota, quota phải chừa64KiB ngoài max artifact cho metadata; policy thấp hơn lấy update-platform ở integration sau, không theo model/số port hard-code. Free space dùng f_bavail×f_frsize, kiểm overflow và chừa reserve trước ghi; concurrent OS consumers vẫn có thể gây ENOSPC, không có reservation filesystem giả.

Quota này là admission logical bytes cộng allowance metadata, không kernel filesystem quota; block rounding/journal overhead phụ thuộc filesystem target. ENOSPC/EDQUOT vẫn phải xử lý, không báo chắc chắn đủ storage chỉ từ phép check trước copy.

API:

- `import_file(readonly_source_fd, expected, window)`: source phải regular/readonly, không O_PATH, size bằng expected. Không nhận đường dẫn hoặc FIFO/block source. Pread từ offset0 không đổi offset caller; copy/hash bằng buffer64KiB, không read cả image vào RAM, không preallocate/write-zero. Kiểm source stat trước/sau để chặn sửa cùng lúc và digest phải khớp.
- `import_stream(expected, window, producer)`: producer tin cậy đưa từng đoạn byte qua sink đồng bộ dưới cùng deadline và owner lock. Chỉ publish nếu producer xác nhận truyền hoàn tất, byte count chính xác và SHA-256 khớp. Cùng transaction `incoming → ready` với `import_file`. Truyền lỗi để lại `incoming` cho updater dọn qua `recover`, kể cả khi đã nhận đủ byte nhưng chưa nhận xác nhận hoàn tất transport. [RL10](rl10-ota-transfer-interruption-plan.md#đường-nhận-gói-đã-triển-khai).
- `acquire(expected, window)`: mở lại ready sau restart, so index với expected canonical bytes, kiểm file mode0400/euid/single-link/exact size, hash toàn artifact và kiểm stat trước/sau. Không tự tải identity từ JSON vào caller state. Khi đã có pin sống, kiểm lại root/index/inode/stat rồi reuse cùng shared object, không rehash thừa.
- `discard(expected, window)`: đúng identity và không còn pin mới được đổi ready→discarded rồi cleanup. Không overwrite candidate hoặc xóa file đang được consumer sử dụng.
- `recover(window)`: chỉ cleanup incoming/discarded; ready luôn giữ nguyên. Validate toàn danh sách tối đa hai leaf trước unlink; symlink/hardlink/unknown entry thì giữ và báo unsafe. Không generic recursive-delete. Recovery giữa chừng hết hạn có thể để directory rỗng/một leaf; gọi lại với window mới.

`StagedArtifact` không copyable, constructor private, identity chỉ đọc và FD readonly mượn qua `borrow_native_fd()`. Shared pin giữ root FD/lock ngay cả khi object store đã hủy. Consumer phải giữ pin tới khi child/consumer FD quiesced; không close FD mượn hoặc dup rồi bỏ pin sớm. `check(window)` so named ready với pinned inode/stat và exact index, chặn root/file/lock replacement, nlink/permission/size/ctime/mtime đổi. Cùng UID/root vẫn trusted process boundary; đây không chống attacker full root hay arbitrary code trong updater.

### Mở archive để kiểm kê retention

`--inspect-config-retention` xác minh archive retained ở mode
`StagingAccess::inspect`. Chế độ này mở `owner.lock` đã có bằng `O_RDONLY`,
lấy cùng khóa độc quyền và kiểm exact job/SHA/bytes của `ready`. Thiếu lock
trả `missing`, owner đang hoạt động trả `busy`. Acquire trả pin kiểm kê mà
không gọi fsync. Các lời gọi import, discard và recover trả `invalid_input`
trong chế độ này. Adapter owner vẫn dùng acquire thông thường để xử lý
durability của publication. Index trên đĩa dùng `sbk.edge.staged-artifact.v1`.
Native Debug trên Ubuntu VMware đạt 26 ca staging, một ca verifier và bảy
ca Root reservation/retention. Fixture source mutation đặt mtime khác rõ
ràng để kiểm đường từ chối mà không phụ thuộc thời điểm rewrite.
[Checkpoint](../../build/evidence/native-installed-retention-readonly/report.json).

### Thu hồi archive theo checkpoint v2

Root LAB mở archive bằng quyền maintenance trên khóa đã có. Nó đối chiếu
inode thư mục, khóa và bundle, sau đó kiểm SHA của payload còn hiện diện.
Staging chuyển `ready` sang `discarded` và sync trước khi dọn. Retry chỉ
đụng nội dung đã xác minh trong `discarded`, giữ nguyên `incoming`.
Sau khi payload đã dọn, Root tách archive rỗng sang tên `.retiring` rồi
bỏ khóa và thư mục trên đúng inode. Reference bị xóa sau khi archive
parent đã sync, với SHA và inode khớp checkpoint. Root giữ pin của hai
archive đang được chọn trong toàn bộ lần chạy.

## Publication và durability

1. Root trống candidate và đủ quota/free headroom; mkdir incoming0700, tạo artifact0600 EXCL/NOFOLLOW.
2. Copy/hash exact bytes; kiểm source stamp, chmod artifact0400, fsync file, chụp sealed inode/stat rồi đóng writer có kiểm lỗi.
3. Ghi identity.json0600 canonical JSON≤1024 bytes, fsync/close writer; fsync incoming directory. Không còn writable FD khi publish.
4. Kiểm lại root/window; renameat2 incoming→ready NOREPLACE, fsync root. Mở readonly FD và so với sealed inode/stat để tạo pin. Không rehash ngay sau import vừa hash; acquire đầu tiên sau restart vẫn rehash đầy đủ.

Sau khi vào rename, lỗi/lost ACK/exception/deadline hoặc validation cuối thất bại trả `commit_indeterminate`, không artifact/promise success. Caller phải acquire exact expected để đối soát và sync root, hoặc recover incomplete incoming nếu chưa có ready; không copy/lặp install mù. Sau discard rename cũng giữ semantics indeterminate. Lỗi trước publication để incoming và yêu cầu recover rõ ràng; không tự xóa dữ liệu lỗi mà bỏ qua lỗi cleanup.

`UpdateWindow` giữ deadline monotonic, cancel và MONOTONIC/BOOTTIME discontinuity policy đã có. Kiểm trước/sau syscall, mỗi chunk và trước publication. EINTR read/write/sync có trần32; short I/O có progress được xử lý. Blocking disk syscall không có hard real-time guarantee; expiry sau effect không được báo chưa commit. Exception trước publication có thể thoát adapter; caller owner phải bắt, giữ job pending và recover incoming; exception sau ranh giới rename được chuyển indeterminate. Không persist signature/health eligibility.

Staging index chỉ định danh checksum, không là chữ ký/authentication. Mọi byte artifact kể cả index chưa được dùng cấp quyền install; bước C2B phải dùng engine [reader full payload](ota-release-reader.md), parse/assess với target/owner catalog thật và giữ pin/grant tới effect. Downloader TLS/resume/direct-stream staging writer, maintenance/jobs, migration/data pair, privilege sandbox/RAUC service/Mark deadline và real A/B còn ở gate tiếp theo. Import file hiện tại không đại diện downloader đã triển khai.

## Kiểm thử và kết quả

```sh
cmake --build /var/tmp/sbk-edge-iec104-linux-debug --target sbk-edge-ota-staging-tests -j2
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-ota-staging-tests
ctest --test-dir /var/tmp/sbk-edge-iec104-linux-debug -R '^build-variant-contract$' --no-tests=error --output-on-failure
```

CP0 Debug19/19 trước review; source sau review CP1 Debug23/23,0,883s. Cases cover streaming/identity/readonly/discard/pin owner lifetime/restart rehash, exact expected job/size/hash, cancel/expiry/suspend/source mutation/short I/O/bounded EINTR, read/write/fsync/close errors, lost ACK/exception before-after rename/root sync, expiry after publication, corrupt content/index/hardlink, root replacement/unsafe leaf/unknown data, reserve/quota/source type/O_PATH, SIGKILL trước/sau publication. Process-kill không là eMMC power-cut.

Review cuối sửa leak khi fdopendir thất bại: chỉ release FD sau khi ownership thực sự chuyển sang DIR. Build lại source cuối: Debug23/23, strict ASan/UBSan23/23 halt-on-error, UID/GID65534 không root23/23, ARM64 Release archive ELF AArch64 đạt. Build-variant-contract1/1 (14,01s) tái dùng vì graph/harness không đổi sau sửa CPP. Không TSan cho serial component; không full Debug/QEMU khi chưa nối verifier/updater, CP2 sau C2B/C3.

Evidence `build/evidence/ota-u3c2-staging/verification.json`:18 input SHA khớp, source manifest SHA25eb5fc99e3b4ae5a47e208003f7f2d1c79066b281466a8056f86f4d33c5e7e8, binary/archive hashes và compile commands Debug/ASan/ARM64. Kết quả23-case trước sửa FD giữ như lịch sử, log final-* là source cuối. QEMU256MiB/hai Ethernet WAN/LAN và tunnel/board hoãn giữ nguyên. Chưa commit/push/hosted CI mới, production bootstrap guard không thay đổi.

U3C2B cập nhật tiếp: root có NUL bị reject invalid_input (đã tái hiện trước sửa), private friend accessor cho native verifier truyền owner-lock lease vào child FD7 qua exec; không thêm caller API hoặc đổi schema/object layout. Kết quả/source manifest ở trên là checkpoint C2A lịch sử trước hai thay đổi này; [native verifier](ota-native-release-verifier.md) và evidence C2B giữ source/kết quả hiện tại. Không bỏ owner lease khi parent chết nhưng child chưa thật sự exit.
