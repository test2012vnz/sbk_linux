# RL09 — factory mở physical branch bằng directory descriptor

Theo ủy quyền tự động active; sau [Manager IPC CP1](config-branch-ipc.md), factory
vẫn là fixture tự ghép absolute path. Đợt này đưa ownership/namespace/durability
của container vào application code để startup và updater dùng chung. Reader
floor/protected selection tiếp tục nối sau; không bật production writer sớm.

## Phạm vi và cách triển khai

- Platform DurableFiles thêm open_root(single_leaf, create/existing), mặc định
  unsupported. Linux mở tương đối từ pinned parent FD, không resolve lại root
  do client cung cấp. Create phải exclusive mkdir và exclusive owner.lock;
  sync lock/child/container trước thành công. Existing không create/repair/
  chmod/sync dữ liệu. Root/parent/name/inode/lock phải còn đúng sau thao tác.
  Chia sẻ helper lấy lock với opener hiện tại, giữ semantics create-or-open của
  trusted bootstrap và strict existing opener. Không unlink sau lỗi uncertain.
- Manager DirectoryBranchFilesFactory giữ container DurableFiles và owner lock,
  serial caller. Namespace chỉ owner.lock và các directory BranchId nonzero32hex;
  derive count từ list, không cache count. Default maximum16, hard bound32, do
  trusted composition chọn. Quota/create/existing/invalid IDs/unknown entry
  phải fail closed. Không path từ RPC, không Mock fallback hoặc implicit GC.
- Child root có owner lock độc lập; factory giữ container lease trong vòng đời
  composition. Caller lấy source/target qua cùng factory, rồi handoff root đúng
  một FileConfigStore owner. Factory không tự select/initialize/apply branch.
- Fixture BranchOwner chuyển sang delegate factory thật và chỉ wrap fault
  injection/counters quanh kết quả. Toàn bộ IPC prepare/recover/restart đã có
  phải chạy qua factory này, không chỉ test model lookup. Thêm platform và
  Manager regression cho namespace/quota/exclusivity/missing lock/root swap/
  sync error/private umask và directory lifetime.

Files/components: platform public durable_files.hpp và Linux cpp; Manager
factory header/cpp/CMake; unit support forwarding; platform/BranchOwner tests;
technical và SESSION. Không đổi config JSON/schema/registry/wire hoặc migrate
baseline R9. Existing adapter khác chưa hỗ trợ trả unsupported, không bị ép
implement hoặc fallback ra absolute path. Root layout phải được provision sẵn.

## Checkpoint và điều kiện hoàn thành

Gom code/test/docs rồi incremental hai target Owner và platform; chạy IPC mới,
Owner hồi quy và platform. Dùng lại codec/wire test nếu source liên quan không
đổi. Positive actual filesystem + ZeroMQ qua factory mới; negative không tạo
lock khi existing/missing, không repair path, không vượt limit và không chấp
nhận container replacement hoặc partial create/sync thành success.
Không full Debug/Release/ASan/TSan/ARM mỗi file. Native-only disk guard có growth
budget nhỏ và stop đúng process group; không dùng margin native để mở image/
QEMU. C hiện gần4GiB, headroom QEMU phải xử lý riêng, không nhận TRIM logical
bytes là Windows reclaimed. Không commit/push tự động hoặc thao tác board.

Preflight đầu chưa tạo compiler process vì C không đủ4GiB+64MiB (đo sau đó
4.326.133.760B). Riêng incremental metadata/component này dùng floor3,75GiB và
growth64MiB, guard2giây terminate đúng process group khi vi phạm; không giảm
gate6GiB của cohort image/QEMU. Không gọi guard tự đặt trước đó là yêu cầu từ
người dùng và không nhận đây là dung lượng đã dọn được.

CP1 đầu152/152 đạt, cùng9case chạy lại non-root. Rà durability bổ sung fsync
container owner.lock vì trusted bootstrap có thể vừa tạo lock này; create sync
đủ child lock/child directory/container lock/container directory. Inject failure
ở cả4sync, không chỉ child directory. Giữ API/layout/flags; chạy CP0 trực tiếp
BranchDirectories/BranchIpc/BranchOwner/platform và reuse87 legacy Owner không
đi qua open_root; không lặp full matrix hoặc schema test không đổi.

Revision cuối đã đạt65/65 trực tiếp (factory/IPC/BranchOwner33 +platform32),
reuse87 legacy Owner riêng;9case non-root chạy lại đạt. Incremental7,477s,
guard không dừng,16 source hashes khớp. [Technical](config-branch-directory-factory.md)
và evidence `build/evidence/config-branch/directory-factory-cp1/attempt1/`.
Factory thật đã được native IPC sử dụng, nhưng chưa protected startup selection,
actual retained reader/writer floor, reset mọi retained branch, GC hoặc QEMU mới.
