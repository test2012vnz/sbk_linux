# C3A — checkpoint writer commit đã đạt trong QEMU LAB

Ngày02/12/2026, [plan](ota-writer-commit-plan.md),
[technical](ota-writer-commit.md). Evidence build/evidence/ota-c3a-writer-commit/r3/.
Source666 inputs SHA ae0be146de3e326c11ec7ef05125f6b0a2f46f7b494486d0f2e2e9d894a6245e.

CP0/CP1 đã đạt: native incremental2,718s, ARM incremental2,781s, guarded U-Boot
tool clone21,143s. 27 direct native cases0,067s và4 CTest contract groups0,774s
đạt. ASan/UBSan riêng guard/parser: incremental22,455s,27 cases0,120s đạt với
leak detection và halt-on-error. Python syntax của ba tool đã sửa đạt. Không
full matrix/TSan hoặc claim production/board. R1 compile phát hiện const cmsghdr
và sign/conversion khi bật strict flags cho C guard; đã sửa đúng bound/cast.
R2 local đạt, review thêm không đọc ancillary buffer nếu recvmsg thất bại;
R3 khóa source và chạy lại các target thật sự bị ảnh hưởng.

QEMU256MiB/hai Ethernet đạt54,362s, boot B→A→cold A với ba boot ID khác nhau.
Sáu ca có operation khác nhau: trước commit deadline/requester/owner death đều
exit khác0, full sector SHA giữ nguyên; sau commit đều exit0 và khớp proposed SHA.
Hash trước/sau các ca nối thành một chuỗi; candidate mỗi ca khác preimage, tránh
pass vì transaction không thay dữ liệu. Khi owner chết, writer vẫn sống và giữ
lease; supervisor thả barrier rồi chờ/reap, sau đó mới lấy lại lease. Requester
dummy đã chứng minh UID/GID21005, cap0/NNP và đóng FD đặc quyền. Original5s được
giữ nguyên: event commit có clock hợp lệ, fault deadline xảy ra sau deadline cũ.

Đồng thời giữ bảy denial cases và hai owner/recovery cases của primitive cũ.
Không truyền FD7 cho các đường thường này; chúng vẫn dùng grant3/journal2 và
đối chiếu marker/receipt qua reboot. Đây không phải lượt signed install/health
Main hay RAUC per-operation mới; runner dùng bare U-Boot/kernel/NOR fixture.

Audit độc lập8,734s, không import verifier của runner: đối chiếu console/cases/
command, raw NOR CRC/marker/tail/counter qua cold boot; raw A/B guard/coordinator/
profile/init khớp current input, shared kernel khớp pin, legacy recovery records
đúng intent/receipt. Disk readonly/journal/NOR không đổi bởi audit. NOR full SHA
e4d649e52cc0c8ef89aa5c829a4fd8ac50aa8bb813a1c71d92445809bc25d028.
`independent-audit.json` ghi cụ thể giới hạn: case hashes và lease tại từng barrier
là observation của Root guest, không phải host raw snapshot độc lập mỗi barrier.
`checkpoint.json` khóa statuses/source/binary/audit; tất cả job đã terminal/reaped.

Ranh giới là logical commit trước MEMERASE, không atomic syscall/powercut/
redundant NOR và không thay actual Main500ms evidence C2B2B/C2B3. Sáu ca không
tạo durable intent: xử lý terminal no-effect cho intent đã grant nhưng chưa
commit còn gate kế tiếp, cùng cross-boot unresolved sector/reader compatibility/
production admission. Không full matrix/TSan/board/tunnel/commit/push/CI mới.
