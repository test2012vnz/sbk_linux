# RL09 — OTA hai chiều và cold boot trên QEMU

Ngày 03/12/2026. Checkpoint tích hợp LAB của
[kế hoạch reciprocal](ota-reciprocal-install-plan.md), không đóng toàn bộ RL09.
Source cục bộ trên baseline `f3f402c5f8a584bb51671a10890039d17b21ad18`, chưa
commit/push hoặc có hosted CI mới.

## Kết quả đã kiểm

R7 terminal **0**, thời gian launcher 954,803 giây. Năm QEMU process độc lập
chạy ARM64, RAM 256 MiB, đúng hai Ethernet WAN/LAN. Mỗi boot có boot UUID,
slot/kernel selection, hai MAC và RAM được kiểm từ guest. Clock dùng
`-icount shift=0,sleep=off`; kết quả chức năng không là timing/throughput board.

| Bước | Image đang chạy | Kết quả |
| --- | --- | --- |
| 0 | A0 provision | Signed verity bundle B1 được cài/đọc lại, activate B |
| 1 | B1 | Native health v5 và Main confirmed; last-good generation 1/revision 1 |
| 2 | B1 cold boot | Native/Main confirmed, append revision 2; signed install/readback/activate A2 |
| 3 | A2 | Native/Main confirmed; last-good generation 2/revision 1 |
| 4 | A2 cold boot | Native/Main confirmed; append revision 2 và pin hash proof trước |

Audit sau khi QEMU đã dừng kiểm hai cặp install/activation với exact raw SHA,
bốn health intent/receipt/plan/last-good và hai revision chain. Bốn original
request window đều 1000 ms, mỗi health effect dispatch một lần; không gia hạn
request cũ. Lượt này không dùng committed transport resume và không chủ động
inject lost reply.

Quiescent slot A khớp hash A2, slot B khớp B1; readonly disks và NOR sentinel
giữ nguyên. Actual NOR cuối có order `A B`, A=3/B=3, install generation 2;
health marker/sector hash khớp exact last-good cuối. Không còn staging `.next`.
Kiểm journal trên bản sao regular-file bằng e2fsck exit 0; original image không
bị sửa. Không mount/ghi block device host.

Config primary/polling/time-policy version, hardware/content hash, archive
branch và identity digest giữ đúng qua năm boot. Đọc trực tiếp persistent
reference/identity digest trên disk sau cùng khớp report; không export identity
body hoặc key files. Minimum MemAvailable sampled 127648 KiB và maximum tổng
process PSS sampled 81840 KiB; đây không là peak bound hoặc số đo board/HIL.

## Lỗi tìm được và tối ưu

R1–R6 giữ riêng bằng chứng lỗi. Các sửa chính gồm overlay đủ Python closure,
U-Boot scratch dùng local Hush, original window budget được khai báo trước
request và host counter model lấy từ actual activation/last-good. R5/R6 có
plan nhưng chưa effect; audit raw NOR giữ đúng preimage, không tự cấp lại grant.

Debug clone xác định hết original window trong bước chuẩn bị health. Gộp các
scan liên tiếp thành snapshot theo giá trị và dùng lại một fresh snapshot cho
binding/revision. Memoize validation thuần theo exact bytes/Kind, FIFO theo
thread tối đa 128 key/512 KiB logical bytes; hit tạo JSON mới. File bytes,
quyền/stamp/hash, reader floor, actual native context và deadline vẫn kiểm tại
boundary. Không thay wire/schema/version hoặc biến metadata cache thành quyền
ghi. [Technical](ota-install-generation-journal.md#memoization-của-codec-lab-theo-exact-bytes).

## Component và artifact

- Coverage **181/181 Debug + 181/181 ASan/UBSan**: 33 parser, 139 source/journal,
  tám scope UID 65534, một requester cần root chạy bổ sung riêng. Owner contract
  1/1 mỗi build, sanitizer có leak detection và halt-on-error.
- Incremental build nhóm parser/source/scope/Owner; ARM gồm install, trial,
  Owner, boot-effect và RAUC-effect. Năm actual ELF64 AArch64 được hash; Owner
  note v5/tám format. Ba selected cache không pending. Không chạy full matrix.
- 72 source input manifest SHA
  `9d0fca002977619dba22cfd546ed73c3706078d8680c8a1d7348bfe373cfd836`.
  Source overlay ZIP 299628 byte, SHA
  `83204719b8179d5e8ffe5e2c90bf6396c35b0634b03c6dab3375cec66bc72ec0`;
  archive round-trip đã kiểm với từng input. Reproduce từ baseline cùng overlay,
  pinned toolchain/dependency và command/config trong evidence.
- Component commands/logs/corpus ở `build/evidence/ota-generation-v5/byte-validation/`.
  R7 command/status, input verification, per-boot events/serial, source ZIP,
  frozen record bytes, `sequence-audit.json` và `runtime-audit.json` ở
  `build/evidence/ota-generation-v5/r7/`. Input verification là snapshot trước
  nghiệm thu; final result dựa status/report và các audit sau quiescence.

## Các gate còn mở

Chưa nghiệm thu deliberate lost-reply recovery, fault cuts/storage reservation,
history high-water/GC, post-confirm fallback và kết quả job đúng target release,
reader-first rollout từ artifact cũ, hoặc actual owner COW migration. Kế tiếp
theo [fallback plan](ota-post-confirm-fallback-plan.md), rồi retention và
[COW Manager config](ota-config-cow-plan.md). Không dùng positive sequence này
thay bằng chứng upgrade bridge hoặc migration/rollback.

Production admission vẫn false; chưa board/HIL, physical power-cut, eMMC wear,
hard memory/real-time bound. Tunnel và thao tác board thật để sau. RL09 giữ
nguyên ID chưa gạch ngang trong kế hoạch tổng.
