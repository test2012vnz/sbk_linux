# Dọn artifact build/test ngày02/12/2026

## Kế hoạch dọn bổ sung sau C3C2A

Theo yêu cầu dọn build của người dùng, chỉ retire `/var/tmp/sbk-edge-native-no-effect-r1`
và signer LAB `-keys` đã được C3C2A thay thế, cùng guard prototype
`/var/tmp/sbk-edge-guarded-env-u3d4b-r1` đã được C3A r3 thay thế. Trong output
`/var/tmp/sbk-edge-root-slot-reader-r3`, xóa năm staging folders: `bundle-content`,
`payload-stage`, `stages`, `mtd-modules`, `install-modules`. Giữ final images,
NOR/journal, bundle payload, log/metadata và signer của checkpoint C3C2A.

Giữ bốn incremental builds, SDK/toolchain/cache/protoc, RAUC/U-Boot/kernel,
guard C3A r3, package C3B2 đang được C3C2A dùng lại, primitive C3A và genuine
legacy helper trong evidence. Không dọn worktrees hoặc dữ liệu ngoài output dự án.
Trước xóa kiểm resolved exact paths, owner, symlink, nested mount, process và
build-graph references; pin workspace và artifact giữ lại, archive bounded public
logs/metadata, không export private key. Sau xóa đối chiếu pins và protoc.
Không rebuild/CTest, đổi source/config hoặc compact/shutdown WSL. Evidence riêng
ở `build/evidence/build-cleanup-2026-12-02/after-c3c2a/`. Muốn tái tạo staging hoặc
chạy lại checkpoint cũ đã retire cần đóng gói lại; không gán kết quả test mới.

### Kết quả dọn bổ sung sau C3C2A

Đã xóa đúng tám thư mục, giải phóng thêm **2.871.951.360 bytes = 2,675 GiB**
trong filesystem WSL, khớp allocated bytes đã kiểm kê. Đối chiếu **1.019 workspace
files** và **893 artifact/build-graph pins** trước/sau không đổi; 15 protected roots
còn đủ, host protoc vẫn đúng SHA đã pin và chạy `libprotoc 36.2`. Archive 61 public
metadata/log files và checksum chín disk images; không export private key.
Ledger/verification đều complete, tiến trình dọn kết thúc exit 0.

Giữ toàn bộ evidence, bốn build trees, dependency/toolchain, legacy helper,
current C3C2A images/keys và package C3B2 dùng lại. Không build/CTest, sửa source
ứng dụng, commit/push/CI hoặc thao tác board. WSL Used sau dọn 26.587.664.384 bytes;
ổ C đo khoảng 8,537 GiB trống và D 67,549 GiB trống. Block trống trong WSL có thể
dùng lại; không đồng nghĩa ổ C tăng tương ứng vì VHD chưa compact. Không trim,
compact hoặc shutdown WSL trong lượt này. Source C3C2B còn làm dở, chưa chạy test;
maintenance không thay trạng thái nghiệm thu của phần đang triển khai.

Người dùng yêu cầu dọn các build không cần thiết. Phạm vi chỉ output do repository
tạo trong `/var/tmp/sbk-edge-*` và `build/` của workspace; không sửa source/config/
dependency/toolchain, không xóa worktree/user UI hoặc dữ liệu cá nhân/distro.

## Kế hoạch trước khi dọn

1. Kiểm kê allocated size và process đang dùng; pin manifest source639, metadata
   artifact/host protoc. Sau phục hồi WSL, chạy lại read-only resume audit U3D5A
   trước khi dọn: đã đạt source/artifact/readonly disks/B image/receipt consistency.
2. Giữ bốn build đang dùng: native Debug, native ASan, Clang19 TSan và ARM64
   Release trong /var/tmp; giữ RAUC target r2/host r2, U-Boot noop/source inputs,
   guarded env v3, SDK/sysroot/deb cache/signer fixture cần dùng. Giữ QEMU U3D5A r3,
   U3D4B r4 và U3D4A r5; giữ toàn bộ build/evidence và Git worktrees.
3. Xóa các lần QEMU U3D1–U3D4 lỗi/trùng/cũ ngoài ba bản giữ trên, U3D5A r2/keys r2,
   guarded-env prototype A r1–r4, RAUC target r1 lỗi, U-Boot word/env16k/stock cũ,
   GCC TSan cũ và host RAUC r1. Danh sách exact paths được ghi vào cleanup manifest
   trước mutation; không dùng wildcard rm. Archive bounded logs/JSON/provenance/
   firmware ELF public và env sector lịch sử sang evidence trước xóa; không export
   signing private key. Root giải quyết về đúng /var/tmp và không qua symlink/mount.
