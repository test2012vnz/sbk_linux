# C3A — ranh giới commit của NOR writer

Ngày02/12/2026. Tiếp tục theo quyền tự lập kế hoạch/triển khai P0 người dùng đã
duyệt; scope này được ghi trước khi sửa source. Theo §13 kế hoạch tổng và các
gate còn mở của C2B3. Chỉ QEMU ARM64 256MiB, hai Ethernet, không board/tunnel,
không chạy writer trên host, không commit/push tự động.

## Mục tiêu và contract

Trước commit logic, hết original deadline, requester chết hoặc owner mất phải
chặn erase/write và giữ nguyên toàn bộ erase sector. Sau commit logic, writer
phải hoàn tất erase/restore/readback và giữ lease đến khi thực sự quiesce, kể cả
requester/owner mất hoặc deadline cũ hết. Commit là lần kiểm live/hash/live cuối
thành công rồi đặt started, ngay trước caller MEMERASE. Đây không phải thao tác
nguyên tử giữa userspace và syscall; không hứa không có scheduling gap hoặc đã
chống powercut. NOR hiện single environment, chưa redundant.

## Phạm vi và cách làm

- tools/ota/fw-env-lab-guard.c, boot-effect-lab-wire.h, header side-channel mới,
  packaging/ota/qemu-fw-env-guard.patch: khởi tạo FD7 ngay entry main trước khi
  fw_env mở file khác; absent FD7 giữ đường thường. FD7 seqpacket Root là kênh
  đồng bộ test, có version/operation/request hash/stage và SCM_CREDENTIALS chính
  xác. Root coordinator có thể khác parent writer để kiểm owner death. ACK chỉ
  thả barrier, không thay grant FD3/pidfd5/lease6 hoặc gia hạn original window.
  Precommit sai/mất ACK deny; postcommit lỗi/timeout bounded vẫn tiếp tục writer.
- tests/lab/boot_effect_support.hpp, helper cases mới và boot_effect_lab.cpp:
  opt-in khi coordinator chủ động truyền FD7. Sáu ca before/after × deadline,
  requester death, owner death. Root supervisor subreaper kiểm pidfd/reap/lease,
  requester dummy UID21005 cap0/NNP, hash toàn sector và biến ngoài scope. Đây là
  primitive test, không giả dummy requester là main health admission C2B2B.
- tools/ota/build-guarded-uboot-env.py, tools/qemu/ota_probe_package.py: pin thêm
  header/barrier ABI trong metadata version2; artifact cũ/evidence giữ nguyên,
  package mới yêu cầu current source pins. Guard grant wire3, public confirmation
  wire1 và durable records4 không đổi; không migration persistent data.
- tests/unit/update/boot_effect_clock_test.cpp và CMake nếu cần: closed version,
  correlation/stage/reserved validation và boundary clock. Technical/checkpoint
  tương ứng, SESSION và evidence trong build/evidence/ota-c3a-writer-commit/.

## Kiểm thử theo checkpoint

CP0: grouped native incremental direct guard tests và Python syntax/package
contract; không full matrix. ARM rebuild helpers affected một lần, dựng guarded
tool từ pinned U-Boot clone mới, không sửa baseline firmware/source. CP2: runner
U-Boot/NOR thật trong QEMU256MiB/two NIC, sáu ca ở B cùng guard/recovery regressions
hiện có; kiểm cold reboot/slot markers và read-only raw NOR audit. Primitive dùng
original window tối đa5s, không nhận đây là bằng chứng mới cho main500ms; C2B2B/
C2B3 vẫn là evidence của main. Sanitizer chỉ mở rộng theo thay đổi/boundary thực.

Điều kiện xong C3A: ca precommit không thay sector, ca postcommit đạt expected
sector+preserved tail; lease không giành được khi writer còn live và lấy lại sau
reap; không orphan, source/artifact hashes truy vết được. Durable no-effect intent
recovery, cross-boot unresolved sector, redundant NOR/powercut, cross-version GC/
data readers, reciprocal A→B→A và production install/boot admission còn gate sau;
không dùng primitive pass để đóng toàn bộ C3/P0.
