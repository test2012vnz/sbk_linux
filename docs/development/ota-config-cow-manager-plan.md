# RL09 — nối physical import vào Manager và registry

Theo ủy quyền tự động đang active, sau [native storage CP1](config-branch-import.md).
Native prepare/registry/worker đã đạt [CP1](config-branch-manager.md):183 test
trực tiếp +110 reuse. IPC/updater/boot/actual reader/reset toàn bộ branch/GC
chưa hoàn tất. Mục tiêu tiếp tục tới luồng
source→prepared branch→protected selection→trial/confirm/fallback, không chỉ có
codec/receipt không được sử dụng.

## Những ràng buộc đã đọc từ source

- `ConfigOwner` là một worker, mutation queue4/control8, completion16 và ngân
  sách payload512KiB. `OwnerRequest` chỉ mượn dữ liệu khi submit; accepted job
  giữ bản sao riêng. Không đưa raw pointer destination vào job async.
- `OwnerAuthority` có `AdmissionLease` in-memory, authorize local/bounded/
  non-reentrant; authorization được kiểm khi submit và thực thi. Existing
  deadline admission5s, apply30s. Không nới toàn bộ mutation thành2phút để copy.
- Worker inspect_storage đang dùng source API500ms và immutable catalog pool.
  Prepare phải gọi owner-only `prepare_branch`, không tái dùng observation
 500ms như lease, không mở source file lần hai.
- Reset request có fence/cancellation riêng; prepare kéo dài phải dừng khi
  reset được nhận hoặc owner stop/lease hết hiệu lực. Không để copy chặn reset
  hết cả2phút sau khi fence đã đặt. Apply đang chạy không được prepare cạnh tranh.
- `OwnerAction` hiện kết thúc tại inspect_storage, submit chặn action lạ.
  New prepare/query scope cần authorization rõ, không mượn quyền inspect/read.
- Source IPC inventory hiện còn cap8 generation; branch store opt-in16 chưa
  được startup hoặc IPC production nhận. Native result không phải durable
  receipt hoặc compatibility/activation authority.

## Batch triển khai

Thiết kế record cho implementation: một `sbk.config.branch-registry` v1,
JSON closed tối đa256KiB, tối đa4job. Root riêng chỉ owner.lock, registry.json
và tối đa8atomic temporary có tên owner mint. Mỗi job giữ canonical plan,
context, reset epoch và phase preparing/prepared; prepared receipt pin inventory
thực, target versions, bytes và limits. Registry source anchor/epoch do trusted
composition cấp, không suy từ store/OTA/hash. Ghi temp+file sync, replace và
root sync; lỗi sau replace là indeterminate, không trả prepared. Query/restart
phải đọc registry actual và revalidate target, không mint receipt từ plan.

Reset barrier cùng record làm mọi job epoch cũ ineligible trước purge. Epoch
chỉ tiến khi actual backend reset completed đúng operation/expected/target;
không xóa audit hoặc bỏ barrier trên lỗi. Chưa có selected/running branch API
trong prepare component, nên đây chưa là full registry/startup/reset/GC rollout.
New record writer chỉ được nối khi trusted owner lease pin actual reader floor;
không expose một caller boolean để bật writer qua IPC.

1. Chốt outer registry/prepare/reset/selection contract và reader-floor mapping
   từ release/source/Root inventories hiện hữu trước writer. Branch metadata
   nằm ngoài closed namespace FileConfigStore; registry/selection không nhận
   filesystem path từ RPC. Legacy store được composition đăng ký rõ; không
   di chuyển/xóa root cũ hoặc tự thêm file vào store đang chạy.
2. Thêm readonly decoder/canonical durable records dùng cùng storage library
   cho Manager và native verifier. Receipt chỉ được persist sau actual import/
   fsync/readback/source recheck, pin plan/job/release/source/target inventory,
   root/branch identity, limits/capacity và reset epoch. Không tạo bool proof
   hoặc manifest declaration thay actual bytes/readers. Chốt version/type và
   golden vectors theo actual reader protocol, không đoán số note extension.
   Device/inode IDs của native import chỉ có nghĩa dưới held root lease, không
   dùng Linux device number làm boot-stable identity hoặc quyền select sau reboot.