4. Trên D, xóa các build linux-release/asan/tsan và g034-release/asan/tsan cũ sau
   archive metadata. linux-debug cũ chỉ giữ exact host protoc tại
   `_deps/protobuf-build/protoc-36.2.0`: ARM64 build.ninja/CMakeCache vẫn tham chiếu
   binary này. ldd cho thấy tool chỉ dùng system libraries; hash trước/sau phải
   giữ `ad326ddc42b392551c47caf75f34dd7fa06079274b4c453fcb8ebf5282d44a81`.
   Không thay CMakeCache hoặc đường toolchain để che mất file.
5. Trước recursive delete, kiểm resolved absolute path thuộc đúng root/allowlist,
   không phải directory reparse/symlink root; file symlink được unlink bằng
   DeleteFile, không follow target; giữ protected targets và không có process mở
   target. Windows dùng PowerShell end-to-end với LiteralPath; Linux dùng Python
   end-to-end. Ghi ledger/result và đo dung lượng lại. `fstrim /` chỉ reclaim block
   trống trong WSL, không format/flash/mount host block hoặc tự shutdown/move distro.

## Kiểm tra sau dọn

Đối chiếu source639 không đổi; giữ SHA artifact/toolchain closure và protoc chạy
`--version`, native/ARM build graph vẫn đọc được. Không full rebuild/CTest do chỉ
xóa output cũ. Full standalone tree trên D đã xóa cần configure/build lại nếu chọn
dùng nó; bốn active trees vẫn giữ incremental cache. Dọn không thay software ABI,
config/schema hoặc migrate persistent data.

Evidence: `build/evidence/build-cleanup-2026-12-02/`. Dung lượng reclaim trong
filesystem WSL khác mức C trả lại ngay: VHD có thể chưa co. Không suy fstrim báo
trimmed bytes là Windows đã tăng tương ứng.

## Kết quả thực tế

Đã xóa30 root cũ trong /var/tmp, giải phóng13.730.643.968 bytes =12,788GiB bên
trong filesystem WSL;58 root còn lại được giữ. Metadata/logs/public binaries và
first env sector đã archive; obsolete private keys r2 bị xóa, không export.
Linux root Used giảm khoảng42,89GB xuống29,18GB. Không xóa shared dependency
cache g034 hoặc các reader/legacy compatibility fixtures nhỏ còn dùng.

Trên D đã xóa6 standalone build trees cũ, dọn76 entries của linux-debug và chỉ
giữ host protoc. D_free từ59.795.079.168 tăng lên72.019.206.144 bytes; tăng ròng
12.224.126.976 bytes =11,385GiB so với inventory. Tổng hai vùng dọn khoảng24,17GiB.
PowerShell preflight chặn file-enumeration case sau một phần dọn; tiếp tục bằng
ledger, không xóa lại hoặc bỏ boundary check. File symlink chỉ unlink, không follow.

Source639/staged ELF/module hashes và U3D5A receipt/disk audit sau dọn vẫn đạt.
Host protoc SHA giữ nguyên, chạy `libprotoc 36.2`; `ninja -n` native/ARM target
rauc-install-lab đều `no work to do`. Bốn active build CMakeCache còn đủ, không
full rebuild/CTest. Toàn bộ maintenance jobs terminal0 sau resume, không source
ABI/schema/config, commit/push/CI/board/tunnel mới.

`fstrim -v /` đạt, báo979,1GiB logical ranges; đó là virtual free range của VHD1TiB,
không là979GiB dung lượng mới thu được. C đo cuối khoảng8,2GiB trống, không tăng
tương ứng12,8GiB đã xóa trong WSL. Chưa offline compact/shutdown/move distro; free
space bên trong VHD có thể tái dùng cho build mới mà không cần giữ các bản cũ.

## Retention cho các checkpoint tiếp theo

