# PL10 — biên bản hoàn tất phần mềm trên native

Ngày 10/12/2026. Người dùng cho tiếp tục scope Drogon/HTTPS, phân quyền,
kiểm native Ubuntu VMware và cleanup; chỉ báo cáo trong chat PL10.
HEAD Windows `3a1c9883efe793295b02ecaf19fe3f959c66543f`, thay đổi worktree,
chưa commit/push/CI cho đợt này. Không đóng PL10 tổng trước gate target/HIL.

## Phạm vi và đầu ra

- Manager executable tùy chọn, dependency HTTP pin, HTTPS loopback TLS>=1.2,
  startup input an toàn, tài khoản/phiên hữu hạn và backend `hardware.read`.
- Runtime snapshot qua IPC có sẵn; giữ immutable identity, generation,
  revision, sequence và tuổi/quality. Cùng binary chạy ba topology 1/1, 2/2,
  3/4 cùng profile low-memory 2/2; không đổi IPC wire, không mở bus từ Web.
- Web login/logout, online/import JSONL v1; route public chỉ trang preload.
  Static fallback/index bị khóa; CSP chặn script CDN ở trang có form login.
- Strict JSON (trùng khóa/nesting/số), private path/file cap/owner/mode,
  từ chối symlink/FIFO/NUL, stop/lifetime và cleanup thread startup dở.
- [Tài liệu kỹ thuật](pl10-manager-https.md),
  [OpenAPI](../../schemas/api/manager-web-v1.openapi.json),
  [schema response](../../schemas/api/hardware-capabilities-v1.schema.json),
  [config](../../schemas/manager-web-v1.schema.json),
  [accounts](../../schemas/web-users-v1.schema.json), provisioning và regression.

## CP1 — native và Firefox đã đạt

Scratch riêng `/var/tmp/sbk-pl10-https-20261207-r1` trong Ubuntu22.04 VMware,
rootfs Noble read-only bằng bwrap, GCC13.3/CMake3.28.3/OpenSSL3.0.13.
Một job CPU, không QEMU, không đổi guest/board/rootfs hệ thống. Dependency
cache và host protoc từ build native hiện có được bind read-only; protoc
SHA-256 được CMake kiểm. Dev package zlib/uuid và certutil Firefox trích xuất
riêng, không apt-install vào rootfs. Rootfs/compiler này khác GCC11 của guest.

| Kiểm | Kết quả thực tế |
| --- | --- |
| Debug CP1 | 5/5 CTest, 77,43s; capabilities15, session/boundary/schema7, provisioning, hai nhóm process |
| Profile matrix | Standard1/1,2/2,3/4; low-memory2/2 trên cùng artifact mỗi lượt |
| HTTPS | Role/cookie/rate/logout/expiry, CA/hostname/TLS1.1/plaintext, key mode/key mismatch, no-view/IPC loss, static file/index/symlink deny, JSON/numeric config reject |
| Firefox130 | 4/4 nhóm: restricted, form/HttpOnly/live detail, logout và IPC loss; CA riêng, acceptInsecureCerts=false |
| JSON/OpenAPI | 4 file parse và 50 local ref đạt; response/config/account semantics có test native qua JSON Schema validator |

Lượt đầu có lỗi fixture gửi quá login quota trước ca JSON syntax; đã lưu log
failed riêng, thêm khoảng chờ phù hợp, không nới quota sản phẩm. Không gọi
lượt đó pass. Firefox dùng source UI cuối; phần siết private path sau CP1 không
đổi UI/route/session contract, các đường config hợp lệ được native kiểm lại.

## CP2 — đã chốt chức năng phần mềm lab/native

| Kiểm cuối | Kết quả thực tế |
| --- | --- |
| Debug | 5/5 CTest, 77,47s; capabilities15, session/boundary/schema8, provisioning, IPC và HTTPS process matrix |
| Optimized (-O2 -DNDEBUG) | 15+8 unit và hai process matrix đều đạt trên source private-input cuối |
| ASan/UBSan | 23/23 ca tập trung đạt, có leak detection/halt-on-error; strict JSON, private file, thread startup/queue/stop và reader lifetime |
| TSan | Build/link đạt; runtime GCC13 dừng trước main, exit66: unexpected memory mapping; chưa có race result hợp lệ |

Minimal dùng một thread và join, không có data race, cũng lỗi mapping trước
`entered_main` trên kernel6.8.0-149-generic. Log giữ riêng. Không sửa ASLR,
sysctl/kernel, không suppression hoặc coi failure này là pass. Cần runtime/
toolchain tương thích để chốt gate TSan; native functional và ASan có kết quả
riêng nêu trên. Đây chưa phải full CP3/production acceptance.

