# Kế hoạch bàn giao sbk-edge-linux sang máy mới có Ubuntu VM

Ngày04/12/2026. File này là điểm bắt đầu cho người/agent tiếp quản máy mới.
Máy mới đã được xác nhận: **Windows host, chạy Ubuntu bằng VMware**.
**Project/Git working copy chính nằm trên Windows**, ví dụ
`D:\Project\code_linux_v2`; Ubuntu chỉ giữ bản sao phục vụ build/test.
Chỉ bàn giao và khôi phục môi trường ở lượt này; phát triển tính năng vẫn
tạm dừng theo yêu cầu. Không tự coi việc đọc file này là lệnh triển khai tiếp.

## 1. Mốc Git và tình trạng phần mềm

- Repository: <https://github.com/test2012vnz/sbk_linux>, nhánh `main`.
- Source checkpoint đã push: **8660759e885b01fae10d0e746addcd9787d42904**.
  Commit tài liệu bàn giao nằm sau source checkpoint trên cùng nhánh.
- Bao gồm mã OTA/Manager/IPC/storage/time recovery và các thiết kế Web,
  ảnh/PDF/manual người dùng đã yêu cầu đưa vào Git.
- CI source: [Native Linux run47342786311](https://github.com/test2012vnz/sbk_linux/actions/runs/47342786311).
  Đang chạy khi khởi tạo file; phải kiểm kết quả cuối, không suy push=CI pass.
- [SESSION.md](SESSION.md) ghi checkpoint và việc đã làm; [kế hoạch tổng](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md)
  là backlog; [AGENTS.md](AGENTS.md) là quy tắc làm việc.

Đã kiểm host cho dispatch2:371native,37subset UID/GID65534 và278ASan/UBSan,
không skip/diagnostic. [Technical dispatch2](docs/development/native-fixed-slot-dispatch.md)
giữ artifact/source/flag hashes. QEMU R2 trước đó đạt5boot, hai signed installs
và bốn native health confirmations trên256MiB/hai NIC. **Source R2 cũ hơn
dispatch2**; không lấy kết quả R2 làm pass cho profile mới.

**RL09/P0 chưa hoàn thành.** Native fixed-slot dispatch là component storage;
chưa enable mapped foreground/COW, chưa có đủ global Root owner+Manager broker,
chưa nghiệm thu power-cut/board/HIL hoặc production. Tunnel để sau. Target
tiếp tục giữ RAM256MiB, tối đa hai Ethernet: một WAN, một LAN.

## 2. Các mốc chuyển máy

| Mốc | Công việc | Điều kiện hoàn thành |
| --- | --- | --- |
| M0 | Giữ source Git và sao lưu artifact cần thiết từ máy cũ | Remote chứa checkpoint; có manifest/hash của gói sao lưu; không xóa dữ liệu cũ |
| M1 | Dựng Ubuntu VM, SSH/shared folder và build mirror trên ext4 | Ubuntu24.04/x86_64, đủ disk/RAM; Windows vẫn là source chính |
| M2 | Clone trên Windows, đồng bộ một chiều và khôi phục dependency archives | Mirror khớp source Windows; lock giữ nguyên; không dùng CMakeCache/object cũ |
| M3 | Build/test native đầu tiên trên máy mới | Có toolchain/evidence mới và focused tests đạt; không nhận pass máy cũ là pass máy mới |
| M4 | Khôi phục gateway component environment | RTU/TCP/IEC104/archive configure/build đúng option, dependency root mới |
| M5 | Chuẩn bị lại ARM64/QEMU inputs | Sysroot/toolchain/kernel/U-Boot/RAUC/protoc có manifests/hash và path mới hợp lệ |
| M6 | Tiếp tục RL09 khi người dùng yêu cầu | Duyệt scope theo AGENTS; global owner/foreground/reader-first rồi mới nghiệm thu QEMU mới |

## 3. Cấu hình Ubuntu VM và nơi đặt source

Mô hình cụ thể: **Windows → VMware → Ubuntu → QEMU ARM64**. VMware chạy
Ubuntu phát triển x86_64; QEMU bên trong Ubuntu mô phỏng board ARM64. Không
thay VMware bằng QEMU và không cấp Ubuntu VM chỉ256MiB RAM.

| Nơi chạy | Công việc |
| --- | --- |
| Windows | Giữ project/Git chính, chỉnh sửa source, commit/push; mở VMware và điều khiển build qua SSH |
| Ubuntu trong VMware | Nhận source mirror từ Windows; CMake/Ninja/GCC, native tests, cross-build, đóng gói và chạy QEMU |
| Guest QEMU ARM64 | DUT256MiB/hai Ethernet WAN-LAN, kiểm service/boot/OTA theo scope được duyệt |

Source chuẩn ở Windows. `~/work/sbk_linux` trong Ubuntu là **build mirror**,
không phải nơi chỉnh sửa/commit độc lập. Đồng bộ một chiều Windows→Ubuntu trước
checkpoint; binary/cache/evidence ở Ubuntu. Không build một bản clone VM cũ rồi
nhận nó là test cho những chỉnh sửa mới ở Windows.

Dùng **Ubuntu24.04 LTS x86_64** để gần môi trường WSL và GitHub CI hiện tại;
đây là baseline dự án, không phải tuyên bố phiên bản Ubuntu mới nhất. Nếu VM
hiện có là bản/kiến trúc khác, ghi lại và kiểm toolchain trước, không dùng
nguyên cross-toolchain x86_64 trên ARM64 host.

Cấu hình tham chiếu do dự án đề xuất:4–8vCPU,8–16GiB RAM, SSD virtual disk
150–200GiB. Đây là ngân sách build/development, **khác RAM256MiB của DUT**;
điều chỉnh theo tài nguyên máy vật lý và chừa RAM/CPU cho hệ điều hành host.
Máy8GiB bắt đầu build `-j2`; chỉ tăng parallel khi đã quan sát RAM/disk.

- Đặt VMDK/virtual disk trên ổ SSD host còn đủ chỗ, tránh lặp lại ổ C đầy.
  Theo dõi cả free space host và `df` trong Ubuntu: thin virtual disk còn trống
  trong guest không đồng nghĩa host còn chỗ. Chừa khoảng40GiB free trong VM
  trước đợt build/QEMU lớn, dùng ngân sách riêng cho mỗi cohort.
- Source chính ở Windows; bản source mirror/build/cache ở ext4 Ubuntu, ví dụ
  `~/work/sbk_linux`. Shared folder chỉ đọc như `/mnt/hgfs/sbk_project` cấp
  source đầu vào để đồng bộ, không đặt build đang chạy trên đó.
  Không kỳ vọng VM luôn nhanh
  hơn máy cũ: CPU/RAM/SSD và cold dependency build vẫn quyết định thời gian.
- Một NIC NAT của Ubuntu VM đủ để clone/download. Hai NIC WAN/LAN là hai NIC
  của **guest QEMU**; không cần gán vai trò WAN/LAN cho hai NIC thật của host.
- QEMU ARM64 trên x86_64 dùng TCG trong bài hiện tại. Không coi bật nested
  virtualization là tăng tốc ARM64 bằng KVM. Instruction-clock result chỉ là
  kiểm chức năng, không benchmark thời gian thực.

Tham khảo cài hệ điều hành: [Ubuntu Desktop](https://ubuntu.com/tutorials/install-ubuntu-desktop).
Phân biệt virtualisation/emulation: [QEMU accelerators](https://www.qemu.org/docs/master/system/introduction.html).
Không chạy lệnh flash hoặc ghi block device máy thật khi phục hồi lab.

### Kết nối Windows với Ubuntu VM

Trong VMware, giữ NIC của Ubuntu ở NAT cho Internet. Thử SSH từ Windows tới
IP của NIC Ubuntu trên mạng VMware; nếu không tới được, kiểm VMnet adapter,
địa chỉ và firewall trước, không đổi topology WAN/LAN của bài QEMU để chữa SSH.

Chạy trong console **Ubuntu**:

```bash
sudo apt-get update
sudo apt-get install -y openssh-server
sudo systemctl enable --now ssh
ip -brief address
```

Chọn IP của NIC VMware (thường ens33/ens160), không lấy loopback hoặc TAP của
QEMU. Nếu UFW đang bật, chỉ cho SSH từ Windows host/mạng VMware cần thiết;
không mở port22 ra Internet. Tên user và IP sau đây chỉ là ví dụ, phải thay
bằng user/IP thực của VM.

Chạy trong **Windows PowerShell/Terminal**:

```powershell
Get-Command ssh
ssh ubuntu_user@192.168.100.128
```

Nếu Windows thiếu `ssh`, bật OpenSSH Client trong Optional features. Sau khi
đăng nhập, chạy các lệnh Linux ở mục5–7 trong terminal SSH, không dán chúng
trực tiếp vào PowerShell chưa kết nối. Có thể gọi một lệnh build từ Windows:

```powershell
ssh ubuntu_user@192.168.100.128 'cd ~/work/sbk_linux && cmake --build --preset linux-debug --parallel 2 --target sbk-edge-root-reader-source-tests'
```

Quyền SSH vào Ubuntu và quyền GitHub trên Windows là hai bước đăng nhập khác
nhau. Không chép token Git Windows vào source. Shared folder VMware cấp source
đầu vào và chuyển tar/ZIP; source mirror/build thực đặt trên ext4. Khi lấy
artifact về Windows, giữ manifest/hash đi cùng; không chuyển build directory
thành workspace Windows rồi dùng lại CMakeCache.

Hướng dẫn chính thức: [Ubuntu OpenSSH server](https://documentation.ubuntu.com/server/how-to/security/openssh-server/),
[Windows SSH client](https://learn.microsoft.com/en-us/windows/terminal/tutorials/ssh).

### Đồng bộ source Windows → Ubuntu

Trong VMware Shared Folders, chia sẻ **project Windows chính** với tên ví dụ
`sbk_project`, đặt read-only đối với Ubuntu. Xác nhận đường dẫn mount thật;
`/mnt/hgfs/sbk_project` dưới đây chỉ là ví dụ, không phải mount đã được cấu hình.
Không đổi vai trò WAN/LAN của DUT để làm shared folder hoạt động.

Lần đầu, sau khi clone project trên Windows ở mục5, tạo mirror độc lập trên
ext4 từ Git local của project Windows. Không hardlink object với nguồn:

```bash
SRC=/mnt/hgfs/sbk_project
test -d "$SRC/.git" && test -f "$SRC/CMakeLists.txt"
mkdir -p "$HOME/work"
git clone --no-hardlinks "$SRC" "$HOME/work/sbk_linux"
git -C "$HOME/work/sbk_linux" config core.filemode false
```

Ubuntu mirror có origin trỏ shared source local, không cần chép credential
Windows hoặc push từ mirror. Nếu Git báo ownership không tin cậy, xác minh
đúng shared project rồi chỉ cho phép đúng path đó; không tắt kiểm tra toàn cục.

Mỗi checkpoint phải tạm ngừng chỉnh sửa Windows trong lúc snapshot/sync.
Ghi lại `git rev-parse HEAD` và `git status --short` trên Windows. Source đã
commit có thể được fetch từ Windows; source chưa commit cần đồng bộ cả file
mới/sửa/xóa. Trong Ubuntu, chỉ sau khi xác minh đây là **mirror dùng riêng**:

Khối sau chạy trong subshell: lỗi kiểm path dừng cả khối, không làm tiếp tới
reset/sync. Fetch/reset chỉ cập nhật **index/HEAD của mirror** theo Git Windows;
`--dry-run` áp dụng riêng cho bước rsync, không có nghĩa Git metadata không đổi.

```bash
(
  set -euo pipefail
  SRC=$(realpath -e /mnt/hgfs/sbk_project)
  MIRROR=$(realpath -e "$HOME/work/sbk_linux")
  test "$MIRROR" = "$HOME/work/sbk_linux"
  test "$SRC" != "$MIRROR"
  test -d "$SRC/.git"
  test -d "$MIRROR/.git"
  test -f "$SRC/CMakeLists.txt"
  test "$(git -C "$MIRROR" remote get-url origin)" = "$SRC"
  git -C "$MIRROR" fetch origin HEAD
  git -C "$MIRROR" reset --mixed FETCH_HEAD
  rsync -a --no-owner --no-group --checksum --delete --dry-run --itemize-changes \
    --exclude='/.git/' --exclude='/build/' --exclude='/.cache/' --exclude='/out/' \
    --exclude='node_modules/' --exclude='__pycache__/' --exclude='*.pyc' \
    --exclude='dist/' --exclude='coverage/' --exclude='test-results/' \
    --exclude='playwright-report/' --exclude='.env*' --exclude='*.key' \
    --exclude='*.db*' --exclude='*.log' --exclude='*.img' \
    --exclude='*.qcow2' --exclude='*.raucb' \
    "$SRC/" "$MIRROR/"
)
```

Lệnh reset chỉ dùng cho mirror phái sinh đã xác minh, không chạy trên project
chính Windows. Nếu đã chỉnh sửa riêng ở mirror, lưu lại và xử lý trước; không
dùng quy trình này để bỏ thay đổi của người dùng. Không bỏ qua guard khi sai path.

Đọc dry-run: mọi deletion chỉ được ở source mirror, build/cache/evidence phải
được giữ. Khi đúng, chạy lại cùng khối lệnh bỏ `--dry-run`; không dùng
`--delete-excluded`. Đây là quy trình đề xuất để setup trên máy mới, **chưa
có script đồng bộ tự động được triển khai hoặc kiểm trên VMware mới**.

Sau sync, kiểm `git status`/HEAD ở mirror so với Windows và đối chiếu hash các
source thay đổi; chỉ build khi snapshot khớp. Các file bị loại không được là
input source cần cho build. Nếu native dependency/include tree đã đổi, để
CMake reconfigure theo source mới. Không sync khi build/test đang chạy.
Artifact ghi source commit cùng dirty/file manifest nếu kiểm working tree.
Trước đóng gói/frozen QEMU, chốt commit Windows, sync lại và dùng source sạch.

Ngữ nghĩa dry-run/deletion/exclude theo [rsync manual](https://download.samba.org/pub/rsync/rsync.1).

## 4. Những gì chuyển bằng Git và những gì sao lưu riêng

| Nhóm | Nguồn máy cũ | Cách xử lý |
| --- | --- | --- |
| Source/config/schema/docs/Web/manual | Repository Git | Clone main; đã có trong source checkpoint |
| Dependency source archives | `.cache/dependencies/` (~28MiB lúc kiểm) | Có thể copy để giảm tải; CMake vẫn kiểm SHA theo lock |
| ARM/host `.deb` input packages | `build/qemu-arm64/` (~210MiB), `build/vp01-qemu/debs/` (~21MiB) | Copy cùng manifests; giải nén/toolchain lại trong VM |
| Evidence/checkpoint/log/seal | `build/evidence/` (~3,1GiB) | Sao lưu riêng, giữ báo cáo đỏ lẫn xanh; không có trên Git |
| Baseline/archive đã giữ | `build/archives/` (~6GiB) | Giữ như forensic/reference; không restore thành build cache đang dùng |
| Frozen QEMU R1/R2/R9 | `/var/tmp/sbk-edge-health-capacity-r1`, `...-r2`, `/var/tmp/sbk-edge-generation-fallback-r9` (~3/3/1,8GiB) | Copy nếu cần giữ bằng chứng raw; không resume/relabel cohort cũ |
| R2 service package | `/var/tmp/sbk-edge-time-recovery-package-r2` (~131MiB) | Giữ hashes/reference; không gọi đó là package của source mới |
| Native/ASan/TSan/ARM build trees | `/var/tmp/sbk-edge-*linux-*`, `/var/tmp/sbk-edge-arm64-wan-lan-release` | Rebuild; không copy CMakeCache, object, Ninja state hoặc protoc cũ để dùng trực tiếp |
| VHDX WSL nguyên khối | Windows WSL distribution | Không cần chuyển cho cách dựng sạch này; không xóa trước khi xác nhận bàn giao |

Ưu tiên giữ `build/evidence/fixed-slot-dispatch`, `root-journal-slots`,
`root-job-records`, `time-client-recovery`, `qemu-health-capacity` và evidence
R9 được SESSION dẫn. Các wrapper trong build/evidence bị ignore, vì vậy clone
Git không tự mang chúng sang. Lệnh build/test chuẩn vẫn nằm trong repo.

Rootfs/toolchain/boot-chain input cũ còn dùng các metadata như U-Boot/RAUC/
env-tools JSON và kernel extra modules. Xem **đúng đường dẫn và argv đã dùng**
trong `build/evidence/time-client-recovery/prepare1/preflight.json`,
`build-context.json`, `gateway-package.json`, source ZIP và `sources.sha256`.
Các `/mnt/d/...` và `/var/tmp/...` ở đó là lịch sử máy cũ, không phải cấu hình
phải hard-code vào source máy mới.

Sao lưu bằng tar/rsync có hỗ trợ sparse files, permissions và symlink; giữ
manifest SHA256 của file/gói đã chuyển. Với dữ liệu root-owned, lưu metadata
owner/mode; không chown/sửa manifest để làm verifier pass. File tar chuyển qua
shared folder được, nhưng chỉ giải nén artifact thực thi vào ext4 riêng.
Không đẩy lab private keys, credential, raw image hoặc build cache lên Git.
Lab mới tạo signing keys riêng; không dùng khóa sản phẩm để chạy lab.

**Inode/lease binding:** copy một thư mục store sang filesystem mới không giữ
host device/inode. Không mở lại binding store cũ như job đang hoạt động và
không chỉnh IDs trong manifest. Raw disk image có thể giữ bytes/inodes *bên
trong image*, nhưng host files, ownership, paths và device mapping vẫn phải
được kiểm riêng. Frozen cohort chỉ giữ để audit; bài kiểm mới tạo output mới,
resources/binding/keys mới trên VM, không overwrite cohort đã chạy.

Không xóa source/evidence/WSL máy cũ cho tới khi M0–M3 đã đạt và gói artifact
cần giữ đã được copy/đối chiếu hash xong.

## 5. M1–M3: dựng native environment và kiểm đầu tiên

Các lệnh sau **chưa chạy trên máy mới**. Clone project chính trong **Windows
PowerShell**, tại path người dùng chọn; ví dụ:

```powershell
New-Item -ItemType Directory -Force D:\Project | Out-Null
Set-Location D:\Project
git clone --config core.autocrlf=false https://github.com/test2012vnz/sbk_linux.git code_linux_v2
Set-Location D:\Project\code_linux_v2
git switch main
git pull --ff-only
git merge-base --is-ancestor 8660759e885b01fae10d0e746addcd9787d42904 HEAD
git status --short
git log -2 --oneline
```

Nếu project đã clone, dùng directory đó thay vì tạo bản thứ hai. Sau đó setup
shared folder/mirror theo mục3. Package/build/test sau chạy bằng user thường
trong **Ubuntu**; chỉ `apt` dùng sudo. Không build toàn project bằng root.

Giữ source text, đặc biệt `.sh`/`.py`, ở UTF-8/LF trong editor Windows để không
đồng bộ CRLF sang Linux rồi lỗi shell/shebang. Tùy chọn clone ở trên được ghi
vào config repo trước checkout, theo [Git clone](https://git-scm.com/docs/git-clone).
Với clone đã tồn tại, kiểm `git ls-files --eol -- '*.sh' '*.py'` trước; chỉ đổi
core.autocrlf không tự sửa bytes đang có. Không reset/clean hoặc format toàn
source để chữa line endings khi còn thay đổi của người dùng.

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build git ca-certificates curl python3 \
  python3-venv libssl-dev openssl autoconf automake libtool pkg-config \
  rsync unzip zip zstd jq time

cd "$HOME/work/sbk_linux"
git merge-base --is-ancestor 8660759e885b01fae10d0e746addcd9787d42904 HEAD
git status --short
git log -2 --oneline

uname -a
uname -m
g++ --version
cmake --version
ninja --version
python3 --version
openssl version
df -h .
free -h
```

Project Windows có thể cần đăng nhập GitHub. Ubuntu mirror lấy source qua
shared folder read-only; không chép token vào URL, source hoặc file kế hoạch.

Nếu đã sao lưu dependency archives, đặt lại vào `.cache/dependencies/` trước
configure. Không tự nâng dependency; [dependencies.lock.json](dependencies.lock.json)
là nguồn URL/version/SHA. CMake tối thiểu3.25; Ubuntu24.04 package phù hợp.

```bash
mkdir -p build/evidence/new-machine-native
git rev-parse HEAD > build/evidence/new-machine-native/commit.txt
cmake --preset linux-debug
cmake --build --preset linux-debug --parallel 2 --target \
  sbk-edge-root-reader-source-tests sbk-edge-root-job-record-tests
./build/linux-debug/tests/sbk-edge-root-reader-source-tests \
  --gtest_output=xml:build/evidence/new-machine-native/journal.xml
./build/linux-debug/tests/sbk-edge-root-job-record-tests \
  --gtest_output=xml:build/evidence/new-machine-native/store.xml
```

Đây là acceptance môi trường ban đầu, không toàn P0. Giữ XML/toolchain/source
commit và phân biệt skip với pass. UID65534 subset cần runner/permissions phù
hợp: không chỉ chạy `sudo` rồi gọi đó là test không đặc quyền. Sau native đạt,
chọn checkpoint sanitizer theo [testing-checkpoints](docs/development/testing-checkpoints.md),
không build full Debug/Release/ASan/TSan sau mỗi chỉnh sửa. Fresh configure đầu
có thể build Protobuf/Abseil/ZeroMQ và chậm hơn các lượt incremental sau.

## 6. M4: khôi phục gateway build options

Phần này cần thiết khi nối lại polling/telemetry/IEC104; không mặc định mọi
lab đã bật chỉ vì preset development configure thành công. Đường dẫn dưới
đây là **ví dụ máy mới**, truyền bằng tham số, không hard-code vào source.

```bash
DEPS_ROOT="$HOME/work/sbk-gateway-deps-v1"
bash tools/ci/prepare-gateway-dependencies.sh "$DEPS_ROOT"
cmake --preset linux-debug \
  -DSBK_EDGE_ENABLE_RTU_LAB=ON -DSBK_EDGE_ENABLE_TCP_LAB=ON \
  -DSBK_EDGE_ENABLE_IEC104_LAB=ON -DSBK_EDGE_ENABLE_IEC104_ARCHIVE_LAB=ON \
  -DSBK_EDGE_RTU_LAB_DEPENDENCY_ROOT="$DEPS_ROOT/root"
cmake --build --preset linux-debug --parallel 2 --target \
  sbk-edge-manager-config-lab sbk-edge-runtime-service sbk-edge-connector \
  sbk-edge-update-lab sbk-edge-ipc-lab
```

Dependency preparation yêu cầu directory mới; không chạy lại trên directory
đã có root/source. Configure sau tiếp tục dùng cùng option/cache. IPsec/tunnel
không bật trong bài phục hồi này. Web hiện có bản tĩnh/mockup; không tự chạy
npm hoặc nhận có Vue production app khi chưa có scope/frontend dependency.

## 7. M5: ARM64 và QEMU

Chỉ bắt đầu sau native/gateway environment đã ổn và đã kiểm đủ input packages.
Không lấy binary/image máy cũ làm artifact deploy mới hoặc flash board thật.

- Dựng host tools theo scripts thực trong `tools/ota/`: `prepare-rauc-host.py`,
  `prepare-rauc-target.py`, `build-qemu-uboot.py`, `build-qemu-uboot-env.py`,
  `build-guarded-uboot-env.py`; đọc `--help` và technical checkpoint tương ứng.
  Các JSON output phải được tạo/kiểm lại cho paths/runtime của VM.
- Khôi phục `build/qemu-arm64/{toolchain-debs,userspace-debs,debs,rtu-debs}` và
  các checksum manifests, host QEMU packages, kernel/modules đúng version.
  APT QEMU trên VM không tự thay thế bộ pinned inputs của runner cũ.
- Native Protobuf build tạo host protoc từ locked version. Chọn đúng binary
  đã build (thường dưới `build/linux-debug/_deps/protobuf-build/`), kiểm
  `--version` và SHA256; không dùng đại system protoc khác version.
- [Toolchain](cmake/toolchains/qemu-arm64.cmake) và
  [QEMU README](tools/qemu/README.md) là nguồn lệnh build/run. Ví dụ builder
  hiện có hỗ trợ `--manager-runtime-polling BUILD HOST_PROTOC HOST_PROTOC_SHA256`;
  đó là gateway baseline, không tự bao gồm global COW writer mới.
- `prepare-gateway-ota-package.py` đóng gói ARM services; generation runner
  nhận U-Boot/kernel/RAUC/env-tools/package metadata qua tham số. Tham chiếu
  argv R2 trong preflight lịch sử để lập input mới, không chạy mù lại paths cũ.
- Cohort mới ở `/var/tmp/sbk-edge-<tên-mới>`,256MiB, đúng hai Ethernet WAN/LAN;
  dùng isolated/frozen harness và instruction clock cho bài chức năng đã chốt.
  Không sửa/tiếp tục cohort failed/completed hoặc nhận cold reboot là power-cut.

Kết quả mới lưu riêng với commit/profile/package/dependency/checksum/toolchain
của VM. VM mới chưa nghiệm thu được chỉ bằng copy report.json cũ.

## 8. M6: điểm tiếp tục phát triển sau bàn giao

Đọc trước [global owner composition](docs/development/ota-global-root-owner-composition-plan.md),
[dispatch2](docs/development/native-fixed-slot-dispatch.md),
[Root record store](docs/development/root-job-record-store.md),
[native boot](docs/development/config-branch-native-boot.md) và
[health QEMU](docs/development/health-capacity-qemu-integration.md).

1. Compose actual install/journal/dispatch/health/Root metadata resources với
   source maintenance, reset fences và reader holds trước effect đầu tiên.
   Không tạo fake lease/always-true grant để có positive test.
2. Nối native issuer, Manager bootstrap và authenticated local Root broker;
   giữ file config là nguồn persistent, không mở lại source mặc định khi
   COW selection/proof thiếu hoặc sai.
3. Nối profile2 vào foreground sau đủ reader declarations/actual measured
   current-candidate-fallback floor, theo rollout reader trước writer.
4. Nghiệm thu COW/confirm/rollback/fallback/cancellation/retention/rollover và
   fault matrix trên QEMU256MiB/hai WAN-LAN. Chỉ gạch RL09 khi toàn tiêu chí
   trong kế hoạch tổng có evidence đúng phạm vi; board/HIL và tunnel để sau.

## 9. Nội dung mở chat ở máy mới

> Dự án sbk-edge-linux có project/Git chính trên Windows. Đọc AGENTS.md, SESSION.md và
> KE_HOACH_BAN_GIAO_UBUNTU_VM.md. Máy host Windows chạy VMware Ubuntu; source
> chuẩn nằm trên Windows, đồng bộ một chiều sang build mirror trên ext4 Ubuntu;
> build/test/cross-build/QEMU trong Ubuntu, điều khiển qua SSH từ Windows.
> Source checkpoint8660759 đã push, RL09/P0 chưa
> hoàn tất. Trước mắt kiểm M1–M3 và xác nhận head/toolchain/artifacts; không
> reuse CMakeCache/object/inode bindings máy cũ, không ghi block device host.
> Báo kết quả và trình phạm vi tiếp tục theo AGENTS trước khi sửa mã nguồn.

Đường dẫn Windows `D:\Project\code_linux_v2` và các session/process IDs cũ
không phải môi trường đang chạy trên VM. Sau bàn giao cập nhật SESSION bằng
path/checkpoint/commit/CI thực của máy mới; không xóa lịch sử đỏ/xanh hiện có.
