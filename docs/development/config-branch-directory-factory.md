# Factory thư mục nhánh cấu hình

Theo [plan](ota-config-cow-directory-factory-plan.md). Factory đã nằm trong
application code và được fixture Manager/IPC sử dụng. CP1 đầu152/152 và9case
non-root đã đạt; rà durability bổ sung sync container lock, revision cuối đã
đạt65/65 trực tiếp và9case non-root riêng. Chưa protected startup selection hoặc actual retained-reader
floor; không bật production capability từ kết quả này.

## API và ownership

`make_config_branch_directory_factory(unique_ptr<DurableFiles>, maximum_branches)`
trả `shared_ptr<BranchFilesFactory>`. Trusted bootstrap cung cấp container đã mở,
canonical/private/mode0700/đúng owner và giữ exclusive owner.lock. Factory không
nhận absolute path từ RPC, không biết model board hoặc SDK. Public implementation
ở apps/manager, OS access qua platform contract, không thêm Linux dependency vào
domain hoặc ConfigOwner core. Adapter khác chưa hỗ trợ child root trả unsupported.

Một serial caller dùng factory; composition giữ factory/container trong vòng đời
owner đang chạy. Mỗi kết quả open sở hữu child root/lock độc lập, handoff đúng một
FileConfigStore owner. Child còn mở sẽ chặn lần mở cùng physical root qua flock,
không dựa vào bool hoặc một map in-memory. Child FD vẫn dùng được khi parent
object đóng; điều này không cho phép bỏ ownership/lifetime của composition.

Namespace container chỉ owner.lock và directory BranchId nonzero32hex lowercase.
Default maximum16, hard bound32; trusted composition có thể chọn limit nhỏ hơn.
Mỗi lần mở đều list với cap limit+1, sort/check duplicate/name/type và derive
count, không giữ count hoặc copy danh sách identity ở service khác. Unknown
file/symlink/mode/owner sai phải fail closed. Orphan directory vẫn chiếm quota;
không implicit GC, chmod hoặc xóa để nhường chỗ. Limit là số root, không thay
byte/inode reservation, StoreLimits hoặc quota toàn OTA job.

## Mở child root

`DurableFiles::open_root(single_leaf, FileRootMode)` mặc định unsupported. Linux
dùng pinned parent directory FD và root-relative syscall; không resolve absolute
root mới do caller khai báo. Từ chối slash/traversal/reserved name/unknown mode.

Create thực hiện exclusive mkdir (đã xử lý umask0177), mở directory no-follow,
kiểm private ownership rồi exclusive owner.lock. Không tái sử dụng lock xen vào
một create mới. Sync child lock, child directory, container lock và container
directory trước thành công; container lock được sync vì trusted bootstrap có
thể vừa tạo nó. Sync retry EINTR hữu hạn theo policy32 hiện hữu. Parent/root/
name/lock/inode được recheck trước và sau sync; thay container không redirect
metadata write sang root mới. Lỗi giữ unselected directory cho recovery, không
unlink hoặc nhận partial create là prepared.

Existing bắt buộc directory và owner.lock đã tồn tại, private/đúng inode/euid/
mode/nlink; chỉ acquire exclusive lock, không create/repair/chmod/sync payload.
Factory tạo mới trên root đã có trả exists, existing thiếu trả missing, đang có
owner trả locked. Opener bootstrap create-or-open và strict existing hiện hữu
giữ semantics cũ qua helper lấy lock chung. Root không tự initialize config,
không có snapshot/receipt/selected/confirmed authority chỉ vì mở FD thành công.

Factory revalidate closed layout và distinct parent/child root identity sau
open. Node IDs chỉ là facts trong operation, không là boot-stable identity.
Native operation deadline/cancel vẫn do ConfigOwner/prepare kiểm trước/sau
factory I/O; syscall đang chạy không phải asynchronous cancellable operation.

## Startup và các gate còn lại

Bootstrap phải mở đúng provisioned container; nơi đã expected existing dùng
strict existing opener, không tạo lock thay thế nếu container hỏng. Chỉ protected
boot/selection resolver sau này mới quyết định BranchId của source. FileConfigStore
còn phải validate exact version/profile/schema/namespace trước ready; empty root
không được biến thành default config của một selected branch.

Factory nhận identity từ transaction Manager registry và giữ lock trước khi
tách thư mục. Resolver và Root owner xác minh actual slot/release/job/reset
và quyền thu hồi trước khi gọi. Global retained reset vẫn có kế hoạch riêng.
R9 frozen artifacts không chứa code này; không nhận native pass là boot/HIL pass.

## Thu hồi branch theo checkpoint

Manager giữ identity của container, khóa, thư mục branch và khóa con trong
registry đã commit. Factory đổi tên branch sang `<id>.retiring` và sync
container trước khi xóa. Nó kiểm cây còn lại theo giới hạn depth, số mục,
cùng device và dưới lock gốc. Chỉ xóa khóa sau khi dọn và sync dữ liệu,
rồi sync container sau khi gỡ tên thư mục. Trạng thái `.retiring` tính
quota và chặn cấp thư mục mới. Startup vẫn có thể mở hai branch giữ lại.
Tệp symlink, lock đang dùng và inode thay làm thu hồi dừng.

## Checkpoint

CP1 đầu: incremental83,362s; Factory5 + IPC12 =17/17, Owner hồi quy103/103 và
platform32/32:152 trực tiếp. Các case mới chạy lại dưới UID/GID65534: factory5
và child-root4 đều đạt, không cộng thành161 case khác nhau. Evidence gốc ở
`build/evidence/config-branch/directory-factory-cp1/`.

Sau rà durability, inject lỗi cả4sync: revision cuối incremental7,477s,
BranchDirectories5 + BranchIpc12 + BranchOwner16 =33/33 (4,336s), platform32/32
(0,185s):65 trực tiếp; reuse87 legacy Owner không đi qua open_root từ CP1 đầu.
Chạy lại9case dưới UID65534 cũng đạt. Không cộng65+152 thành full-suite mới.
Source16 hashes/cache/ELF hashes/XML/log/handoff của revision cuối tại
`build/evidence/config-branch/directory-factory-cp1/attempt1/`. Guard không dừng,
C cuối4.313.468.928B. Không lặp full matrix,
schema/codec không đổi hoặc ARM/QEMU ở bước này. Guard native cuối3,75GiB/
growth64MiB không phải gate của cohort image; không tạo QEMU hoặc thao tác board.
