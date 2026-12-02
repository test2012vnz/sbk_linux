# C4D1 — policy nền tảng được bảo vệ và release files thực

Ngày01/12/2026, tự duyệt trong quyền triển khai P0 active. C4C2 đã kiểm theo nhóm;
mọi job terminal, freeze nhả. Recovery sau Connector SIGCONT vẫn là issue CP2,
không coi lượt rerun pass là root-cause fix. [Roadmap actual target](ota-target-catalog-plan.md).

## Mục tiêu và phạm vi trước source

Tạo nguồn file được bảo vệ cho update-platform policy và binding current/fallback
release, sau đó đối chiếu **component files thực** với SignatureVerifiedRelease
đang còn live. Không cấp installed/current/boot proof từ JSON, path hoặc signed
MODEL một mình; physical slot/boot attestation thuộc U3D và target assembly còn
phải yêu cầu nó. Không trộn policy declaration với actual observed capability.

Gom source/schema/fixtures/test/technical rồi một Debug build: `libs/update/`
deployment_catalog.hpp/.cpp và CMake; `platform/linux/` release_files.hpp/.cpp và
CMake; hai schemas update-platform-v1/installed-release-v1; fixtures metadata
model; tests/unit/update/deployment_catalog_test.cpp/release_files_test.cpp, tests
CMake; technical/SESSION. Không đổi persistent config store/IPC, verifier protocol,
dependency hoặc bổ sung install/write-slot command. Không commit/push/board/tunnel.

## Thiết kế cụ thể

1. Hai strict immutable parsed documents ≤16KiB, depth12/events4096, closed fields/
   duplicate/type/ID/hash/path/count checks, raw SHA: update-platform config giữ
   revision/platform labels/layout/kernel+update **requirements**, security floor,
   required component/data-owner/health-service IDs và minimum_memtotal_kib. Record
   release riêng giữ role current/fallback, slot/release ID, signed product manifest
   SHA, bundle SHA và exact component-ID→relative file mapping. Không verified/
   active/booted/install_authority bool nhận từ record. Version1 schema, no migration.
2. Protected Linux reader dùng trusted bootstrap location/authority UID (default0),
   không path/UID từ bundle/Web. Canonical absolute root, relative paths ≤1024,
   no symlink từng segment, trusted ancestors, regular single-link safe owner/mode,
   nonblocking open trước type check. Production provisioner root và updater UID
   khác; unit tests có thể chỉ định UID fixture từ trusted test composition, không
   nhận đó là production privilege separation. Root/record FD và stat pins kiểm
   trước/sau/ở check; đổi parent/path/file không được reuse cached proof.
3. Verify release files bắt buộc shared SignatureVerifiedRelease còn live từ
   verifier hiện hữu. Record release/manifest SHA/bundle SHA phải match exact view,
   full declared component set khớp mapping; hash **actual pinned files** streaming
  64KiB, mặc định mỗi component≤128MiB/tổng≤512MiB, hard cap trusted policy hữu hạn.
   Hash nguồn signed manifest, không nhận checksum riêng từ caller để thay signature.
   Unknown/missing/extra/duplicate paths/components không partial success.
4. Private-constructed verified-file view giữ protected record/root/files và signed
   view pins; recheck metadata/path/full hashes đã chứng minh lúc capture, original
   cancellation/deadline/clock/suspend cùng current window và chain UTC interval
   của signed view. Không renew lifetime, no I/O effect/cleanup/reconcile/thread.
   File identity proof không là dm-verity/actual running PIDs hoặc boot slot proof.
5. Platform policy object chỉ xác minh nguồn/parse/integrity, không tự copy declared
   update_capabilities thành observed ReleaseTarget. Positive target assembly phải
   thu actual backend/layout/rootfs/running-process/platform/hardware facts và
   release support conformance; direct-kernel guest tiếp tục unknown cho A/B.

## Kiểm thử và bàn giao nhóm

Unit parser/schema/raw SHA/closed/bounds/canonical paths/exact roles và registry
mapping; Linux actual file mismatch/missing/symlink/hardlink/permissions/parent
replacement/deadline/cancel/view TTL/changed verifier input/full component set và
RAII/retained lifetime. Synthetic trusted-reader fixture chỉ kiểm native type/
lifetime boundary, không chứng minh cryptography hoặc image conformance; actual
signed bundle integration gom cùng target CP2 sau, giữ bằng chứng riêng.

CP1 một incremental Debug cho parser/new Linux tests + existing verifier21/staging
tests bị boundary liên quan. Không full Debug/ASan/TSan/ARM/QEMU từng component;
CP2 target/source composition mới gom sanitizer/Release/ARM/QEMU256MiB hai NIC.
Technical ghi rõ implemented/verified/missing boot evidence. C4D tiếp tục bảo đảm
signed current/fallback pairing, required sources/persisted startup/reader floors,
maintenance/pins/prepare và U3D actual inactive install/trial/rollback; không đóng
goal tại metadata loader hoặc file-hash pass.

CP1 đầu source572 SHA5bbb2ec8ee9360d95a2884e0e6abb489097263cab74f81473bddae51f1514c50,
product libraries compile đạt; build dừng24,235s ở test fixture gọi ArtifactIdentity
sha256 như function dù API hiện hữu là field. Sửa đúng test expression, giữ object
production/reuse incremental; chưa chạy unit source mới trước lỗi compile này.
Tiếp tục cùng nhóm Debug, không ASan/full/ARM mới, giữ failed source/log riêng.

CP1 r2 incremental build đạt; parser10/10, release files25/26. Case gộp cancel và
clock regression cố dùng lại signed view đã giữ stop token bị hủy. Giữ nguyên
product guard; tách hai scenario thành fixture độc lập và kiểm explicit rằng
window mới không làm sống lại signed view cũ. Verifier/staging chưa chạy ở r2.

Review cùng nhóm phát hiện intermediate directories dưới protected root chưa
giữ inode pins: đổi một parent rồi chuyển nguyên child directory vào parent mới
có thể giữ nguyên leaf inode/metadata. Bổ sung RAII FD/stat cho mỗi intermediate
directory, so sánh identity của chain khi reopen và pinned descriptors; không dùng
directory mtime để tránh invalidation vì thay tệp khác. Regression giữ nguyên leaf
inode/mtime/ctime khi đổi grandparent. Cùng release_files.cpp/test/technical, không
đổi API/schema/verifier; gom sửa trước một incremental Debug checkpoint tiếp theo.

Kết quả CP1 r3: incremental files build9,697s đạt, files28/verifier21/staging23
đạt; parser10 tái sử dụng r2 với inputs và binary không đổi. Source572 SHA
5362f10286d3ce2414243020eb9e4866e7ae8043e32a959163916660ae67ff04,13 delta inputs
so C4C2. [Technical/evidence](ota-protected-release-files.md) phân biệt synthetic
verifier fixture, actual file proof và boot/conformance chưa có. Job8166 terminal
exit0, freeze nhả; không sanitizer/full/ARM/guest/CI mới. Tiếp tục gom actual
target/current-fallback/startup sources trước checkpoint tích hợp CP2.
