# OTA U3C1: reader chữ ký, toàn payload và manifest sản phẩm

Checkpoint host ngày01/12/2026, theo [kế hoạch U3](ota-release-admission-plan.md). Đã triển khai reader thử nghiệm có giới hạn; chưa là UpdateBackend admission hoặc installer. Dùng bundle LAB [U3B](ota-rauc-bundle-spike.md), không unpack rootfs để lấy JSON.

## Luồng thực tế và ownership

`verify-release-bundle.py` mở bundle/keyring local bằng O_RDONLY/CLOEXEC/NOFOLLOW/NONBLOCK, kiểm regular file, UID hiện tại, single link, quyền private và size. Giữ descriptor suốt pipeline; không chuyển lại pathname caller vào RAUC/unsquashfs. Keyring, executable và reader build metadata là input trusted của operator lab, không nhận từ bundle/Web. Environment child cố định, chỉ thêm private GLib library path từ build metadata.

Bridge `rauc-verify-reader.c` link private static library của đúng RAUC1.15.2 commit đã khóa. Context NONE không đọc system.conf host hoặc chạy target setup/slot/hook/daemon. Purpose nội bộ `codesign-rauc` là phép rewrite upstream từ cấu hình codesign. Chỉ format verity, thời gian chứng thư hiện tại, CHECK_BUNDLE_DEFAULT và check_bundle_payload. Không no-verify/no-check-time/trust-environment. Exclusive-access check giữ nguyên; writer còn mở khiến full check bị từ chối.

Helper nhận hai số FD, tự kiểm policy và đối chiếu inode/device/size của stream RAUC với FD gốc. Protocol hiện tại **sbk.edge.rauc-reader.v2** giữ product/RAUC manifest SHA, compatible/version và thêm valid_from_utc_ms/valid_until_utc_ms từ giao khoảng hiệu lực verified X509 chain. Parent kiểm UTC hiện tại cả trước/sau parse. V1 thiếu khoảng thời hạn bị reject, không fallback. Không có lệnh install/Mark. Mã lỗi10: input/limits;11: context;12: bundle/signature/format;13: payload/exclusive;14: descriptor/metadata. Controller không echo raw stderr có thể chứa caller/signed strings.

Sau full check, unsquashfs **-cat** đọc đúng FD và đúng `sbk-release.json`, strict-errors/no-wildcards, một processor, data/fragment queue4MiB mỗi loại. Chỉ JSON được ghi tạm vào private directory cho probe C++ [U3A](ota-release-manifest.md) đọc qua FileInput, rồi xóa. Không ghi/unpack rootfs. So SHA raw bytes với signed metadata, compatible với expected lab class và C++ parsed platform/version với signed RAUC fields. Schema sai dù chữ ký đúng vẫn bị probe từ chối.

Cuối pipeline hash lại bundle/keyring, đối chiếu stat sau lần hash cuối: dev/inode/size/mtime/ctime/mode/nlink/uid. Thay pathname không khiến mở nhầm inode; identity/content đổi giữa các bước làm transaction bị từ chối. Output có `install_authority:false`, `metadata_only:true` và bundle/manifest/tool hashes cho evidence.

## Giới hạn và lifecycle

| Tài nguyên | Trần reader host hiện tại |
| --- | --- |
| Bundle local |512MiB, hash chunk64KiB, không load cả file vào RAM |
| Keyring/CMS |64KiB mỗi loại |
| Product JSON |128KiB |
| stdout helper/probe |4KiB |
| stderr mỗi child |16KiB; không đưa raw text vào kết quả |
| unsquashfs stdout |128KiB, kiểm trước khi giữ mỗi chunk |
| Child address space |96MiB; không là RSS/reservation toàn gateway |
| Child CPU/core/file-write |15s/0/0; NoNewPrivs=1 |
| Deadline pipeline |30s mặc định, cho phép khoảng(0,60]s |

Parent đọc hai pipe đồng thời; timeout/output vượt trần/nonzero → kill/reap process group, đóng pipe/FD trên mọi đường lỗi. Deadline vẫn áp dụng khi child đóng stdout/stderr nhưng còn chạy. Python runner đơn luồng dùng preexec limits; không đưa pattern vào service đa luồng. Cap host chưa tune cho image thật/CPU board; file I/O bị kernel treo không có hard real-time guarantee. Không có API đổi clock, route, slot hoặc boot state.