Giữ active build/toolchain/cache và latest passing QEMU run; trong lúc điều tra
có thể giữ một failing run cần đối chiếu. Khi đã có kết quả cuối, archive bounded
public evidence/hash/provenance rồi dọn các bản trùng/cũ. Không dùng mỗi vòng sửa
để tạo thêm full sysroot/build clone lâu dài. Trước dọn vẫn kiểm runtime references
và process đang dùng; không dọn toàn bộ /var/tmp hoặc build/evidence. Không tạo
cron/automation hoặc chạy full matrix chỉ vì maintenance này.

## Dọn bổ sung sau checkpoint U3D5C1

R1 C1 đã được thay bằng R2 đạt và audit độc lập. Ba output R1 (image confirm,
private keys, service package) đã được dọn sau lưu diagnostics, thu hồi thêm
2.024.599.552 bytes trong WSL. Ledger tại
`build/evidence/ota-u3d5c1-kernel-gateway/r1/cleanup-resolved-r1.json`.
Hai image R2 và package R2 vẫn giữ nguyên.

Kế hoạch dọn tiếp: chỉ xóa ba bản sao preflight C4D5 đã hết dùng tại
`/var/tmp/sbk-c4d5-tools-preflight-r3`, `-r3a`, `-r3b`. Chúng chứa bản sao
debug ELF và signing fixture riêng của lần thử, không phải active build hay
toolchain. Kiểm cache/graph của bốn active builds không tham chiếu ba root này;
kiểm process, resolved path, owner, symlink và nested mount trước xóa. Lưu public
metadata/checksum, không export private key. Giữ source647, protoc, active build
graphs/binaries, current QEMU/package R2 và evidence; đối chiếu hash trước/sau.
Không dọn dependency cache g034 trong lượt này vì phần source dependency vẫn
có thể cần khi configure lại; không full build/test hoặc compact/shutdown WSL.

Evidence bổ sung ở `build/evidence/build-cleanup-2026-12-02/supplement/`;
ledger/result đã complete: xóa đúng ba root, thu hồi1.528.143.872 bytes
(1,423GiB) trong WSL. Đối chiếu647 source inputs và21 active artifact/build graph
pins trước/sau không đổi; protoc vẫn libprotoc36.2, latest R2 images/package và
11 protected roots còn nguyên. Không rebuild/test lại, không source edit, không
private key export hay offline VHD compact.

Tính cả đợt đầu và dọn R1: WSL thu hồi tổng17.283.387.392 bytes (16,096GiB);
D tăng ròng12.224.126.976 bytes (11,385GiB) ở đợt đầu. Tổng các vùng dọn khoảng
27,48GiB; đây là dung lượng đã dọn trong filesystem, không phải cam kết ổ C tăng
tương ứng vì WSL còn giữ VHD và có build/image mới phát sinh giữa các checkpoint.

Đo cuối sau dọn bổ sung: C trống6,616GiB, D trống67,070GiB; WSL Used khoảng
32,60GiB và còn923,04GiB logical free trên VHD1TiB. Không có build/QEMU đang chạy.
Kiểm Markdown/link/diff và một SESSION template đạt; lưu tại supplement/
`docs-and-disk-check.json` và `final-environment.json`. Không diễn giải logical
free WSL thành dung lượng physical C; chưa thực hiện offline compact.

## Retire intermediate C2A outputs

Trong khi triển khai C2A, các lần r4 (data volume16MiB thiếu headroom) và r5
(IPC startup, đã có diagnostic đầy đủ hơn ở r6) đã terminal. Theo retention ở trên,
lưu bounded public metadata/logs/NOR first sector rồi dọn đúng confirm r4/r5 cùng
private LAB signer roots và package r2/r3/r4/r5. Giữ r6 để điều tra, r7 đang chạy,
latest passing C1 và active caches. Kiểm650 source inputs/process references và
resolved exact /var/tmp roots trước mutation; không export private keys. Ledger
riêng tại `build/evidence/ota-u3d5c2a-gateway-startup/retention-r7/`.

Đã complete: dọn8 exact roots,5.034.401.792 allocated bytes (khoảng4,69GiB),
650 source inputs không đổi; r6/r7/latest passing C1 còn nguyên, r7 không bị
restart. Không export private keys. Đây là dọn bổ sung cho artifacts phát sinh
sau số tổng27,48GiB ở checkpoint maintenance trước.

R8 C2A đã đạt confirm/fallback/cold và independent audit. Kế hoạch retire tiếp
chỉ confirm r7, keys r7 và package r7 đã bị thay thế bởi r8; archive như trước,
giữ latest passing r8, failing wall-clock r6, C1 và active caches. Ledger riêng
`retention-r8/`, nguồn đối chiếu đổi sang650-input manifest r8; không test lại.

