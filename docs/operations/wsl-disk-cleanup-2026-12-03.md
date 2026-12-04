# Dọn dung lượng WSL và ổ C — 03/12/2026

Theo yêu cầu người dùng dọn ổ C. Trước dọn: Windows C còn 0,99 GiB; WSL
filesystem dùng khoảng 57 GiB, `/var/tmp` khoảng 54 GiB. QEMU fallback R4
đang chạy, phải kiểm process thực trước thao tác ảnh hưởng tới distro.

Phạm vi dọn đầu tiên: exact roots `/var/tmp/sbk-edge-generation-v5-r1` đến
`r6` và signer LAB riêng tương ứng; ba clone debug `sbk-edge-generation-debug-
cold[-clock|-trace]-r5`; `sbk-edge-root-slot-reader-r3`. Các lượt generation
cũ đã có frozen evidence/status trên D, được checkpoint R7 mới hơn thay thế.
Lưu public metadata/log và checksum disk trước xóa; không export private key.

Giữ source/worktree, mọi evidence đã lưu, bốn incremental build, dependency/
toolchain, current fallback R4/package/signer, positive R7/old-reader image,
candidate gate R7/R9 và shared RAUC/U-Boot/kernel/guard inputs. Kiểm exact
resolved roots, symlink/mount/process references và current inputs trước xóa;
hash input giữ lại trước/sau. Không xóa distro hoặc block device.

Sau dọn đo allocated bytes/filesystem WSL riêng với free space Windows. Chạy
TRIM ext4 qua filesystem để trả free blocks, không đụng allocated files.
Nếu cần compact VHDX thì chỉ sau khi workload đã terminal/quiescent và distro
detach; không shutdown một VM đang chạy ngầm. Mọi kết quả thực tế cập nhật
trong tài liệu này và SESSION; không build/CTest/commit/push cho maintenance.

## Kết quả dọn và bước compact còn chờ

Đã xóa đúng 16 root cũ, thu hồi **15.671.353.344 byte = 14,60 GiB** allocated
trong WSL. Lưu 397 public JSON/log cùng checksum disk tại
`build/evidence/wsl-cleanup-2026-12-03/`; protected inputs/source/build/cache/
current R4/R7 nguyên hash. TRIM ext4 hoàn tất; con số 964,4 GiB được TRIM là
dải filesystem trống đã thông báo, không phải dung lượng ổ C được thu hồi.

Windows C vẫn khoảng 0,95–0,99 GiB; VHDX dài 58.684.604.416 byte, chưa compact.
`Get-VHD` báo thiếu quyền Windows Administrator. Sau khi R4 tự terminal fail
và đã freeze 293 artifact/13 disk hash/79 source, đã sync và terminate đúng
Ubuntu-24.04; không có QEMU/build hoặc ứng dụng khác đang chạy trong distro.

Lần mở compact qua UAC trả `operation was canceled by the user`; helper không
khởi chạy, không có kết quả compact. Không thử nâng quyền lại hoặc dùng cửa
sổ admin khác để vượt cancellation. Script đã chuẩn bị tại
`build/evidence/wsl-cleanup-2026-12-03/compact-ubuntu.ps1` kiểm owner registry,
exact VHD path, distro đã dừng và detached dynamic disk trước Optimize-VHD.
Người dùng cần chạy script từ PowerShell Administrator. Giữ Ubuntu dừng khi
bước này còn chờ; không tự build hoặc bật WSL trước khi xác minh kết quả.

Sau khi script báo complete: đo Windows C, khởi động lại Ubuntu, kiểm ext4 rw,
bốn build caches và hash journal/NOR R4 cùng R7 old-reader image. Chưa thực
hiện các bước sau compact ở checkpoint hiện tại.

## Compact và xác minh đã hoàn tất

Người dùng đã chạy script quản trị. `compact-status.json` ghi `complete`:
VHDX từ **58.684.604.416** xuống **45.396.000.768 byte**, trả về
**13.288.603.648 byte = 12,38 GiB** trên Windows. Ổ C đo sau đó còn
**13,34 GiB**, so với khoảng 0,97 GiB trước compact. D còn 67,28 GiB.

