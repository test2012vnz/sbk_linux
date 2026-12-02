# C4D2 — signed installed pair và storage assessment

Ngày01/12/2026, tự duyệt trong quyền triển khai P0 active. C4D1 CP1 đã terminal,
82 case có evidence đúng phạm vi; không có build/test live. Lượt trước có tiến
triển: source/technical và bằng chứng đã thay đổi, không phải verified wait.

## Mục tiêu và phạm vi trước source

Gom luồng hai release current/fallback: xác thực actual files trong cùng đợt,
chỉ bắt đầu freshness500ms sau khi cả hai xong. Giữ original window/deadline/stop,
bounded wall/bytes, recheck toàn bộ trước publish. Nối typed pair với protected
deployment policy và signed candidate để assessment shared-storage ba phía dùng
required-owner set của policy. Không tự cấp actual platform/boot/current-running
proof hoặc install grant từ record hay assessment.

File/component: release_files.hpp/.cpp và unit hiện hữu; native lab probe mới
tests/lab/installed_release_probe.cpp, tests/CMakeLists.txt; tools/ota/test-installed-release-pair.py;
technical ota-installed-pair.md, release-files docs và SESSION. Refactor private
capture logic dùng chung single/pair, không đổi single-view semantics/schema/
IPC/verifier protocol/dependency/persistent store. API additive, enum lỗi append.
Fixture synthetic kiểm lifetime; integration riêng dùng actual pinned RAUC,
LAB signer/certificate và payload hashes. Không source chứa private key.

## Thiết kế

1. Private immutable VerifiedInstalledPair giữ cả hai VerifiedReleaseFiles và
   signed pins. Current/fallback roles đúng trusted policy, slot labels khác,
   protected root inode khác. Cùng release/bundle được phép nếu hai slot riêng;
   JSON slot label không chứng minh physical boot slots. Hai mappings cover exact
   signed component sets. Root/record/parent/leaf đổi trong lúc hash bộ thứ hai
   phải ngăn publish cả cặp; không trả partial success.
2. Factor capture chưa finish freshness; sau khi hash cả hai, recheck cả hai và
   signatures, rồi finish guards và publish. Original bounds vẫn áp dụng suốt
   đợt; per-root limits hiện có giữ nguyên, tổng pair hữu hạn hai lần cap. View
   check serial, fenced khi lỗi; không renew TTL hoặc thêm worker/cache.
3. assess_installed_storage chỉ nhận typed protected platform/pair/signed candidate
   còn live và actual observed/startup requirements từ owner collector. Dùng
   policy data_owners thay caller required subset; mọi read/check trước/sau assessment.
   Report chỉ shared reader compatibility, chưa chứng minh source provenance/
   persisted startup/conformance/ABI/layout/boot/current PIDs hay install authority.
4. Native probe chỉ BUILD_TESTING/file-only /var/tmp LAB, không daemon. Stage/
   verify actual bundle, pair actual protected trees, check pin lifetime và invoke
   storage assessment với fixture requirements được gắn nhãn synthetic. Probe
   config không thành production bootstrap/authority, output không deserialize
   thành verified types. Script dựng bundle có component hashes từ bytes thực,
   hai slot fixture và thử tamper/missing/role/alias/signature mismatch. Reuse
   pinned tool/reader/sandbox đã build; không rebuild RAUC/toolchain.

## Checkpoint gom nhóm

Viết source/tests/probe/script/technical trước một incremental Debug build cho
files tests + probe và storage-reader tests liên quan. Test no-partial/common
completion/expired-original-window/cancel/replacement/pair alias và typed policy
owner completeness; signed integration ghi riêng crypto evidence. Không ASan/
TSan/full Debug/Release/ARM/QEMU cho từng phần; matrix gom CP2 sau actual platform/
startup/owner composition. Không commit/push/board/tunnel/host block-device effect.
File riêng người dùng giữ nguyên. C4C2 recovery issue vẫn mở, không nhận pair pass
là đã khắc phục reliability hoặc đóng toàn OTA/P0.

CP1 r1 source574 SHAfcd2b01abb918918361c787eea71df627ffaba3c55461a0a87d85462b8c7f5ee:
group build18,823s đạt, files38/39. Case mới cố import thêm bundle khi old ready còn
pin; staging cố ý chỉ có một candidate, không phải multi-artifact store. Giữ nguyên
product staging. Unit helper thả/discard đúng old fixture trước import replacement.
Probe LAB dùng ba root staging riêng theo role, cùng serial process, mỗi root có
đúng một ready; không mở rộng install-owner/staging contract production. Script
provision đúng ba root. Chỉ đổi test/probe/script; build hai target bị ảnh hưởng,
rerun case lỗi và chạy readers/native integration chưa chạy, reuse38 case với
product code không đổi; giữ failed snapshot/log riêng. Không full matrix.

R2 case fixture đã đạt và readers31 đạt; product library hash giữ nguyên, files39
có evidence (38 reuse +1 mới). Native integration dừng trước probe: RAUC báo
"squashfs size (4096) must be larger than 4096 bytes" vì MODEL quá dễ nén. Chỉ
thêm deterministic64KiB payload vào MODEL rootfs.img trong script, không thay
component hashes, signature policy hoặc production source. Run native-only ở
output root mới; không rebuild/rerun C++ đã đạt. Giữ r2 LAB/log nguyên trạng.

CP1 r3 đã chốt [technical/evidence](ota-installed-pair.md): files39/readers31 có
evidence với38 case r1 tái sử dụng; native crypto+actual files12/12 đạt2,541s.
Source574 SHA1c1983b42c8b7f2c4cee983891edc401705932024a7c69d7afc2d5c20f6cbaa1,
sáu delta inputs so C4D1. Job59855 terminal exit0, mọi handle reaped/freeze nhả.
Không đóng full catalog/P0, actual platform/PID/boot/startup integration còn cần
triển khai trước CP2/U3D. Không sanitizer/full/guest/CI/commit/push mới.
