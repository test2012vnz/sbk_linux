# OTA U3C2B: native verifier và signature-verified view

01/12/2026, theo [plan](ota-release-admission-plan.md). Đã chốt CP2 host và ARM64 compile/link; chưa target catalog/admission, updater install hoặc real A/B.

`sbk::edge::update_verifier` nối shared [StagedArtifact](ota-artifact-staging.md) với bridge RAUC thật và parser C++ [ReleaseDocument](ota-release-manifest.md). `SignatureVerifiedRelease` constructor private, giữ artifact/tool/keyring pins và immutable document. Không deserialise report JSON vào type này, không có caller-supplied verified bool. Chữ ký hợp lệ chỉ chứng minh nội dung phát hành; target/layout/data catalog, compatibility, migration/maintenance/job và install/Mark grant vẫn bước tiếp theo. Target trống phải unknown, không tự lấy platform do bundle khai làm actual target.

Trusted typed `ReleaseVerifierPolicy` do bootstrap/platform cung cấp: reader/sandbox/unsquashfs/keyring có path+SHA256 và optional trusted library directory. Không loader policy này từ bundle/Web. File mở qua trusted ancestor walk, không symlink/NUL; kiểm regular/single link/owner/mode, tools ELF≤32MiB, keyring private/euid≤64KiB, pin FD và hash/stat. Final library directory không group/other-writable kể cả sticky, không ':' có nghĩa path separator với loader. Context/libs/system OpenSSL config nằm trong trusted host/image boundary; executable hash không thay signed rootfs/dependency closure/provisioning policy.

Parent dùng posix_spawn, descriptor execution, FD3 bundle/FD4 keyring/FD5 target tool/FD6 launcher/FD7 owner lease, process group mới, signal mask/defaults, closefrom8 và chdir/. Environment whitelist, không shell hoặc argv từ bundle. Cần libc hỗ trợ GNU posix_spawn closefrom/chdir; board toolchain phải đáp ứng hoặc có adapter tương đương được nghiệm thu. Child owner phải là verifier, không global wait(-1)/SIGCHLD reaper lấy mất child.

Sandbox chỉ có hai fixed role signature/manifest, fexecve FD5 với argv cố định. Check expected parent PID trước/sau PDEATHSIG(SIGKILL), NNP, AS96MiB/CPU15s/core/file-write0; bridge vẫn self-limit/context NONE, manifest cat dùng cache4+4MiB/một processor. Sandbox/fixture child không sanitizer để giữ address-space cap. Parent/parser/staging có sanitizer riêng. FD7 giữ cùng flock description qua exec đến khi child thực sự exit, bổ sung cho shared pin/PDEATHSIG nếu owner chết lúc kernel I/O chưa thoát. Không public lease FD qua API caller.

Đây là resource/exec launcher, chưa seccomp/LSM isolation. Child giữ UID/capability của updater; deployment phải dùng updater UID/capability policy đã phân quyền, không coi NNP là tự drop root. Sandbox không có install/Mark/mount hoặc arbitrary command.

Poll hai pipe đồng thời, stdout metadata4KiB/manifest128KiB, stderr16KiB rồi bỏ raw text. Check deadline/cancel/suspend và hard wall≤30s. Child leader được quan sát bằng waitid WNOWAIT, kill process group trước reap để tránh PID reuse; descendants giữ pipe sau leader exit cũng bị dừng. Blocking kernel I/O vẫn không có hard real-time guarantee. Không giải nén rootfs hoặc ghi manifest tạm; parser C++ nhận string_view trong RAM có trần.

Bridge protocol **v2** thêm `valid_from_utc_ms`/`valid_until_utc_ms`: giao khoảng hiệu lực của verified X509 chain, từ OpenSSL ASN1_TIME, không caller input. Purpose codesign-rauc/current-time verification vẫn giữ. V1 thiếu thời hạn bị từ chối. Metadata root closed/unique keys/depth, hashes lowercase/nonzero, integers thực/range và platform/version phải khớp parsed document.

