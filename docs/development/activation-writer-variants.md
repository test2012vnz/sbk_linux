# Activation reader bridge R và writer W

Theo [plan](ota-activation-writer-variants-plan.md), sau
[dispatch recovery](activation-dispatch-recovery.md). CP1 native ngày04/12/2026
đạt260/260 +12/12 Python contract cases, UID65534 rerun58/58. Không đồng nhất executable với signed image
hoặc reader-first rollout đã được nghiệm thu.

Hai target mặc định giữ tên sbk-edge-rauc-trial-lab và
sbk-edge-rauc-health-owner-lab: activation default1, read1..2/write1. Hai target
tường minh sbk-edge-rauc-trial-dispatch-v2-lab và
sbk-edge-rauc-health-owner-dispatch-v2-lab có compile definition riêng
SBK_EDGE_LAB_ACTIVATION_DISPATCH_V2: activation default2, read1..2/write1..2.
Shared compile-time constant/default và PT_NOTE text được build cùng variant;
codec bind default/golden1 không đổi. Mỗi trial/owner có actual PT_NOTE hỗ trợ
install-generation. Hai variant dùng chung source/dependency CMake helpers.

Exact --activation-support query của trial là read-only, dùng được không Root,
chỉ trả build protocol và declaration. Không đọc boot, mount/device, journal,
secret, runtime config hoặc cấp quyền job. Mixed flags/override/duplicate query
không đi vào query path. Query không là authority; Root vẫn đo actual retained
images, reader/writer declarations, native binding/lease và source gate như
[contract](config-source-activation.md). W không bỏ image floor2, default-deny
provider hoặc yêu cầu protocol2 của COW mode.

Variant contract so actual R/W trial+owner ELF, strip rồi đo lại PT_NOTE, đối
chiếu query/default protocol qua UID65534 và host rejection. Không tự đưa W vào
image packaging, systemd hoặc baselineR9. Chưa actual R→W signed install/boot,
NOR/write/power-cut/ARM/QEMU/board. Group CP1 native giữ floor3,75GiB; dự toán
growth256MiB vì thêm hai executable/object và strip temporary, không hạ floor.
Sau checkpoint còn production Root job/reader/reservation provider, privileged
foreground, recovery lineage qua reboot và QEMU256MiB/haiWAN-LAN; tunnel sau.

## Checkpoint và cache

Attempt1 đã link cả R/W helpers nhưng disk-growth guard dừng ở test target,
không phải compile error và chưa có test result. Hai W full-debug ELF tổng
247.394.000B được copy sang `build/evidence/activation-writer-variants/artifacts/`
trên D và đối chiếu SHA trước khi strip bản native xuống28.674.352B. PT_NOTE
giữ nguyên; bốn W objects40.904.112B được dọn, có thể tạo lại từ cùng source.
Đây là giảm file/cache trong WSL, không công bố Windows C đã trả lại từng byte.
Content measurement của helper không thay actual signed-image/path authority.

Attempt2 chỉ build các R/test target còn thiếu; W tái dùng đúng source/cache và
SHA đã verify, không build lại objects đã dọn. Resume build40,240s; Root tests
14,176s +declaration0,120s; install contract1, owner R/W4+4, variants3 cases đạt.
Variants kiểm actual queries UID65534 trên original/native và stripped copies,
28 mixed/effect host invocations từ chối, hai variant chỉ khác declared write
range của activation-intent. Recovery28/declaration30 rerun UID65534 đạt, không
cộng distinct cases hoặc cộng lại260 của checkpoint trước.

Source50 SHA unchanged, cache SHA960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
ELF/XML/log/commands/nonroot, failed attempt và archive/strip SHA chain tại
`build/evidence/activation-writer-variants/`; resume không hạ floor3,75GiB,
growth192MiB không dừng, C cuối4.341.366.784B. Image gate6GiB chưa đạt; chưa
sanitizer/ARM/QEMU/newCI/Git/board hoặc actual NOR. RL09/P0 còn mở.

Native build/test chạy tại repo Linux với SBK_NATIVE_BUILD trỏ Debug build đã
configure BUILD_TESTING và các lab OTA dependencies như preset hiện có:

```sh
cmake --build "$SBK_NATIVE_BUILD" --target sbk-edge-rauc-trial-lab sbk-edge-rauc-health-owner-lab sbk-edge-rauc-trial-dispatch-v2-lab sbk-edge-rauc-health-owner-dispatch-v2-lab -j 1
python3 -B tests/integration/rauc_activation_variants_test.py "$SBK_NATIVE_BUILD/tests/sbk-edge-rauc-trial-lab" "$SBK_NATIVE_BUILD/tests/sbk-edge-rauc-health-owner-lab" "$SBK_NATIVE_BUILD/tests/sbk-edge-rauc-trial-dispatch-v2-lab" "$SBK_NATIVE_BUILD/tests/sbk-edge-rauc-health-owner-dispatch-v2-lab"
```

Rebuild W sẽ tạo lại objects và full-debug ELF; dự trù headroom rồi mới gọi,
không coi stripped W hiện tại là full-debug output mới. Image sẽ chọn đúng một
bộ helper tại canonical paths; batch này không thêm hai process chạy song song.
