# RL09 B1 — reservation job của Root metadata publisher

Ngày04/12/2026; scope tự động P0 đã ủy quyền. Tiếp bước A tại
[Root job plan](ota-root-job-reservation-plan.md). Không tự commit/push.

## Mục tiêu và thiết kế nhóm

Nối inode reserve thật vào publisher, không thêm DTO rồi coi đã có whole-job
authority. Giữ constructor2roots/legacy behavior; thêm constructor context→
selection→job-root (ba root private/locked khác nhau). Chế độ job không tự đi
legacy allocation khi thiếu reservation. Native global install authority/NOR/
source/readers/reset còn bước B2; không mở COW foreground hoặc image rollout.

1. Bổ sung platform verify_reserved_record: kiểm actual root/owner-lock/parent/
   file IDs và exact payload tại staging hoặc tên main sau rename, bounded và
   read-only. Cần cho consumed inode qua restart; hash bytes đúng không chứng
   minh đã dùng đúng capacity inode. Không sửa confirmation legacy thành grant.
2. Root publisher reserve_job(reservation_id,request) lấy capacity16KiB cho
   context/selection ở install-ID.tmp/selection-ID.tmp, reserve cả hai trước
   bytes. ID32hex riêng attempt, khác stable installation/job ID; caller Root
   sau này bind ID này vào actual durable activation operation. Không tái dùng
   tên còn reference. Root inventory là resource proof, chưa install authority.
3. Ledger immutable ở job root: reservation-ID.next/manifest.json, file/dirs
   fsync rồi directory publish no-replace sang reservation-ID. Closed format1
   bound request/expected before hashes/after documents/actual inode inventories.
   Tối đa4 retained/pending jobs; không GC/xóa tự động hoặc overwrite manifest.
4. Publisher job mode chỉ dùng active verified reservation phù hợp request.
   Zero-filled exact original inode: write_record; sealed expected bytes hoặc
   already-main: verify original inode rồi sync/confirm. Context trước selection,
   CAS/readback/admission như cũ, không cấp thêm inode khi resume. Opaque handle
   lifetime bounded, invalidates khi publisher dừng hoặc thao tác lỗi; không
   serialize authority. Root metadata complete vẫn không là activation grant.
5. Restart sau manifest complete, seal, rename hoặc nửa publication: derive
   consumption từ actual bytes/inode, không tin ACK/counter riêng. Partial/
   foreign payload hoặc reservation chưa có full manifest giữ recovery_required,
   không overwrite; cancellation/adoption của pending pre-manifest phải được
   giải quyết bằng Root job controller B2 trước production. Không nhận B1 là
   full reboot/cancellation lineage. Default-deny Gate/provider giữ nguyên.

## Files và tương thích

platform durable_files API/Linux adapter/tests (read verifier); update-agent
config_branch_publication.hpp/.cpp và CMake dependency nlohmann hiện đã pin;
publication tests, test wrappers cho actual native record reservations/faults;
technical docs/SESSION. Không thêm executable lớn hoặc protocol wire, service,
SDK/BSP/board dependency. Job ledger ở root riêng, không nhét vào namespace của
FileConfigStore cũ. Format chưa được bật trên image; actual retained reader
declaration/rollout phải chặn trước ghi ledger production hoặc COW activation.

## Checkpoint

Gom triển khai hoàn chỉnh trước build. CP1 incremental durable-files-tests và
config-branch-publication-tests; legacy regressions, inode identity before/after
seal/rename, actual ledger/restart/context-only recovery, quota/conflict/admission,
missing/foreign/partial/tamper và no fresh allocation after restart. UID65534 và
ASan/UBSan subset cho parser/ownership trong cùng batch; không full matrix/TSan.
Native floor3,75GiB/growth64MiB; nếu thiếu headroom dừng đúng guard, không hạ gate
hoặc đánh đồng old ELF/source với new test. QEMU256MiB/haiWAN-LAN còn image6GiB
gate, actual R→W install/cold/fallback/NOR/power-cut/HIL chưa chạy. B2 tiếp tục
global native owner/journal reservation/source/readers/reset/lease/foreground.
