# Activation dispatch witness và phục hồi

Theo [plan](ota-activation-dispatch-recovery-plan.md). CP1 native ngày04/12/2026
đạt260/260 và5 Python contract cases; UID65534 rerun58/58. Không dùng
SourceGate186/37 làm bằng chứng cho journal mới, không bật production writer2
hoặc công bố QEMU đã kiểm protocol2.

## Phiên bản và reader-first

Activation intent1 giữ nguyên bytes/schema. Intent2 thêm dispatch_protocol bằng
receipt-stage-v1. Nó dùng cùng Root journal family nhưng reader phải công bố
read activation-intent1..2. Default declaration mới là reader bridge: read1..2,
write1. Không nâng actual writer bằng boolean của RPC. Actual Root actor yêu cầu
current image writer declaration chứa2, cả current/candidate đọc mọi observed/
potential version trước protocol2; default CLI vẫn protocol1. Writer W/reader-
first rollout và production COW composition phải nối riêng trước sử dụng2.

Inventory lấy activation version range thật qua toàn history, kể cả complete
staged intent, thay hard-code1. Partial staging vẫn pending/unknown, không báo
known-absent. Predicate activation dùng prospective intent/receipt requirements
riêng; không đổi observed inventory fingerprint hoặc gọi pending là completed.

## No-grant và may-grant

Chỉ intent2 mới cho suy no-grant từ absence receipt.next/receipt.json. Parent
gọi prepare_activation_dispatch trước send: tạo receipt.next bằng O_EXCL, body
pending witness bind intent SHA, file fsync và directory fsync. Trả published
mới được send; file đã tồn tại, kể cả empty/partial, là may-grant và không tự
regrant. Marker không là terminal receipt, không báo effect đã xảy ra.

Receipt sau effect ghi lại **cùng staging inode**, không unlink witness trước
write/truncate. Sau fsync rename no-replace sang receipt.json rồi sync dir.
Crash luôn còn staging hoặc committed receipt. Partial staging được sửa chỉ
bằng actual conclusive readback trong trusted Root actor; complete foreign
marker/receipt bị reject. Không ghi đè committed record, không tạo activated
receipt2-flow khi không có witness. fsync model chưa là power-cut/HIL evidence.

[B2a dispatch capacity](dispatch-capacity.md) bổ sung private preallocated inode
ngoài namespace journal, rồi move cùng inode thành witness trước send. Receipt
overwrite đủ bytes trước truncate cuối, không truncate0 làm mất reservation.
Required COW phải cấp resource directory/lease và giữ resource tới completion;
legacy path không được gọi là whole-job reservation. CP1 mới252native/163UID
được ghi riêng ở technical đó;260/58 ở đầu tài liệu là checkpoint lịch sử của
dispatch protocol, không là kiểm current resource code hoặc consumed recovery.

B2b.1 đã thêm read-only reopen và finish canonical staged receipt qua
reboot, giữ historical bytes thay vì rewrite recovered/boot. Capability backend
là optional ELF note riêng, không suy từ record read1..2. Required recovery cần
actual pair capability và resource leases; native helper chưa advertise trước
global owner/foreground wiring. Xem [technical](dispatch-capacity.md) cho state,
compatibility và phần chưa kiểm; CP1 host271/UID193 và contract1/1 đã đạt, chưa
dùng kết quả host làm bằng chứng QEMU pass.

## Actual actor và quyết định phục hồi

Recovery decision là policy DTO, không authority. Root vẫn kiểm lab/native boot,
global owner lease, source/target image hashes, actual reader/writer floor,
quiescence, full NOR preimage và deadline trước ghi. Có các nhánh:

- Fresh: durable intent trước grant. Complete unpublished draft được reuse đúng
  operation/bytes; partial JSON draft chỉ xóa khi chưa có main intent, same boot/
  source, exact installed preimage và SHA CAS. Không xóa foreign complete JSON.
- Intent2 cùng boot/no witness/exact preimage: retry cùng immutable intent và
  operation, không mint ID để che pending. Append protected bounded log cũ;
  log không là authority, chỉ journal protocol2 chứng minh no-grant.
- Intent1 đã publish, witness/receipt hiện hữu, reboot hoặc changed NOR: chỉ
  inspect/reconcile, không cấp thêm grant. Same-boot prepared intent2 khi inspect
  vẫn pending, không tự terminalize thành cancelled. Reboot chỉ observe; còn
  cần explicit job cancellation/new-attempt lineage để thử lại an toàn.

Root metadata/source gate vẫn chạy ở mỗi allowed dispatch. Dispatch witness
được sync trước Parent send; sau marker lại kiểm clock/source/deadline/NOR.
Nếu quá hạn sau marker, giữ may-grant và observe-only, không đoán đã không gửi.
COW required mode cần protocol2; không chạy legacy writer1 để né recovery gate.

## Checkpoint native và giới hạn

Đã kiểm v1/v2 codec, no-witness decision, legacy no-regrant, reader bridge/floor,
actual inventory committed2/staged2/mixed1..2 qua hai generation, partial draft
cleanup/hash, witness scope, protected log, publication cuts và fork process-
death trong presence-preserving receipt. Root reader/source230 +declaration30
đạt; subset recovery28 +declaration30 chạy UID65534 cũng đạt, không cộng thành
distinct tests. Hai Python suites đạt1+4 cases: install/trial16 host invocations
vàhealth-owner7 host role invocations từ chối; query/strip/PT_NOTE cũng kiểm.
Chưa có positive native NOR effect trên host.

Attempt1 phát hiện missing activation dependency ở target root-reader-source;
đã link đúng library, không dùng include-path workaround. Attempt2 incremental
build65,907s; source tests23,501s, declaration0,119s; contracts0,220s/0,519s.
Source49 SHA không đổi trong run, cache/ELF/XML/log/nonroot lưu tại
`build/evidence/activation-dispatch-recovery/attempt2/`; attempt1 được giữ với
compile failure. Cache SHA giữ960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
Disk guard3,75GiB/growth128MiB không dừng; C cuối4.670.365.696B. Không clean
build/full matrix hoặc mới CI/Git trong checkpoint này.

Chưa ASan/TSan/ARM/QEMU/board/HIL; process death không là power-cut. RL09/P0 còn actual
job/reader/reservation provider, privileged foreground, reader-first và recovery
job qua reboot; giữ RAM256MiB/haiWAN-LAN, tunnel để sau.

Sau checkpoint này, [executable R/W variants](activation-writer-variants.md)
đã đạt CP1 riêng, có writer2 build tường minh; default R vẫn writer1. Chưa đưa
W vào image hoặc reader-first boot rollout. Evidence source49 ở trên là trước
variants; source50/checkpoint kế tiếp kiểm lại260 và actual variant contracts.