Retire r7 đã complete:3 roots/2.509.725.696 allocated bytes; nguồn650 và các root
giữ nguyên. Tổng hai đợt C2A dọn7.544.127.488 allocated bytes. R8 đã terminal và
audit đạt, không còn build/QEMU đang chạy ở checkpoint này.

## Dọn tiếp theo yêu cầu người dùng: giữ checkpoint hiện hành

Mục tiêu là bỏ disk image/package và bản build thử đã được thay thế, không làm
mất incremental cache đang dùng. Chỉ dọn output; không đổi source, ABI, config
hoặc persistent data của sản phẩm. Không cần build/CTest lại cho việc này.

WSL: archive public metadata/logs, hash file và NOR sector trước khi xóa đúng
các root dưới `/var/tmp/`: C1 `ota-kernel-gateway-u3d5c1-{confirm,fallback}-r2`
cùng hai thư mục keys và `ota-gateway-package-u3d5c1-r2`; B
`ota-installed-trial-u3d5b-{confirm,fallback}-r1` cùng keys; A
`ota-signed-install-u3d5a-r3` cùng keys; `ota-uboot-u3d4b-r4`,
`ota-uboot-u3d4a-r5` và `ota-installed-trial-legacy-u3d5b-r1`.
Các tên trên đều có prefix `sbk-edge-`. Đây là artifact lịch sử; source/fixture
và evidence vẫn giữ, nhưng muốn chạy lại đúng các image cũ phải tạo lại chúng.

Giữ C2A r8 confirm/fallback/package và keys, r6 đang điều tra, bốn active builds,
SDK/sysroot/dependency cache, RAUC/U-Boot/guard binaries, host protoc, worktree
và toàn bộ evidence. Kiểm graph/reference, source650, hash các artifact đang
dùng, process cwd/exe/fd/maps/command và symlink/mount trước khi xóa exact paths.

Trên D: dọn build spike `build/ipc-zap-spike`, các native staging cũ từ G0.2/P1/P2,
header check cũ, và riêng cloud image x86 `build/vp01-qemu/ubuntu-24.04-server-cloudimg-amd64.img`.
Giữ host debs của VP01 vì launcher ARM/OTA còn dùng, giữ checksum/cache dependency
và protoc. Xóa bằng PowerShell LiteralPath sau kiểm absolute path/reparse;
không đưa danh sách đường dẫn sang shell khác để xóa. Lưu metadata trước dọn.

Evidence riêng: `build/evidence/build-cleanup-2026-12-02/current-checkpoint/`.
Đo dung lượng từng filesystem trước/sau; WSL block được tái dùng không đồng nghĩa
ổ C đã co VHD. Không shutdown/compact WSL, không tác động block device host.

### Kết quả lượt dọn hiện hành

Đã xóa đúng14 root lịch sử trong WSL, thu hồi9.427.705.856 allocated bytes
(8,780GiB); filesystem free tăng đúng lượng đó. Metadata/logs public, hash file
và NOR sector lịch sử đã lưu ở current-checkpoint trước khi xóa; private signing
keys cũ bị dọn cùng fixture, không export.650 source inputs và31 active graph/
artifact pins không đổi, protoc vẫn `libprotoc 36.2`; C2A r8 và r6 còn nguyên.

Trên D đã dọn11 mục trong allowlist: build spike, header/staging cũ và riêng
cloud image x86. Tổng logical bytes của chúng816.721.964B; D_free đo tăng
821.190.656B (0,765GiB) sau dọn. Host debs/QEMU ARM/dependency cache/protoc và
worktrees vẫn giữ. Tổng thu hồi đo trong WSL và D khoảng9,545GiB ở lượt này;
không cộng lẫn vào dung lượng tăng physical ổ C. Chạy lại VP01 x86 smoke cần
tải cloud image lại; spike/staging lịch sử cần build/install lại nếu dùng.

`current-checkpoint/manifest.json`, `ledger.json`, `workspace-manifest.json` và
`workspace-ledger.json` chứa đường dẫn, kết quả và checksum. Không đổi application
source/config/dependency, không build/CTest/QEMU, commit/push hoặc VHD compact.

## Dọn bổ sung cache cũ và staging đã đóng gói