FD pin/stat/hash và exclusive check bảo vệ checkpoint đọc, chưa là immutable staging qua thời gian chờ install. Cùng UID/root vẫn thuộc trusted lab boundary; chưa sandbox seccomp/LSM production. Trước effect cần protected staging owner, verify lại artifact và bind exact job/target/catalog/generation/deadline trong native authority. JSON report/caller boolean không cấp quyền ghi slot. C1 kiểm expected compatible label, chưa nối toàn bộ typed compatibility U3A hoặc actual owner catalog. Download/resume/quota, maintenance/job prepare, native VerifiedBundleView và privileged Mark grant thuộc C2/C3/D.

## Build và tái hiện

Dùng host RAUC private prefix từ `prepare-rauc-host.py`, không cài package/service hệ thống. `build-rauc-reader.py` kiểm locked source/tool/archive, link static library có SHA và ghi command/source/reader hashes vào reader.json. Private API không có ABI ổn định: nâng RAUC phải rebuild/review/test cùng pin. Helper C bridge thư viện C, core/update/assessment vẫn C++20. Không thêm RAUC vào service đang chạy.

```sh
python3 tools/ota/build-rauc-reader.py --tool-json /var/tmp/sbk-edge-rauc-1.15.2-host-r2/rauc-tool.json --output /var/tmp/sbk-edge-rauc-reader-v2-r1
python3 tools/ota/verify-release-bundle.py --reader-json /var/tmp/sbk-edge-rauc-reader-v2-r1/reader.json --probe /var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-release-probe --unsquashfs /usr/bin/unsquashfs --bundle /var/tmp/sbk-edge-rauc-bundle-spike-r4/valid.raucb --keyring /var/tmp/sbk-edge-rauc-bundle-spike-r4/trusted.pem --compatible sbk.edge.qemu.ab-model
python3 tools/ota/test-release-reader.py --lab /var/tmp/sbk-edge-rauc-bundle-spike-r4 --reader-json /var/tmp/sbk-edge-rauc-reader-v2-r1/reader.json --probe /var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-release-probe --tool-json /var/tmp/sbk-edge-rauc-1.15.2-host-r2/rauc-tool.json --output /var/tmp/sbk-edge-release-reader-v2-tests-r1
```

Output directory build/test phải mới. Đây là đường dẫn evidence host đã chạy, không hard-code service/target. Signer chỉ LAB; cert hết hạn thì tạo lab mới theo U3B, không đổi clock/bypass. Key không xuất vào repository/evidence public.

## Kết quả thực chạy

Bridge r1/r2 bị chặn purpose: context NONE không đi qua phép rewrite trong upstream config_file.c. Sửa đúng ID đăng ký codesign-rauc; r3 valid đạt. r4 đạt31/31; review thêm null meta guard/final deadline/stat và cleanup regressions. Source cuối r5 đạt **35/35**, không skip/failure,1,029s, `build/evidence/ota-u3c1-release-reader/test.log`.

Bao gồm valid real signature/full payload/C++ parser; wrong CA/signature/payload/unsigned/EKU/expired/plain/hash/platform; signed oversized JSON/schema-invalid/version mismatch; FIFO/directory/symlink/hardlink/permission/size/keyring link; writer mở; pathname replacement/mutation; stdout/stderr cap; timeout khi pipe đóng; descendant cleanup/NoNewPrivs/FD leak/provenance/duplicate JSON. Negative metadata fixtures ký LAB bình thường. Hai lần focused31 rồi35, không full matrix.

Bridge chưa ASan: address-space cap không tương thích shadow memory; parser U3A có strict ASan19/19 riêng. Upstream static library hiện Release chưa sanitizer. Chưa nhận C1 là sanitizer/QEMU/ARM64/board/HIL pass hoặc real OTA install/boot. QEMU trước đó256MiB/hai Ethernet và file confirmation model là checkpoint khác. Chưa commit/push/CI mới.

Evidence verification.json xác nhận28 source input khớp (manifest SHA c9523ed28f98ba73c3017b84e00181152498f8a3eed18a9a3e2075c7e46f90b0), reader SHA463beefe1480fa95e809fb04fc7354c04b2ed55f61879d57e359876007af4d59, bản public không có key. Lần valid đọc riêng: parent peak RSS18272KiB, child max11780KiB; đây là high-water từng process trên host, không là concurrent peak, target measurement hoặc reservation256MiB.

Các hash/RSS C1 ở trên là lịch sử reader v1/r5. [Native verifier C2B](ota-native-release-verifier.md) nâng bridge v2 và đã chạy lại35/35 Python trên helper rebuild v2-r1; evidence hiện tại `build/evidence/ota-u3c2-native-verifier/protocol-v2.log`. Không dùng hash v1 để attest helper v2, không suy host child RSS là QEMU budget.
