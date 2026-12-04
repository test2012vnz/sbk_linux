# RL09 B2a — capacity inode cho dispatch witness/activation receipt

Ngày04/12/2026, scope P0 tự động đã ủy quyền. Sau B1 metadata job,
global install/reader/source/reset authority vẫn B2b; không tự commit/push.

## Vấn đề và triển khai một nhóm

Journal protocol2 giữ tên staging nhưng đang truncate0 trước receipt, làm mất
extent đã reserve. Precreate receipt.next trước grant cũng sai vì presence đã
có nghĩa may-grant. Không dùng ballast hoặc copy sang inode mới sau dispatch.

1. Journal reserve_activation_dispatch dùng actual durable intent2 và global
   owner lease, private resource directory/owner.lock riêng, cùng filesystem với
   journal. File4KiB/attempt và immutable manifest bind intent SHA/generation/op,
   root/lock/file IDs; max4 retained/pending resources. Không thêm tên lạ vào
   journal closed namespace. Resource object private ctor giữ actual FDs/locks,
   không nhận DTO/boolean làm capacity proof hoặc quyền NOR.
2. Factory ghi canonical marker trên chính inode, giữ logical bytes như
   protocol2; dùng FALLOC_FL_KEEP_SIZE reserve đủ4KiB sau seal và fsync. Khi có
   typed resource, prepare_activation_dispatch kiểm manifest/marker rồi không
   ghi/truncate/cấp phát lại; chỉ sync và atomic no-replace move sang
   activation-N-receipt.next. Sync destination rồi source dirs trước return
   published/Parent send. Có existing witness vẫn observe-only, không regrant.
3. Receipt overwrite từ offset0 rồi truncate xuống chiều dài **sau** full write;
   không truncate0/unlink trước bytes. Toàn payload≤4KiB/max_record_bytes; extent
   dùng đúng inode đã giữ. Marker bytes/schema2 và receipt1 giữ nguyên, không
   giả nâng reader version vì chỉ thay capacity backend.
4. Restart chỉ adopt/rewrite unpublished private source khi actual intent2
   chưa có witness/receipt, private identity/protection/name/expected marker
   prefix khớp; immutable manifest khi có phải match. Existing witness không
   tạo resource/grant mới. Fault sau move đi inspect/reconcile; file cap không
   tự là boot/install/source/reader authority hoặc bằng chứng power-cut.
5. Required COW activation nhận resource-root FD/lease, thiếu phải deny trước
   effect; reserve sau durable intent trước Gate, pre-send dùng typed inode.
   Native global lease provider còn phải compose metadata+journal/health/source/
   reset/actual installed/readers ở B2b. Legacy lab có thể dùng đường cũ; không
   gọi đó là whole-job capacity. Retained recovery backend phải capacity-aware
   trước production claim, format readability2 không tự chứng minh policy đó.

## Files, tương thích và checkpoint

tests/lab/rauc_install_journal.hpp (typed resource/ledger/pre-send/receipt),
rauc_activation_guard.hpp (required resource wiring), boot_effect_support.hpp
(Fd.release cho checked close, không đổi layout), unit rauc_install_record
tests; technical/SESSION. Tách helper header nếu cần giữ scope rõ, không đổi
wire/API sản phẩm hoặc mở COW CLI/image. File ops chỉ regular temp files; không
NOR/block device host. Source Gate/default-deny actual provider giữ nguyên.

Gom code/regression trước CP1 incremental Root reader/source target. Test cùng
inode/extents tại receipt-created cut, actual marker/receipt bytes, no-grant
cuts/source private partial/reopen, before/after rename/process death, foreign
intent/ID/lease/dir/link/unknown/limits và legacy230 regressions. UID65534 subset;
sanitizer subset khi headroom cho phép, không full matrix. Floor3,75GiB/growth
64MiB; không hạ image6GiB gate. Chưa QEMU256MiB/haiWAN-LAN/power-cut/HIL/board;
tunnel sau. Không chốt RL09/P0 từ resource component.

Bổ sung trong cùng scope: kiểm lỗi duplicate FD của resource; kiểm lại actual
inode sát trước/sau rename và lúc complete qua typed resource. Regression đổi
source hoặc receipt-stage sau file_synced phải chặn dù bytes giống hệt.