Theo yêu cầu dọn build của người dùng, chỉ xóa output có thể tạo lại. Bốn build
hiện hành có FETCHCONTENT_BASE_DIR riêng; kiểm graph, dependency và đường dẫn
thực trước khi bỏ cache G0.3.4, ram256-release-deps và hai scratch libsodium CP0
cũ. Nếu còn dependency/process sử dụng thì giữ lại thay vì xóa.

Trong các output QEMU C2A r6/r8 đã kết thúc, chỉ bỏ năm thư mục trung gian:
bundle-content, payload-stage, stages, mtd-modules, install-modules. Giữ nguyên
disk A/B, candidate/payload/boot/journal/NOR, kernel Image, host tools, signed
bundle, keys, metadata và log. Giữ nguyên toàn bộ output native-health-confirm-r1
đang điều tra lỗi và package của nó. Muốn đóng gói lại một checkpoint cũ cần tạo
lại staging; disk đã tạo vẫn giữ để kiểm tra.

Trước xóa: ghi allowlist exact paths và file manifest/checksum, kiểm symlink và
mount, kiểm process cwd/exe/fd/maps, đối chiếu graph của cả bốn build. Sau xóa:
đối chiếu source, graph, binary/tool quan trọng và toàn bộ file giữ trong các
output QEMU bị dọn staging. Không build/test lại vì không đổi source hoặc input
của active build. Evidence: build/evidence/build-cleanup-2026-12-02/staging-cache/.
Dung lượng báo theo allocated bytes trong WSL; không coi đó là ổ C đã co VHD.

### Kết quả dọn bổ sung

Đã xóa đúng 19 thư mục trong allowlist: 4 cache/scratch cũ và 15 thư mục staging
của 3 output QEMU. Thu hồi 4.809.949.184 bytes (4,480 GiB); free trong filesystem
WSL tăng đúng lượng đó. Không shutdown/compact VHD hoặc xóa thêm trên ổ D.

Đối chiếu trước/sau: 978 input của workspace không đổi (ngoại trừ hai tài liệu
cleanup/session được chủ động cập nhật); 6.563 entry được giữ nguyên về nội dung,
metadata file và quyền. Chỉ bỏ qua thay đổi size/allocated của directory cha khi
xóa con. Graph/CMake config và Ninja dependency records của cả bốn build không
có tham chiếu tới các đường dẫn đã xóa. Kiểm process, mount và symlink không thấy
target còn được dùng. Host protoc vẫn là libprotoc 36.2.

Disk A/B/NOR, log, signed bundle và toolchain hiện hành vẫn giữ. Toàn bộ output
native-health-confirm-r1 đang lỗi cũng giữ nguyên checksum để tiếp tục điều tra;
không công bố thêm một lượt QEMU đạt. Source/binary hiện hành không đổi, không
build/CTest/sanitizer, không commit/push. Manifest và ledger chi tiết nằm tại
`staging-cache/manifest.json`, `staging-cache/ledger.json` trong evidence nêu trên.

## Retire các thử lỗi đã được C2B2B/C2B3 thay thế

Sau actual health r4 và recovery r2 cùng raw audit đạt, dọn đúng13 roots dưới
/var/tmp: native-health-confirm-r1/r2/r3, mỗi root cùng -keys và package tương
ứng; native-recovery-r1 cùng -keys, package và private recovery-audit copy. Tất cả
có prefix sbk-edge-. Không còn process build/QEMU của các job này.

Giữ actual-health r4, recovery r2 và keys/packages, baseline C2A r8 và wall-clock
r6 còn được tham chiếu, bốn incremental build trees, SDK/protoc/RAUC/U-Boot/guard
và toàn bộ workspace/evidence. Archive bounded public JSON/log và checksum trước
xóa; private key/disk image không export sang evidence. NOR chỉ lưu SHA và các
boot/health marker public đã chọn. Kiểm resolved paths, symlink/mount/process,
source và active graph/pins trước/sau, không sửa source hoặc rebuild.

Evidence riêng: build/evidence/build-cleanup-2026-12-02/verified-ota-retire/.
Dung lượng đo trong WSL, không coi là physical C đã co VHD; không shutdown/compact
distro. Nếu cần block trống của filesystem WSL, chỉ trim phần đã free sau dọn,
không format/ghi raw block device host hoặc thay artifact còn dùng.