Đã khởi động lại Ubuntu sau khi compact hoàn tất, xác nhận ext4 đọc/ghi.
**21 file giữ nguyên SHA-256**, gồm bốn CMake cache, input/package, toàn bộ
13 image/NOR/journal R4 và R7 old-reader source image. Kết quả lưu trong
`build/evidence/wsl-cleanup-2026-12-03/post-compact-verification.json`.
Không full build/CTest hoặc ghi block device. Điểm chặn dung lượng đã gỡ;
có thể tiếp tục công việc phần mềm đã ủy quyền.

## Tái sử dụng staging sau cohort R4/R5

Sau khi freeze hai cohort đã terminal và kiểm đủ 13 disk hash mỗi cohort,
đã xóa đúng 20 thư mục extracted/staged/bundle-content có thể tạo lại. Có
**3.379.363.840 byte (~3,15 GiB) allocated được trả về ext4 để dùng lại**;
89 file cấp cao mỗi cohort giữ nguyên hash/size, gồm actual image/NOR/journal.
Source archive, input, signature trong payload image, log, audit và shared
cache/toolchain giữ lại. Evidence
`build/evidence/ota-post-confirm-fallback/order-fix/staging-cleanup.json`.

Không compact/stop WSL hoặc công bố đây là dung lượng Windows vừa thu hồi.

R8 sau terminal/pass/archive audit đã dọn đúng10stagingdir tạo lại được:
1.689.595.904byte được trả về ext4,97topfile nguyên hash, gồm mọi actual
image/NOR/journal/report. Giữ old v5/R7 staging làm input cho compatibility
spike. Evidence `build/evidence/ota-legacy-recovery/pre-r1/staging-cleanup.json`.
Không compact hoặc tính thành Windows reclaim. C trước cohort post-R1
đo6,29GiB; QEMU mới dùng disk sparse/private, readonly payload gốc dùng chung.
Ổ C đo cùng checkpoint còn khoảng 10,40 GiB; mục đích là giảm staging trùng
trước R6 và giữ chỗ cho build/test tiếp theo. Không xóa old-reader image R7
hoặc image nghiệm thu để lấy chỗ, không chạy lại CTest cho thao tác dọn này.

## Staging R6/R7 và xác minh lại sau script

R6 đã terminal/freeze: thu hồi1.689.690.112byte staging trong ext4; R7 sau
terminal/freeze337artifact/13diskhash thu hồi1.689.591.808byte. Mỗi lượt chỉ
xóa10root tạo lại được, giữ89file cấp cao nguyên hash/size, gồm actual
images/NOR/journal; không xóa old-reader source R7. Evidence tương ứng ở
`ota-post-confirm-fallback/full-window/staging-cleanup.json` và
`ota-post-confirm-fallback/archive-budget/staging-cleanup.json`.

Lượt kiểm sau người dùng báo chạy script: log compact vẫn complete, VHDX hiện
50.309.627.904byte so với45.396.000.768byte ngay sau compact trước đó; dữ liệu
phát sinh thêm sau các lượt QEMU. Windows C còn8,56GiB, WSL ext4 rw; kiểm lại
21checksum cache/input/actualR4 image và old-reader image đều khớp. Không
compact thêm hoặc tính freed staging thành dung lượng Windows vừa tăng.

## 04/12 — TRIM trong lúc kiểm native IPC

Không có cohort QEMU mới. Native preflight đã chặn trước compile khi không đủ
floor4GiB cộng growth budget. Chạy `/usr/sbin/fstrim -v /` thành công, báo
1.025.161.158.656B logical trimmed; đây gồm không gian virtual, **không** là
Windows reclaimed hoặc allocated data vừa xóa. VHDX vẫn dense, length
55.630.102.528B; C đo trước4.369.424.384B và sau4.358.680.576B, không tăng.
Không xóa tệp, compact, shutdown WSL hoặc ghi host block device trong thao tác
TRIM. Lượt native incremental cuối siết growth32MiB, giữ floor4GiB, đạt143test
với guard không dừng; C checkpoint4.339.490.816B. Đây không đủ điều kiện mở
cohort QEMU lớn; phải xử lý headroom riêng trước QEMU, không nới gate image.
