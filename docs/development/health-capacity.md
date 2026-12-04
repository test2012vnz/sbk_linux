# Health capacity bank và publication backend

Theo [B2b.2 plan](ota-health-capacity-plan.md). CP1 host ngày04/12/2026 đạt
305/305 native, UID227/227 và5host contract cases. B2b.1 host271/UID193 là
snapshot trước nhóm source này. Native whole-job
issuer/foreground và capability advertisement vẫn chưa bật; chưa QEMU/HIL.

Phần dưới mô tả snapshot B2b.2. Bước nối
[preallocation trước cài slot](health-preinstall-capacity.md) bổ sung manifest
version2 và native generation installer; xem checkpoint source mới ở tài liệu
đó, không dùng305/227 để chứng minh code sau bước nối này.

Bank::reserve nhận actual Journal đang installed/no-grant, private directory/
owner.lock protected và distinct/same filesystem. Snapshot/quota phải còn chỗ
cho số role tương lai; global owner vẫn phải giữ logical namespace claims.
Mỗi session6inodes, binding16KiB và intent/plan/receipt/outcome/last-good4KiB,
max4sessions. File EOF0 +KEEP_SIZE giữ physical extents, file/lease/dir fsync
trước immutable manifest publish. Manifest bind actual install/receipt hashes,
job/generation/release, root/lock/file IDs; pending manifest không cho tạo inode
thay thế. Source còn trước manifest chỉ adopt nếu EOF0/protection đúng/no-grant.

Sau activation durable, bind canonical health-intent5 bằng một binding record
đã reserve. Binding chứa raw intent, operation, session index và manifest hash;
phải durable trước trả Session. Session chỉ storage scope; không boot/readers/
signature/source/reset proof hoặc Parent authority. Một serial caller; Bank
outlive Session, Session outlive các Journal dùng publisher pointer. No mutex
state/callback async được thêm trong component này.

HealthJournal optional publication backend kiểm actual same owner ở constructor
và publish; Root Journal route last-good qua cùng backend. Không unlink/recreate
staging trong reserved mode. Closed role/target/op/generation/bytes, protected
original FD và name identity được kiểm trước/sau move. Write full trước truncate
cuối khi phải shrink; full ready bytes giữ nguyên, fsync rồi source→stage→main
no-replace, sync destination/source dirs và readback. Existing committed record
phải original inode dù bytes giống hệt; Begin::already_recorded không là grant.

Trước fresh health plan publication, Session kiểm receipt/outcome/last-good còn
private/EOF0/đủ extent. Mất resource/foreign owner/alias/mode/unknown names hoặc
backend error không fallback qua file create thông thường. No-effect outcome2
bind actual intent hash; semantic/conclusive readback vẫn do health journal/
native caller. Discard reserved intent hoặc partial ungranted plan cần B2c
cancellation; fail closed giữ inode. Record bytes/versions/layout legacy giữ
nguyên, legacy no-backend không có whole-job reservation guarantee.

Bank::reopen chỉ existing resources, raw canonical manifest và binding. Không
O_CREAT/fallocate/overwrite khi reopen. Original role có thể ở private source,
same-op journal stage hoặc committed main, đúng một vị trí. Last-good target
derive từ actual prepared plan; completion dữ liệu dùng health plan/readback
đã có, không tự suy effect từ file presence. Empty pending resource mất extent
bị chặn; nonempty partial còn cần extent trước overwrite. Binding thiếu/partial
chỉ resume đúng expected prefix dưới no-role-used condition, không tự rebind op.

Directory metadata allocation, shared-filesystem floor/fencing, reset/GC,
actual retained backend/readers/source maintenance và global job lineage vẫn
cần issuer compose trước COW admission. Prealloc data không chứng minh mọi
rename/fsync thành công khi full/error filesystem. Native note chưa advertise
health bank, không public COW CLI, không gọi file/process model là boot/power-
cut/HIL pass. Checkpoint sẽ ghi actual source/flags/ELF/counts sau khi chạy.

Attempt1 đã build default actors nhưng target unit dừng bởi Werror misleading-
indentation trong callback parse JSON mới; đã tách return khỏi else. Chưa test
ở attempt đó. Lượt tiếp theo chỉ incremental phần còn lại, giữ evidence fail;
source capture gồm các dependency TU được health-owner kéo vào build.

Attempt2 đã đạt303/303 native và install1/health-owner4 contracts. Review thêm
hai regression namespace sau source→stage (dùng actual rename để tái tạo ba
trạng thái plan/receipt/last-good, không gọi đó là actual power-cut) và quota/
extent bị giải phóng. Implementation không đổi sau attempt2; gom test additions
vào lượt incremental cuối rồi UID subset. Chưa kết luận snapshot mới pass.

Attempt3 staging-state regression đạt; lost-extent case dừng ở precondition
vì punch-hole trên EOF0 vẫn để8blocks của preallocation. Fault injection đổi
sang grow1byte rồi truncate0 trên cùng inode; vẫn assert blocks0 và deny plan,
không giảm điều kiện kiểm hoặc sửa implementation để nhận pass.

## CP1 host và provenance

Evidence `build/evidence/health-capacity/attempt4/`, `uid1/`.75source inputs
giữ nguyên SHA trong checkpoint, gồm dependency TUs health-owner sử dụng.
Incremental4default R targets34,890s; **305/305 native**20,690s. Install contract
**1/1**0,272s, health-owner contract **4/4**0,524s; đây gồm host reject/read-only
query/strip/actual note, không positive native NOR effect. UID/GID65534/groups
rỗng **227/227**17,953s/no skip/cùng ELF.227 là subset của305, không532ca.
34case mới gồm25factory/binding/plan/receipt/proof cuts, actual receipt process
death, physical extents/inodes, no-effect, late staging namespace/quota/lost
extent và foreign/missing/alias/bytes-same identity checks.

Artifact SHA256:

- source-tests: dd7e7266e18722cd6f68c541987759a9a38c6cb5ba2699affd7a1bb83f5c4e8f
- trial: 316cc82efb32d389283f95f0274c6771f9cd85199b97da577365540da7aa10c9
- install: 5e8cc6614f31525914916f918da75e6baa7421fd00b007d66d9ff9e4e9da6c50
- health-owner: 23006a74d7d5d170e1cc79b9d2a6da7b93e2d2950cd3c65495910750f97e0b43

Cache960317573c2fcd85e19f9ade86144cdf8cd4c648a4679c7451dfba20052b885a.
Actual PT_NOTE và8compile entries được giữ trong elf-notes.json/compile-commands.json:
dispatch capability note chỉ ở unit fixture, không ở trial/install/health-owner;
không health-bank capability/native admission mới. W variants không rebuild.

Disk guard floor3,75GiB/growth512MiB không dừng; C13.445.595.136→13.445.361.664B.
Chưa Release/ASan/TSan/ARM/QEMU/NOR/power-cut/board/HIL/newCI/Git cho source này;
gom sanitizer vào CP2. Attempts1/2/3 giữ lịch sử warning/pass303/invalid fault
injection tương ứng, không dùng thay snapshot4. B2b.2 khép component storage;
global job preprovisioning trước first install/activation effects, namespace/
shared-volume floor, reset/source/readers, cancellation và foreground vẫn mở.