View kiểm UTC OS trong chain interval, original monotonic/boottime window và stop_token không được renew/bỏ qua, TTL≤maximum_wall_ms, pinned file identity và staged pin trước khi trả hoặc khi check lại. Keyring/tool path/inode/content metadata đổi làm invalid, không cache qua reboot. Time-service validity/generation phải nối ở admission/job sau; verifier không set UTC/RTC hoặc bỏ verify khi giờ lỗi.

CP0 synthetic boundary14/14, sau đó18/18; source sau review owner death/policy/NUL đạt21/21 Debug. UID/GID65534 không root21/21 đã đạt. Synthetic helper ELF chỉ chứng minh boundary; chính fixture kiểm NNP/resource thực, không là crypto test. Pre-fix logs tái hiện library search /tmp/colon và NUL tool/root bị nhận; sau sửa được chặn.

Protocol v2 Python reader regression35/35 với bridge rebuild đạt. Native real signed LAB r3 đạt14/14: signature/payload/CA/EKU/time/plain, hash/platform header mismatch, invalid schema/version/oversize, positive parsed view/retained pin. Một bundle khác platform nhưng signed/header/product khớp vẫn được xác thực nội dung; default target assessment unknown, install_authority=false. Không nhập nhằng authenticity với compatibility/admission. R1 harness nhầm header-only mismatch nên thất bại đúng tại metadata_mismatch; sửa fixture/expectation, không nới verifier.

Chốt CP2: full Debug1082 registered có **1081 pass/1 skip/0 fail**,781,66s; skip optional vpn-credential-store-process chưa bật, không tính đạt. Strict ASan/UBSan **44/44** (native21+staging23), actual signed positive ASan1/1; Clang19 TSan native21/21; UID/GID65534 không root21/21. ARM64 Release library+sandbox+native probe compile/link đạt, ELF AArch64; chưa có ARM RAUC helper/package nên không nhận là verifier guest/QEMU pass. Không lặp full Debug/Release matrix sau mỗi patch; chỉ một full Debug ở source freeze, subset sanitizer theo boundary.

Evidence `build/evidence/ota-u3c2-native-verifier/verification.json`: **517 source inputs** hiện tại được hash/verify, manifest SHA80b957172695262c01b0b48d4d18bde6fa3f2f49bd01ecdfc584a8ad647d5680; compile commands/archive/binary hashes Debug/ASan/TSan/ARM64 và bridge v2 SHA73283c32b22696f80e1919a667c368708adeaa44d355e595ea2ac18e62938d92. Source local trên7be9156, chưa commit/push/hosted CI mới. Export allowlist không private key; valid lab rootfs payload vẫn inert, không firmware phát hành.

## Lệnh đã dùng

```sh
cmake --build /var/tmp/sbk-edge-iec104-linux-debug --target sbk-edge-ota-verifier-tests sbk-edge-release-verify-probe -j2
/var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-ota-verifier-tests
python3 tools/ota/test-native-release-verifier.py --reader-json /var/tmp/sbk-edge-rauc-reader-v2-r1/reader.json --probe /var/tmp/sbk-edge-iec104-linux-debug/tests/sbk-edge-release-verify-probe --sandbox /var/tmp/sbk-edge-iec104-linux-debug/apps/update-agent/sbk-edge-ota-reader-sandbox --lab /var/tmp/sbk-edge-rauc-bundle-spike-r4 --extra-lab /var/tmp/sbk-edge-release-reader-v2-tests-r1 --output /var/tmp/sbk-edge-native-release-verifier-r3
ctest --test-dir /var/tmp/sbk-edge-iec104-linux-debug --output-on-failure
```

Các path là run host đã thực hiện; chọn output mới để tái hiện. Cert/key chỉ LAB từ U3B; hết hạn thì tạo lab mới, không sửa clock/no-verify. Native probe là development/test config importer, report chỉ evidence, không endpoint/production policy loader. Kế tiếp [actual target/catalog C2C](ota-target-catalog-plan.md), rồi maintenance/job/privileged effect gate/real A/B. Giữ QEMU256MiB/hai Ethernet WAN/LAN; tunnel/board hoãn, không ghi host block device.
