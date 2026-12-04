# Checkpoint C2B1: main updater qua inherited Root channel

Ngày02/12/2026, CP1 theo [kế hoạch](ota-boot-confirmation-channel-plan.md),
tự duyệt trong quyền tự động P0. Source/worktree chưa commit; không push/CI.
Native Root source là synthetic fixture, không native boot admission hay RAUC.

## Phần đã triển khai

Codec version1 closed/bounded trong libs/update development; Linux backend
pin Root creator qua SO_PEERCRED/SO_PEERPIDFD và SCM_CREDENTIALS từng response,
client boot/namespaces và original clock window. Response sai/cũ/FD injection,
timeout/cancel/peer exit làm đóng channel. Confirm ACK không tạo receipt.

Mode `--development-boot-confirmation` trong actual updater dùng đúng
ConfirmationOwner/TrialJournal/ServiceHealthAdapter với UID/GID khác0, không
file backend. Root source phải tự kiểm actual image/boot/data, caller birth và
namespaces/health/effect; client không thể đọc namespace links của Root bằng UID
thường. Main mode chưa có source/installed catalog hay install authority.
Mode cũ và persistent config/IEC104 schemas không đổi.

## Evidence đã chạy

`build/evidence/ota-u3d5c2b1-confirmation-channel/r2/` khóa656 source inputs,
manifest SHA256 `7dd48005f67392f385f25a55d5aab39375888de1cf2632d2d6edc52230c629c7`.
So source trước/sau mỗi driver không đổi; mọi jobs terminal0/reaped.

| Kiểm tra | Kết quả thực tế |
| --- | --- |
| Native incremental group | Đạt18,065s |
| Channel/codec unit | 10 cases đạt,0,126s gtest |
| ConfirmationOwner regression | 24 cases đạt |
| ServiceHealth regression | 15 cases đạt |
| File backend regression | 19 cases đạt |
| Native process group | 5 channel +9 file-mode cases đạt,15,214s driver |
| ASan/UBSan affected targets | Build đạt140,228s;10 unit +5 channel process cases đạt |
| ARM64 main updater | Incremental build đạt33,894s; chưa chạy mode mới trong guest |

Native68 unit cases không skip/disabled/failure; ASan unit cũng không skip.
Process fixtures chạy updater UID21005, CapEff0/NoNewPrivs1, qua actual kernel
credentials và socketpair; Root mock vẫn chỉ sinh BackendObservation tổng hợp.
Đã kiểm Root creator chết, live nonroot creator, foreign Root sender cùng endpoint,
replay/session/context/future/oversize, SCM_RIGHTS đóng fd, deadline/cancel,
healthy probation, unhealthy không dispatch, EOF ngừng, accepted ACK không receipt
và lost reply→actual main journal confirm_intent→resume với receipt không gọi lại.
Lost reply ở đây là synthetic remote effect, chưa là RAUC/NOR v3/v4 crash proof.

Build ASan chỉ chọn hai affected targets; cache closure cũ cần42 compile/link
steps, không phải full matrix. Native/ARM dùng cache sẵn, không tạo sysroot/build
clone hoặc full QEMU images. Không chạy TSan/full Debug/Release matrix ở C2B1;
component mới có serial owner, không thêm production worker thread.

Main executable SHA256 (unstripped build outputs):

- Native Debug: `e4612f0297d91bca1fabfbdec95898705d34a3d31d55824e51b48341fe9b87f4`.
- ASan/UBSan: `4f37806d217007ab0bfe614b09ce956544050ad35e20d25921e8e4bb012b7572`.
- ARM64 Release: `34eca8912fe0cf97a74cce9dd71346872ca396becac27f0c10e8ddff73f40f58`.

## Chưa đạt và bước tiếp theo

Actual Root broker/RAUC writer chưa nối kênh này, nên actual_rauc_health_grant=false;
chưa production admission, fresh counter reset mỗi boot A/B, repeated cold boots,
QEMU timing/RAM hoặc actual RAUC reply-loss mới. C2A r8 vẫn là evidence guest hiện
hành, không được đổi nhãn bằng native channel pass. Kernel board chưa chốt;
SO_PEERPIDFD/time namespace support cần tích hợp target, không fallback ngầm.

C2B2 phải giữ một install/effect owner, prewarm RAUC trước probation, binding
durable full job/boot/main-operation và native readback. Không tạo Root broker giữ
lease rồi gọi helper khác tranh cùng lease; mọi effect phải qua cùng owner hoặc
handoff lease được kiểm chứng. Preflight image hash có thể chậm; bằng chứng phải
được pin và revalidate đúng nguồn tại grant, không gắn timestamp mới lên hash cũ
hoặc nới original500ms thành5s. Sau đó mới fault/reboot A/B trên QEMU256MiB/hai NIC
và independent raw audit. Các hạng mục main target/admission, first image-write
gate, reciprocal update/data rollback và C3 vẫn giữ nguyên phạm vi.

## Bổ sung generation LAB ngày 03/12/2026

Native channel mode nhận tùy chọn `--operation-budget-ms=N` với số nguyên
10..1000, tối đa một lần, cùng `--enroll` tùy chọn. Bỏ tùy chọn giữ 500 ms.
Budget được đặt trước khi tạo issued/deadline cho từng request; không gia hạn
request đã phát, không đổi wire version hoặc trần 1000 ms của channel.
File-backend mode và default `ConfirmationOptions` giữ nguyên.

Root launcher của generation config v4 truyền đúng budget 1000 ms; legacy
launcher giữ default 500 ms. QEMU R4 đã chứng minh cold health có thể hết
500 ms sau intent/plan và bị guard chặn trước erase: NOR thực vẫn đúng
preimage. Đây là cấu hình window mới cho pipeline có durable plan/proof,
không biến operation cũ hết hạn thành quyền ghi mới.

Regression channel có ca trả lời hợp lệ chậm 600 ms trong original window
1000 ms và từ chối budget ngoài contract trước dispatch; các ca default
500 ms, lost reply, ACK-only và resume/no-regrant vẫn chạy. Group Debug
channel/Owner/observer đạt **3/3**, ASan/UBSan channel/Owner **2/2**. Updater
và Owner cross-build AArch64 đạt, gateway package mới pin updater ELF đã
strip. Log tại `build/evidence/ota-generation-v5/r4/`. Fresh R5 đang kiểm
actual cold boot và reciprocal install; chưa là nghiệm thu board/production.
[Technical generation](ota-install-generation-journal.md#ngân-sách-request-của-generation-lab).