3. Nối owner action vào `apps/manager/include/sbk_edge/manager/config_owner.hpp`,
   `config_authority.hpp`, `config_owner.cpp` và owner-owned branch environment/
   factory. Environment được composition cấp root/registry, giữ destination
   store trên worker; job chỉ có bounded owned plan/context/IDs. Queue và
   completion/result/view pool có budget. New scope cần source/maintenance/
   reader-floor lease; runtime apply/reset/stop được kiểm xuyên FileOperation.
   Deadline dài chỉ cho action này, các action hiện hữu vẫn5s/30s như trước.
4. Persist preparing plan trước physical destination mutation, prepared receipt
   sau import, rồi publish immutable result. Uncertain write/sync không trả
   prepared; restart query/reconcile đọc record+actual target, không tạo operation
   thứ hai hoặc tự tiếp tục source cũ đã đổi. Crash trước complete để branch
   unselected; cleanup phải có complete reference/owner identity.
5. Nối typed Manager IPC/capabilities/source catalog và updater job stages;
   actual parser/capacity16/reset-barrier support phải được kiểm trước writer.
   Old action/format/capacity không hỗ trợ bị từ chối rõ. Baseline current Owner
   R1/R9 là nguồn kiểm old-reader thật; bridge R đọc metadata mới nhưng giữ writer
   cũ tới khi retained source/candidate đủ reader. Không âm thầm đổi unknown/
   branch_proof_required thành compatible từ receipt do caller cung cấp.
6. Nối native protected selection với actual slot/boot/release/job/BranchId và
   reset barrier; updater là owner selection, Manager là owner config/registry.
   Startup chỉ mở branch được chọn, source vẫn parent, fallback không dùng global
   mutable symlink. Cài target disabled/full readback trước publish format cần
   all-retained readers; sau prepared selection mới trial boot. Không activate
   hoặc mark_confirmed chỉ vì physical import thành công.
7. Global reset barrier phải có từ khi registry có writer: pending chặn prepare/
   selection/write, reset mọi retained/prepared branch hoặc làm nó ineligible,
   giữ factory identity/trust. GC chỉ theo complete running/retained/trial/
   prepare/reset references; lineage hash không là quyền xóa. Source store3
   tiếp tục bị chặn tới khi actual barrier và reader rollout đã nối đầy đủ.

Phạm vi source/test/build: storage registry/receipt, Manager authority/worker/
composition, IPC capability/codec/source catalog, updater/native startup reader/
selection và integration fixture tương ứng. Cập nhật technical của từng component
trong cùng batch; giữ bản nguồn R9 và các thay đổi UI/AGENTS không liên quan.
Không tự commit/push, không tunnel hoặc board/block-device host.

## Checkpoint và điều kiện chuyển bước

Gom readonly records/owner pipeline/durable recovery/regression/docs trước build
nhóm tương ứng. CP1 kiểm authorize/expired lease/queue/stop/reset fence, source
CAS thay đổi, unknown converter/path, partial/uncertain plan/receipt, restart
query và reader fail closed. Import CP1 dùng lại khi source liên quan không đổi;
không full sanitizer/ARM mỗi API hoặc fixture. Boundary concurrency/stop mới cần
TSan subset ở checkpoint tích hợp của cả luồng.

CP2 sau khi wire/startup/selection thực đã nối: host process fault trước/sau
plan/reserve/copy/sync/prepared/selection; actual baseline/R/W readback và QEMU
ARM64 RAM256MiB, hai Ethernet WAN/LAN. Kiểm config riêng mỗi branch sau trial/
confirm/cold/fallback/install tiếp, old CAS/control không replay, reset trước/
sau confirm và across fallback; ENOSPC/inode và crash recovery giữ identity.
Kết quả native/mock không thay actual boot/reader bằng chứng. RL09 chỉ có thể
chốt khi các gate migration/preservation/reader/reset/GC cần thiết đã kiểm.
