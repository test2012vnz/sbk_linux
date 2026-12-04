# RL09 — issuer startup từ boot và protected install context

Triển khai trong ủy quyền tự động, sau selection/startup CP1. Batch này bổ sung
issuer Linux thật; không bật default foreground/activation hoặc thay reader
refusal. Kết quả native không thay QEMU boot/install acceptance.

## Mục tiêu và phạm vi

- Thêm Linux-specific Manager target/header/cpp cho protected Root install
  context capture và issuer ConfigBranchBootAuthority. Core ConfigOwner không
  link Linux OTA/verifier. Schema context v1 dùng slot ID động, tối đa8slot/
  16KiB, uint64 decimal string, closed keys/depth/duplicate/type/IDs.
- Context `sbk.update.committed-install-context` là publication của Root install
  owner sau actual install readback và trước activation. Gen0 là trusted factory anchor;
  gen>0 có operation/job và release digest. Đọc từ actual Root-owned private root
  + strict owner.lock, không nhận caller JSON làm committed evidence. Publisher
  integration vào Root install journal là batch kế tiếp; không coi codec hoặc
  file có tên đúng là đã có producer.
  Context và selection phải durable trước enable target/trial; không đợi sau
  NOR activation effect mới ghi mapping, tránh boot vào target thiếu metadata.
- Issuer chạy trong privileged Manager bootstrap trước drop UID/worker startup.
  Giữ exclusive Root metadata leases cho context và selection (hai root riêng)
  tới handoff. Root publisher phải dùng cùng owner.lock. Nhận actual captured
  ObservedLinuxBoot + signature-verified current release files; tự capture self
  Linux system và match signed Manager executable. Boot UUID/slot/release phải
  đồng nhất với protected context và selection, không suy job từ selection.
- Kiểm lại native proof/pins trước issue. Grant startup ngắn hạn, giữ leases và
  snapshots, `valid()` chỉ kiểm clock/deadline/stop, không I/O dưới Owner lock.
  Clock phải sống lâu hơn grant. Caller release grant sau handoff/start để Root
  tiếp tục publish; không dùng grant làm lifetime authorization của ConfigOwner.
- Files: Manager Linux bootstrap header/cpp/CMake, focused native tests/CMake,
  technical docs/SESSION. Không thay COW payload/legacy metadata, không migrate
  document hoặc đổi protocol IPC. Producer/privilege-drop foreground wiring và
  actual reader floor vẫn phải nối, không tự nhận đã complete RL09.

## Kiểm thử

Gom implementation rồi incremental bootstrap test target và startup regression.
Root-context positive dùng actual private Linux root/lock/pinned file, kiểm
duplicate/types/overflow/slot bound, lock exclusion, replacement/cancel. Native
issuer không mint positive boot proof khi host không có NOR/block-root policy;
missing/projection-only inputs phải reject. QEMU positive cùng256MiB/haiWAN-LAN
sau Root producer/foreground/reader rollout, giữ image disk gate hiện hữu.