Focused variant compile lại source PL10, link dependency closure Debug đã
pin; không nhận đây là một full Release/sanitizer build của toàn repo hoặc
của mọi thư viện upstream. Không chạy full CTest kế thừa/OTA/OP02 ngoài scope.

## CP3 — đã xử lý TSan và race shutdown

Ngày 10/12/2026, [checkpoint TSan](pl10-tsan-closeout.md) đã chốt gate còn thiếu:
Clang 19.1.1 chạy được trên VMware; phát hiện race quit/destructor trong
Trantor và backport có pin manifest/patch/base/output hash. Cache gốc giữ
nguyên, framework/consumer được rebuild từ cùng header đã sửa.

TSan đạt 24/24 ca và regression shutdown 500 vòng; actual HTTPS đạt bốn cấu
hình với 0 report process con. GCC native shutdown/HTTPS đạt 2/2 nhóm.
Audit có 499 TU và 2.216 input compile, kiểm cả transport C/C++; năm ca pin
patch đạt. Source nghiệm thu và ranh giới thay đổi MX05/Root CMake ngoài scope
được ghi riêng trong checkpoint. Không commit/push/CI hoặc nghiệm thu target.

Các lỗi mapping TSan ở phần CP2 bên trên là lịch sử, đã được giải quyết ở
CP3. Giữ kết quả ASan/optimized/Firefox của logic PL10 không đổi; không nhận
đã chạy full Release/ASan toàn framework mới. **Phần mềm lab/native đã chốt**,
gate board/HIL và deployment của PL10 tổng vẫn tách riêng.

## Evidence và cleanup

Evidence tại [thư mục native](../../build/evidence/pl10-https-native-vmware-20261207):
recipe, log, source/binary/dependency manifest đã chốt. Snapshot
native giữ baseline ngoài PL10 để không đè RL09/OP02/RL10 đang sửa trong
worktree. Root CMake của native là entry PL10 đã pin từ lượt trước; hunk OTA
opt-in mới trên Windows được giữ nguyên và không nhận đã test bằng scope này.
Archive native đầy đủ và manifest phân biệt composition thực sự đã build với
worktree Windows. Không dùng hash HEAD một mình để nhận source đã kiểm.

- [receipt.sha256](../../build/evidence/pl10-https-native-vmware-20261207/receipt.sha256):
  năm hash đã đối chiếu trên Windows; archive1223 tệp khớp toàn bộ manifest.
- [source.sha256](../../build/evidence/pl10-https-native-vmware-20261207/source.sha256):
  33 input PL10 Windows khớp byte với archive/native; JSON/OpenAPI bổ sung được
  kiểm nội dung/reference trên Windows, schema semantics qua native.
- [binary.sha256](../../build/evidence/pl10-https-native-vmware-20261207/binary.sha256),
  [environment](../../build/evidence/pl10-https-native-vmware-20261207/native-environment.json),
  linked-library hashes và command JSON giữ provenance Debug/optimized/sanitizer.
- Log: `final-ctest.log`, `optimized.log`, `asan.log`, `tsan.log`,
  `tsan-minimal.log`, `resume-browser.log`; recipe `run-native.sh`,
  `run-variant.sh`, `build-variants.py`, `finish-native.sh` tái lập phạm vi.

CP1 đã lưu log Windows rồi dọn1.312.726 byte transfer/private Firefox fixtures,
bao gồm CA/key/account lab và lock tạm; giữ build/cache riêng để incremental.
CP2 đã dọn410.154.892 byte object/binary test/sanitizer/transfer/trace tạm trên
VMware. Windows dọn5.784.230 byte source chuyển cũ và upstream research scratch,
cùng batch lấy log cuối đã dùng. Tổng khoảng398MiB qua hai checkpoint.
Giữ build/cache Debug riêng khoảng1,6GiB cho incremental, optimized Manager
nghiệm thu khoảng116MiB và evidence/archive còn tham chiếu. Đã xóa fixtures
Firefox chứa CA/private key/account lab, không còn process test dùng chúng.
Không xóa evidence hoặc cache còn dùng, không đụng ảnh VM/QEMU hay artifact
các scope khác. Không lưu password/token/private key lab vào evidence bàn giao.

## Gate còn lại của PL10 tổng

Native và browser dùng mock/simulator. Chưa nghiệm thu ABI/cross-build target,
driver/resolution/cổng vật lý của nhiều board, zone LAN/firewall/service identity,
CA/time/provisioning sản phẩm, hard RSS256MiB hoặc HIL. Không tuyên bố production
chỉ từ build/test host. Các gate này cần môi trường target/phần cứng tương ứng.
TSan runtime và shutdown gate đã đóng tại CP3; phần phần mềm lab/native không
còn blocker đã biết trong phạm vi nghiệm thu này.