Kết quả:13 roots/16.912 file-directory entries đã retire, thu hồi10.307.371.008
allocated bytes (9,599 GiB) trong WSL; free ext4 tăng đúng lượng đó. 986 workspace
inputs và547 active artifact pins giữ nguyên, bốn graph/dependency checks đạt
trước/sau. 22 public JSON/log files cùng NOR SHA/selected markers được archive;
private keys và disk images không export. Latest actual-health r4/recovery r2,
baseline r8/r6 và incremental builds/SDK/cache vẫn giữ.

Online trim chỉ phần free của WSL ext4 đã return0. Con số972,2GiB do fstrim báo là
range free/discard của filesystem virtual, không là dung lượng physical C thu hồi.
C free đo sau khoảng3,91GB, chưa tăng tương ứng; không shutdown/compact distro.
Manifest/ledger/public-archive/trim JSON nằm trong verified-ota-retire. Không thay
source/config/dependency, không build/test/CI/commit/push ở checkpoint maintenance.

## Dọn sau C3B2 theo yêu cầu người dùng

Checkpoint C3B2 đã đạt và audit xong. Lượt này chỉ dọn artifact: retire image,
package và signer LAB của C2A confirm r6/r8, fallback r8; native-health confirm/
fallback r4; native-recovery r2; cùng hai guarded-env C3A r1/r2 đã được r3 thay thế.
Đường dẫn cụ thể được ghi vào manifest trước xóa. Giữ helper legacy trong evidence
để kiểm tương thích; không phụ thuộc vào image cũ để giữ executable đó.

Giữ bốn incremental build Debug/ASan/TSan/ARM64, dependency cache, toolchain,
host protoc, RAUC/U-Boot/kernel, guarded-env C3A r3, toàn bộ evidence, image và
package C3B2 mới nhất cùng image primitive C3A. Trong hai output C3 hiện hành chỉ
bỏ các thư mục staging đã dùng để tạo image: bundle-content/payload-stage/stages/
mtd-modules/install-modules khi có. Muốn đóng gói lại cần tạo lại staging; image,
signed bundle, keys, journal/NOR, log và metadata được giữ.

Trước dọn, kiểm resolved exact paths thuộc /var/tmp, owner, symlink, mount và
process cwd/exe/fd/maps/cmdline; kiểm dependency/build graph không tham chiếu vào
target. Archive bounded public metadata/log, checksum image và binary guard;
không export private key. Pin workspace hiện tại, graph và artifact giữ lại,
đối chiếu sau dọn. Evidence riêng: build/evidence/build-cleanup-2026-12-02/after-c3b2/.
Không sửa source/config, không build/CTest hoặc compact/shutdown WSL. Dung lượng
được báo riêng theo filesystem WSL và ổ Windows, không suy VHD đã tự co lại.

### Kết quả sau C3B2

Đã dọn đúng25 thư mục:18 root cũ và7 staging folders trong hai output hiện hành.
Free trong WSL tăng13.847.019.520 bytes =12,896 GiB, đúng allocated bytes đã kiểm
kê. Giữ nguyên1.001 workspace inputs và143.868 entry của artifact/toolchain giữ
lại; bốn build graph/dependency checks trước/sau không tham chiếu target bị xóa.
Host protoc vẫn đúng SHA đã pin và chạy libprotoc36.2. Legacy helper r4 trong
evidence giữ nguyên; C3B2 image/package/keys và C3A image/NOR/log vẫn còn.

Archive361 public JSON/log/guard binaries, không export private key. manifest.json,
ledger.json, public-archive.json và verification.json ở after-c3b2 lưu đường dẫn,
checksum và kết quả; verification state complete, không còn build/QEMU đang chạy.
Không rebuild/CTest hoặc sửa source/config/dependency; source C3C đang làm dở và
các thay đổi ngoài phạm vi được bảo toàn. Không commit/push/CI mới.

Filesystem WSL Used sau dọn khoảng26,92GB; block trống có thể dùng cho lần build
tiếp theo. Ổ C đo khoảng3,36GB trống, chưa tăng theo12,90GiB đã dọn vì VHD chưa
co lại. Không trim/compact/shutdown WSL trong lượt này. Ổ D vẫn giữ toàn bộ
evidence/cache; chỉ phát sinh metadata kiểm kê, không xóa thêm artifact trên D.

### Dọn các lượt thử candidate gate đã dừng

