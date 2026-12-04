# RL09 — executable reader bridge R và writer W

Ngày04/12/2026, phạm vi P0/OTA tự triển khai đã được người dùng ủy quyền. Tiếp
sau [dispatch recovery](activation-dispatch-recovery.md), không tự commit/push.

## Mục tiêu và phạm vi một nhóm

Tạo hai executable variants tường minh cho reader-first, giữ mặc định R đọc
activation-intent1..2/ghi1. W chỉ được build bằng macro riêng, default actual
activation actor2 và PT_NOTE write1..2 đi cùng. Không dùng file JSON của caller
hoặc RPC boolean để nâng writer. Actual image floor trong actor vẫn bắt buộc:
current khai báo write2, cả current/candidate đọc2 và tất cả potential versions.

1. Cùng một compile-time constant quyết định default protocol và declaration
   text. Intent codec bind default1/golden giữ nguyên. Không đổi protocol wire.
2. CMake thêm trial-dispatch-v2-lab vàhealth-owner-dispatch-v2-lab, dùng chung
   source/dependencies với R qua helper tránh wiring lệch. Default R target giữ
   tên cũ. Không sửa image packaging hoặc bật service/production COW foreground.
3. Trial có exact read-only --activation-support query cho diagnostic kiểm
   build variant, không Root/native state/boot/device I/O. Mixed/duplicate flags
   vẫn reject qua role guard. Query không là authority; Root actual FileViews/
   signature/native evidence vẫn là gate. Không log secret hoặc config payload.
4. Contract test dùng actual R/W ELF, strip rồi đo PT_NOTE, so query/default
   protocol và declaration tương ứng; đổi invocation không đổi variant. Kiểm
   host effect roles/mixed query từ chối trước native access; query UID65534.

Files: tests/lab/rauc_journal_readers.hpp, rauc_activation_guard.hpp,
rauc_trial_lab.cpp, tests/CMakeLists.txt, integration contract mới; technical và
SESSION cập nhật cùng nhóm. Không đổi frozen R9, không thực hiện NOR trên host.
R/W executable chưa là R/W image hoặc reader-first boot rollout đã kiểm.

## Kiểm thử và tương thích

Gom viết/kiểm tĩnh rồi một CP1 incremental cho R/W trial+owner và Root source/
declaration tests; chạy260 regression cùng actual variant/strip/host contracts.
Không full Debug/Release/sanitizer/ARM từng bước. Dùng disk floor3,75GiB và
growth256MiB cho hai executable/object mới và strip temporary, không hạ image
gate6GiB. Các test model UID65534 vừa đạt dùng lại
nếu inputs liên quan không đổi; header declaration đổi thì xác minh lại subset.
Chưa ARM/QEMU256MiB/haiWAN-LAN, boot/power-cut/HIL hoặc actual whole-job lease.
Sau nhóm này còn Root job/readers/reservation issuer, foreground, cancellation/
new-attempt qua reboot, actual signed R→W image composition và QEMU nghiệm thu.
