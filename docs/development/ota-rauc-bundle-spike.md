# OTA U3B: RAUC bundle signature spike

01/12/2026. [Plan](ota-release-admission-plan.md), tiếp sau [manifest core](ota-release-manifest.md). Đây là tool/signature/userspace-payload spike thật trên Linux host. Chưa có production VerifiedBundleView, install job, RAUC daemon/adapter, rootfs A/B hoặc board/HIL; không dùng kết quả này thay U3C/U3D.

## Pin và host prefix

dependencies.lock.json có RAUC1.15.2, commit `4fb7c798d6ae412344fb8f8d310d773046af3441`, source SHA256 `db9c9c60f3518683724184e1f32ad8f4b08463942f13907a83c14617fd699e90`, LGPL-2.1-or-later, host_tool_only. [Release upstream](https://github.com/rauc/rauc/releases/tag/v1.15.2) và source commit được đối chiếu; archive tải TLS và pin SHA, không công bố đã verify tag GPG local. Entry này chưa link thêm RAUC/GLib vào gateway hoặc khóa ABI daemon cho board.

`tools/ota/prepare-rauc-host.py --output FRESH_ROOT` chỉ chấp nhận root mới dưới /var/tmp hoặc workspace build. Không overwrite/delete build khác. Verify source trước safe tar extraction (entry/size/path budget). `apt-get download` lấy22 package .deb vào root riêng, `dpkg-deb -x` không chạy maintainer scripts/apt install/update hoặc tạo account/daemon. Version/arch/SHA từng package nằm rauc-tool.json. Host compiler multiarch chọn prefix pkg-config/library, không hard-code SDK/máy phát triển.

Meson release,2 worker, create/JSON bật; service/network/streaming/GPT/composefs/tests/PKCS11/docs tắt, wrap-mode=nodownload. PATH/PYTHONPATH/PKG_CONFIG_SYSROOT_DIR/PKG_CONFIG_PATH/LD_LIBRARY_PATH chỉ áp dụng process con. Host OpenSSL3.0.13 và GLib2.80.0; package versions thực tế có trong evidence, không suy ABI target. Không install target vào /usr/etc hoặc start RAUC service. rauc --version đã trả1.15.2, binary SHA `8c31e00e60f4c30da10153d076f53828c76ac002a7e1913c118a8bb53d44fdfc`.

Lượt build r1 fail tại Gio thiếu mount/selinux .pc; Meson không tự download fallback. Bổ sung dependency closure trong prefix, r2 build thành công. Upstream source không bị sửa. Process timeout/exception kill+reap process group; không shell string từ manifest.

## Lab trust và input

`tools/ota/rauc-bundle-spike.py` nhận tool metadata đã build, kiểm source entry/binary SHA khớp lock, probe executable và một /var/tmp root mới0700. Key/signer CA chỉ LAB, umask077, không đưa vào source/export/board. Bundle content chỉ gồm64KiB inert rootfs.img, release-v1.json fixture và manifest.raucm; không chứa key hoặc image triển khai thật. Hai file never-installed*.img có sentinel/hash, được kiểm nguyên vẹn cuối test.

RAUC system.conf lab dùng bootloader=noop, slot chỉ trỏ regular files trong lab, bundle-formats=verity. Wrapper chỉ cho bundle/info/extract; không gọi install/mount/write-slot/status/daemon. Chặn --no-verify/--no-check-time/--trust-environment. Đây là giới hạn wrapper test, không thay production privilege boundary. CLI timeout30s, output đưa vào file và kiểm cap256KiB trước đọc; input/output do fixture bounded, chưa là reader an toàn cho artifact remote bất kỳ.

Keyring dùng check-purpose=codesign và use-bundle-signing-time=false. R1 signer codeSigning bị implicit CMS purpose từ chối; cấu hình đúng purpose đã sửa, không bỏ verify hoặc đổi EKU thành bất kỳ cho policy chuẩn. Negative artifact SSL-only được tạo bằng config kiểm sslserver riêng, rồi policy codesign thật phải từ chối. [RAUC purpose/time config](https://rauc.readthedocs.io/en/v1.15.2/reference.html#keyring-section), [certificate usage](https://rauc.readthedocs.io/en/v1.15.2/advanced.html#certificate-key-usage-attributes).

Cert hết hạn test có lifetime15s, verify một lần khi còn hạn rồi đợi UTC thực hết hạn. Không chỉnh CLOCK_REALTIME/RTC/NTP hoặc tắt time check. CA LAB có lifetime ngắn, không dùng làm trust release. Report/log không chứa private key bytes; root private giữ key phục vụ lab, export chỉ allowlist file không secret.

## Binding metadata và kiểm thực tế

RAUC manifest `[meta.sbk-edge] release-manifest-sha256` nằm trong nội dung được ký, ràng buộc bytes sbk-release.json. `rauc info --output-format=json-2` v1.15.2 trả top-level update/images/manifest-hash/bundle/meta; không có wrapper manifest (đã sửa assumption từ lượt r2). Sau RAUC extract verify, read-only C++ `sbk-edge-release-probe` parse bằng ReleaseDocument, trả metadata_only/raw SHA/release/compatible/version. Python spike đối chiếu SHA với signed meta và compatible/version với model target; không dùng JSON verified=true hoặc biến probe thành authority.

| Ca | Gate/kết quả thực chạy |
| --- | --- |
| Valid | Signature + full extract + image hash + parser C++/raw manifest hash khớp |
| Wrong CA | Verify error unable to get local issuer certificate |
| Signature tamper | Signature verification failed (RSA verification error) |
| Missing signature | Signature size is0 bị từ chối |
| Payload tamper | Info trả0, full extract từ chối bundle payload is corrupted |
| Signed wrong product hash | Signature hợp lệ, product hash coupling từ chối |
| Signed wrong platform | Signature hợp lệ, product compatible preflight từ chối |
| Plain format | Policy verity từ chối format plain |
| Trusted CA/wrong EKU | codesign từ chối unsuitable certificate purpose |
| Expired cert | Current-time verification từ chối certificate has expired |

Script kiểm cả nonzero return code **và đúng nguyên nhân stderr**, tránh nhận lỗi command/config thành pass của security gate. Wrong platform/hash là product preflight của spike, không tuyên bố RAUC info tự thực thi mọi compatibility policy. Fixture A/B/platform/ABI/component hashes chỉ là model, chưa cross-check installed artifact inventory hoặc catalog thật.

## Finding bắt buộc mang sang U3C

Info success không chứng minh toàn payload chưa bị sửa: spike đã tái hiện exit0 với một block payload bị sửa. Pinned source extract_bundle gọi check_bundle_payload trước unsquashfs, actual extract đã từ chối. Do đó production không được tạo full-payload VerifiedBundle từ info alone hoặc bool caller gửi. Metadata authenticity, product bytes hash, payload integrity, compatibility và target/job context là các gate riêng.

Extract toàn rootfs chỉ phù hợp spike nhỏ, chưa là giải pháp production storage/eMMC/256MiB. U3C cần reader/verifier bounded, dùng chính pinned RAUC payload verifier hoặc API phù hợp để kiểm toàn payload trước authority mà không unpack/write lại toàn image chỉ để đọc JSON; không tự viết thuật toán Merkle crypto hoặc thay unsquashfs bằng helper giả. Thiết kế/source này còn bước sau, chưa triển khai. Mark D-Bus thiếu opID/deadline và privileged effect/grant/readback gate U3D vẫn mở, không được coi signature spike là confirm/rollback thật.

## Chạy lại và evidence

```sh
python3 -B tools/ota/prepare-rauc-host.py --output /var/tmp/sbk-rauc-host-NEW
cmake --build NATIVE_BUILD --target sbk-edge-release-probe -j2
python3 -B tools/ota/rauc-bundle-spike.py \
  --tool-json /var/tmp/sbk-rauc-host-NEW/rauc-tool.json \
  --probe NATIVE_BUILD/tests/sbk-edge-release-probe \
  --output /var/tmp/sbk-rauc-spike-NEW
```

Host build r2 và spike r4 đạt10/10 gate. Không suy count từ số command: report.cases có đúng10 boolean đã assert, cùng rejection reason và sentinel hashes. Bundle signature/parser smoke không là CP2 gateway runtime; U3A19/19 Debug/ASan và ARM64 compile là evidence riêng. Chưa chạy lại full matrix/QEMU cho tools chưa link service; CI source/new tool chưa commit/push/hosted run. Cụm evidence export/source hashes/manifest lưu ở SESSION checkpoint sau.