Đã thu hồi thêm khoảng 15,6 GiB trong filesystem WSL từ image và bộ khóa LAB
của R2, R4, R5, R6 và R8. Ledger giữ 16 log và tệp metadata đã lưu với SHA-256
tại `build/evidence/ota-c3c-candidate-readers/retired-failed-images.json`.
R3 giữ để tái lập phép đo tạo payload, R7 giữ bằng chứng full QEMU và R9 tiếp tục
chạy. Windows C đo khoảng 27 MiB trống ngay sau dọn. Dung lượng thu hồi hiện có
thể tái sử dụng bên trong WSL, vì VHDX chưa được thu nhỏ.

### Kiểm kê WSL trên ổ C trong lúc R9 chạy

Đo trên Windows tại 21:38 ngày 02/12/2026. Tổng ba VHDX là **56,76 GiB**.

| Distro | Trạng thái | VHDX trên C |
| --- | --- | ---: |
| `Ubuntu-24.04` | Đang chạy QEMU R9 | 51,82 GiB |
| `sbk-edge-linux-ubuntu` | Đã dừng | 3,57 GiB |
| `SbkCp0Ubuntu2404` | Đã dừng | 1,38 GiB |

Trong Ubuntu chính, `df` ghi 36,11 GiB đang dùng. `du` ghi riêng `/var/tmp`
33,13 GiB. Bốn build dùng lại chiếm khoảng 18,37 GiB, gồm ASan 8,00 GiB,
Debug 6,40 GiB, TSan 2,90 GiB và ARM64 1,07 GiB. Các lượt R3/R7/R9 giữ
khoảng 9,76 GiB. `/var/log` và `/var/cache` cộng khoảng 1,02 GiB.

Ổ C còn 1,23 GiB và D còn 67,40 GiB tại lúc đo. Chênh lệch 15,70 GiB giữa
VHDX Ubuntu chính và filesystem đang dùng cho thấy đĩa còn giữ nhiều block
đã cấp. Dung lượng trả về C phải đo lại sau compact. Máy có `Optimize-VHD`
và WSL 2.7.10 hỗ trợ `wsl --manage … --move`. Phương án ít ảnh hưởng phần
build là compact VHDX chính khi Ubuntu đã dừng. Nếu chuyển VHDX ngay với
kích thước hiện tại, D còn khoảng 15,58 GiB trước khi tính phần phát sinh.
Xem [cách WSL quản lý đĩa ảo](https://learn.microsoft.com/en-us/windows/wsl/disk-space)
và [điều kiện chạy Optimize-VHD](https://learn.microsoft.com/en-us/powershell/module/hyper-v/optimize-vhd?view=windowsserver2025-ps).

### Chuẩn bị thu hồi dung lượng trên Windows sau R9

Sau audit R9, dọn thêm **4,31 GiB** từ image R3, payload thử R4 và sáu gói
cũ. Ledger `build/evidence/ota-c3c-candidate-readers/retired-superseded-payloads.json`
lưu danh sách và SHA-256 metadata đã giữ. Tổng hai đợt dọn trong lượt này là
19,87 GiB bên trong WSL. Giữ R7, R9 và bốn build dùng lại.

Đã chạy `fstrim -v /` trên Ubuntu chính sau khi QEMU dừng. TRIM đánh dấu các
dải block trống. Lần đo sau đó tệp VHDX vẫn 51,82 GiB, C trống khoảng 4,99 GiB.
Windows yêu cầu quyền Hyper-V khi gọi `Get-VHD`. Script
`build/evidence/ota-c3c-candidate-readers/compact-ubuntu-vhd.ps1` cần PowerShell
quản trị dưới tài khoản sở hữu distro. Nó kiểm đúng VHDX Ubuntu đã detach và
in dung lượng trước/sau khi compact. Kết quả thực tế cần lấy từ lượt chạy đó.

Người dùng đã chạy compact bằng PowerShell quản trị. Đo lúc 21:55, VHDX Ubuntu
giảm từ **51,82 GiB xuống 33,82 GiB**, thu hồi **18,00 GiB** trên Windows.
Ổ C còn **27,51 GiB** ở lần đo ngay sau compact. Ubuntu khởi động lại và mount
ext4 đọc/ghi. Bốn `CMakeCache.txt` đều đọc được. SHA-256 của journal và NOR
R9 khớp audit trước compact. Số liệu gốc nằm trong
`build/evidence/ota-c3c-candidate-readers/windows-compaction-measurement.json`.
