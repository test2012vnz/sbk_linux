# RL09 B2b.2 — preallocated health records

Ngày04/12/2026, sau B2b.1 host271/UID193, trong phạm vi P0 tự động đã ủy quyền.
Không tự commit/push; QEMU256MiB/haiWAN-LAN, tunnel/board sau. Source của bước
này đã đạt CP1 host305/UID227 và install1/health-owner4 contract cases.

## Mục tiêu và cách nối

Health intent dùng operation do ConfirmationOwner sinh sau boot. Không biết
payload/operation tương lai khi activation chuẩn bị grant, nên không reserve
bằng một file ballast hoặc tạo lại inode sau reboot. Tạo bank riêng dưới owner
lease, cùng filesystem với journal, trước actual activation may-grant. Manifest
immutable bind actual install intent/receipt/job/generation và root/lock/file IDs.
Tối đa4sessions/bank, tương ứng budget hữu hạn; policy toàn job sẽ kiểm đủ
candidate/fallback slots trước admission, không coi bank1slot là whole-job đủ.

Mỗi session giữ6inodes: binding16KiB, intent/plan/receipt/outcome/last-good mỗi
4KiB. Dùng KEEP_SIZE và EOF0, fsync thật trước trả bank. Operation chưa biết
được gắn sau boot qua binding record **cũng đã reserve**, chứa canonical intent
và slot identity; phải durable trước publish intent. Binding là storage scope,
không là native boot/signature/readers/reset/source hoặc quyền Parent grant.
Không thêm tên reserve vào journal closed namespace trước grant.

Journal health và last-good dùng publication backend được truyền rõ ràng:
backend kiểm cùng actual owner, closed role/target, bytes và original inode;
write vào original private/staged file, fsync, no-replace move/rename và sync
hai dirs. Không unlink staging để cấp file mới; lỗi backend không fallback.
Health plan trước grant còn kiểm receipt/outcome/last-good capacity chưa dùng.
Record semantics/bytes/version giữ nguyên; legacy mode không có backend giữ
behavior hiện tại và không được gọi là whole-job reservation.

Reopen dùng manifest/binding và actual protected namespace, không O_CREAT hoặc
cấp replacement. Full existing payload hoàn tất cùng bytes/inode; partial chỉ
resume theo predicate caller đã validate và extent còn đủ. Full write trước
truncate cuối khi thật sự cần rút ngắn; không truncate0. Partial unpublished
binding hoặc discard intent của reserved session cần cancellation lineage;
giữ fail closed tới B2c, không xóa inode làm mất capacity.

## Files và tương thích

- tests/lab/rauc_record_publication.hpp: interface storage publication/step;
  không là opaque authority. Concrete bank/session giữ resource proof riêng.
- rauc_health_capacity.hpp: native regular-file bank/manifest/binding/session,
  bounded closed namespace, actual IDs/leases/quota/resume.
- rauc_install_journal.hpp và rauc_health_plan_journal.hpp: optional backend,
  same-owner checks, route actual writes/last-good, ngăn cleanup phá reservation.
- tests/unit/update/rauc_install_record_test.cpp: real temp files, extent/inode,
  complete health/recovery path, cuts/reopen, foreign owner/job/binding/target,
  missing/alias/mode/quota, failure preserves/no fallback. Docs/SESSION cùng đợt.

Không wire native COW foreground hoặc advertise capability trên native helper
trước khi whole-job owner đủ. Bank proof không tự giải quyết directory metadata
space, shared-filesystem floor/fencing, reset/GC, actual retained readers hay
native source hold. Các gate này thuộc global issuer; không nhận file prealloc
là guarantee mọi filesystem operation thành công hoặc power-cut/HIL pass.

## Checkpoint

Gom source/regressions rồi incremental Root reader/source +trial/install targets;
test health/journal và UID65534 subset, inspect actual flags/ELF khi liên quan.
Thêm default R health-owner build và host contract vì constructor/publication
path của actor này dùng health journal; không build lại W variants hoặc images.
Không full Debug/Release/ASan/TSan sau từng file; sanitizer gom CP2. Giữ native
floor3,75GiB/growth512MiB và image6GiB gate. Không viết block device host/NOR,
chỉ regular temp files. Kết thúc component chưa đóng RL09/P0; tiếp theo global
job issuer/foreground, cancellation và signed rollout/QEMU.

CP1 evidence tại `build/evidence/health-capacity/attempt4/` +uid1:75source inputs
unchanged,4default R targets incremental34,890s,305native20,690s,1+4contracts,
227UID17,953s/no skip. [Technical](health-capacity.md) ghi hashes/actual notes/
flags và limits. Không nhận bank proof là whole-job admission hoặc boot pass.
