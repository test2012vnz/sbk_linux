# Chạy QEMU bằng host harness đã đóng băng

Kế hoạch theo ủy quyền tự động, chưa triển khai. Mục tiêu là cho phép viết
phần tiếp theo trong khi cohort QEMU dài chạy, với input của cohort giữ đúng
bản đã chuẩn bị. RAM/IO guest, native admission và phép kiểm boot không đổi.

## Vấn đề hiện tại

Image/payload đã cố định, nhưng host runner và import phụ thuộc còn lấy từ
worktree. Guard kiểm hash worktree ở từng boot buộc dừng sửa source liên quan
trong cả cohort. Chuỗi post-confirm mất khoảng31phút; cần tách input test đã
capture khỏi phần code đang phát triển. Không bỏ hash guard để tiếp tục dùng
module chưa được pin hoặc gắn source mới vào kết quả cũ.

## Phạm vi và cách triển khai

1. Thêm helper bounded trong `tools/qemu/ota_frozen_harness.py`: validate
   source manifest/ZIP, path relative ASCII, count/byte cap, duplicate/hash,
   symlink/parent escape; publish fresh source-tree dưới exact private output.
   Không overwrite tree hoặc giải nén path tùy ý. Giữ source/ZIP/checksum để
   truy vết, không tạo Git worktree hoặc copy credential vào source archive.
2. Thêm executor `tools/qemu/run-ota-prepared-fallback.py`: chỉ nhận output
   đã prepare cho post-confirm scenario, chưa có boot/report/run marker. Nó
   phải nằm trong source-tree của chính output, chạy Python isolated/-B và
   chỉ thêm thư mục tool đã validate vào sys.path. Kiểm frozen tree mỗi boot,
   dùng existing exercise/finish_sequence từ tree đó. Không prepare/install
   lại cohort lỗi hoặc tự tiếp tục từ một VM bị mất.
3. Environment host QEMU phải giữ đủ runtime library/module paths từ prepared
   context, chỉ lưu allowlist cần thiết; không export toàn bộ environment có
   thể chứa secret. Kiểm current implementation trước chọn field/schema cho
   prepared execution. BIOS/kernel/payload/helper/config/readonly disk vẫn
   được pin theo actual inputs; không execute ARM candidate trên host.
4. Thêm Python unit/CMake test và technical. Kiểm tamper/path/cap/no-replace,
   dependency import từ frozen tree và isolation khi worktree được sửa sau
   capture. Unit fixture không là native proof. Default generation/preconfirm
   runner giữ hành vi cũ; chỉ opt-in prepared executor dùng cách mới.
5. CP2 dùng exact Owner hiện tại trên fresh post-confirm cohort R9: prepare
   bằng các tool/package đã pin, freeze tree rồi boot11lần. Current R1 đã
   terminal/freeze, không đổi artifact của nó. Tái sử dụng C++206/ARM và app
   package khi binary/input không đổi; checkpoint Python một đợt, không full
   matrix cho helper này. Actual post-confirm QEMU là gate exact artifact.

Đóng băng toàn bộ host Python module closure cần chạy, kể cả lazy imports;
stdlib được cung cấp bởi Python interpreter đã ghi version. Resource runtime
phải dùng prepared path, không tự đọc file mới từ original worktree sau seal.
Capture target build/config context cần thiết để archive truy vết được.

## Điều kiện hoàn thành

Sau capture, thay đổi original worktree không thay module thực thi hoặc input
của cohort; sửa frozen tree/input phải bị reject. QEMU vẫn kiểm raw image/
journal/NOR/UUID/health/receipt/good và giữ RAM256MiB/hai WAN-LAN NIC. Chỉ
gắn kết quả với frozen source/ELF/package; không gọi source mới được test vì
cohort cũ đang chạy. Ghi rõ test host, QEMU và phần board/HIL chưa kiểm.

Trước R9 dọn staging/redundant image theo kế hoạch operation, giữ C floor6GiB.
Không compact VHDX, sửa distro hoặc xóa dữ liệu người dùng trong scope này.
Khi cohort chạy độc lập, có thể triển khai COW theo plan riêng; không sửa
actual prepared disk/firmware/tool/runtime mà cohort còn sử dụng.

## Tiến độ

Helper/executor/test/CMake/technical đã triển khai, CP1 **8unit +5CTest group**
đạt (kèm35generation/17legacy/9preconfirm/default process). Không rebuild
C++/ARM/app. Cap cụ thể2048file/32MiB expanded/16MiB ZIP/6MiB per file; seal
pin input JSON và kiểm runtime regular files/hash trước boot. Default runners
không đổi. Fresh R9 được chuẩn bị bằng Owner9dc… và app packageR7, chạy từ
source-tree private bằng isolated Python; chưa QEMU result ở checkpoint này.
