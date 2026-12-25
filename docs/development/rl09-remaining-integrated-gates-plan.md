# RL09 — gom nghiệm thu dữ liệu A/B và rollover job thứ năm

Trạng thái 08/12/2026: Admin Coordinator đã duyệt phạm vi harness LAB theo ủy quyền của người dùng. Ưu tiên gate dữ liệu trước rồi chuỗi job 2–5. Các report runner tách `pre_ota_persistent_stores_preservation_tested` và `five_jobs_tested`. Chỉ dùng store/owner có thật trong cohort, gồm Connector IEC104 archive. MQTT outbox chưa có bằng chứng triển khai trong fixture này.

## Tận dụng cùng cohort và bằng chứng đã đạt

- Giữ các bundle ký và hai parent artifact đã xác minh cần cho checkpoint kế tiếp. Pin SHA của signed slot, kernel/rootfs, metadata, helper, payload test và baseline state. Chỉ fork bản sao sau khi QEMU dừng. Dùng cùng signed bytes cho các ca không thay source hoặc profile. Nếu thay mã signed component hoặc format liên quan, kiểm lại provenance và ký mới.
- Ghép khởi tạo dữ liệu trước install với signed job 1 của lần chạy tích hợp mới. Từ state sau confirm, fork một nhánh thực hiện cold reopen và fallback, một nhánh tiếp tục job 2–5. Dùng cùng preimage nghiệm thu cho cả hai nhánh. QEMU chạy tuần tự, chuẩn bị manifest, helper và bản sao offline trong khi build khi công việc độc lập. Giữ các archive nhỏ sau mỗi checkpoint, chỉ giữ raw image nếu còn nhánh tham chiếu.

## Phạm vi triển khai

1. `tools/qemu/run-rl09-cow-lab.py`, `tests/integration/gateway_cow_rl09.py`, `gateway_cow_health.py`, `gateway_cow_fallback.py`, và helper fixture có thể dùng lại từ `gateway_persistence_test.py`. Thêm kịch bản LAB có gate opt-in: trước job 1, lưu config/polling/time qua owner hiện có, tạo các row/cursor có ACK qua Connector, ghi witness cho profile và dữ liệu. Dừng sạch trước snapshot. Sau confirm và sau fallback, kiểm actual Manager selection, revision/payload, data/schema, outbox/replay và credential/identity dưới đúng slot và service. Lưu kết luận và số lượng/mốc không nhạy cảm. Không ghi secret hoặc hash từng credential. Tái sử dụng oracle và các so sánh đã kiểm native. Không đổi API, runtime, schema hoặc migration.
2. Trong cùng phạm vi runner/payload LAB, tổng quát hóa job 1 cố định sang job 2–5 bằng manifest đóng, ID riêng và source/target lấy từ actual verified committed state. Mỗi generation dùng signed candidate tương thích ABI/layout/profile, đúng plan/bundle/target. Dừng khi thiếu predecessor hoặc gặp reader không tương thích. Giữ root/boot/NOR/selection và hai branch đang phục vụ đúng contract; không giả lập release bằng cách viết record tay.
3. Thực hiện quota negative trên fork từ cùng committed generation trước reclamation, xác nhận từ chối giữ head/NOR/selected bytes. Đường dương dùng các owner rollover đã có, kiểm cặp slot giữ, quota và danh sách archive/branch đã thu hồi, rồi chạy signed job 5. Nếu runner cần hành vi mới ngoài harness để phần này chạy, mô tả đúng blocker và trình kế hoạch riêng trước khi sửa component. Bài đọc reader thiếu version dùng verified signed slot riêng hoặc reuse kết quả có cùng helper, input và toolchain, không sửa trực tiếp ảnh đã ký.

## Đầu vào ký cho job 2–5

Runner có opt-in `five_job_releases` để chuẩn bị A0/B0 và dãy nâng cấp
B1 → A2 → B3 → A4 → B5 dưới cùng CA LAB. Payload startup vẫn chỉ chứa các
bundle cần cho startup và job đầu. B3/A4/B5 nằm riêng ở host cùng raw image,
manifest và SHA-256 để bước job tương ứng chọn bundle theo lineage đã xác
minh. R16/R18/R19 chỉ ký tới A2, nên có thể dùng A2 cho checkpoint nối job 2.
Để nghiệm thu qua B5 cần một cohort có đầy đủ bundle cùng CA từ đầu, vì key
tạm của r16 đã dọn và key mới sẽ không khớp trust của ảnh r16. Việc chuẩn bị
release set chưa xác nhận chuỗi năm job.

R20 đã dựng và xác minh đủ 7/7 bundle qua RAUC trên VMware. Cả hai slot
dùng cùng CA LAB với purpose `codesign`. SHA-256 của từng signed bundle,
raw image và manifest khớp index. CP1 runner đạt 24/24. Startup r20 B→A→A đã
đạt, chưa seed dữ liệu hoặc chạy job 2–5. [Bằng chứng runner](../../build/evidence/rl09-vmware-job5-release-set-20261207/cp1-evidence.tar),
[bằng chứng bộ ký](../../build/evidence/rl09-vmware-job5-release-set-20261207/signed-release-evidence.tar).

CP1 retention v3 đạt 15/15 trên VMware, gồm rolling predecessor, checkpoint
và reclaim, quota từ chối trước reserve. So với snapshot r21, trial native
giữ 234 dependency và chỉ thay `rauc_config_retention.hpp` để kiểm đường
`Capture::retirement_history`. R21 boot dùng retention cũ theo phạm vi job 1.
Kết quả 15 ca chưa phải kiểm reader, quota và reclaim trên chuỗi job đã ký.
[Bằng chứng retention v3](../../build/evidence/rl09-vmware-job5-release-set-20261207/retention-v3-cp1-evidence.tar).

CP1 reader floor trên Ubuntu VMware đã xác minh **11/11 ảnh ký**, gồm 7
release r20 và 4 release r21. RAUC kiểm chữ ký dưới CA riêng của cohort.
SHA của raw ext4 phải khớp checksum `rootfs.ext4` trong manifest đã ký trước
khi trích helper. Cả 11 ELF Root health khai báo lineage checkpoint v3 và
cả 11 ELF Manager khai báo registry v3. ELF trial trong cả hai bộ vẫn có
guard text của đường rolling retirement. Bốn ca native kiểm reader thiếu
hoặc trùng note và tương thích v1/v2/v3 đều đạt. Tệp đo reader trên mirror
có SHA khác workspace, nên đã chạy lại với đúng tệp workspace và nhận kết
quả giống từng byte. Ca reader thiếu v3 là fixture native. Chuỗi job 5 vẫn
cần giữ đúng cặp slot ký, kiểm quyền thực thi, quota và rolling reclaim trên
ảnh boot tích hợp.
[Bằng chứng signed reader floor](../../build/evidence/rl09-vmware-release-proof-20261207/signed-reader-floor-exact-cp1-evidence.tar).

Ca âm signed reader v2 đã có bundle LAB riêng `B5-reader-v2.raucb` dưới
cùng CA r20 với A4 và B5. Ảnh mới dùng ELF ARM64 lineage v2 lịch sử có SHA
khớp package manifest, giữ declaration journal cơ bản và install v6. ELF này
khai báo lineage v2 và thiếu rolling health note. RAUC x86_64 xác minh chữ
ký, checksum raw ext4 và manifest của bundle. Dùng `FileView` trên các ELF
trích từ A4 và ảnh âm cho kết quả cặp đạt reader floor v2, từ chối floor v3.
Đợt này chưa chạy lệnh Root reserve/install hay boot guest.

Giữ duy nhất bundle âm, report, manifest và CA công khai tại thư mục VMware
`/var/tmp/rl09-health-inherited-ns-r16-20261207/r20-signed-reader-v2-negative`.
SHA index, A4/B5 và hai ảnh r20 gốc giữ nguyên. Chứng chỉ LAB ký thử hết hạn
2026-12-08 14:31:44 UTC. Muốn chạy ca này trên cohort tích hợp mới thì tái
tạo và ký với CA LAB của chính cohort đó. Bằng chứng hiện tại xác minh
reader floor trên cặp ảnh đã ký, phần quota/rollover và signed boot thực vẫn
theo các bước CP2 bên dưới.
[Bằng chứng ca âm signed reader v2](../../build/evidence/rl09-vmware-release-proof-20261207/signed-reader-v2-negative-cp1-evidence.tar).

## Sức chứa archive IEC104 trong lab nhiều lần boot

Đọc offline r21 từ bản sao state đã replay ext4 và SQLite WAL. Archive có 171
row sau xác nhận và 256/256 sau cold reopen, integrity OK, chỉ dùng 9/128 page.
Supervisor có đủ process evidence trong publication cuối. Manager và Runtime
khỏe, generation của các service khớp. Kiểm tra `archive_ready` của Connector
trả false, tương ứng với đường append bị chặn khi chạm giới hạn row. Không có
ACK hoặc row hết hạn trong hai snapshot này. Lỗi Root `supervised native process
source` trong các lượt inspect chưa có mã chi tiết để quy cùng nguyên nhân.
[Bằng chứng r21](../../build/evidence/rl09-vmware-release-proof-20261207/r21-archive-quota-evidence.tar).

R22 cấp quota riêng cho fixture RL09 trước bootstrap của seed và health, với
16.384 row và 1.024 page. Cadence 200 ms và chính sách retention giữ nguyên,
cho khoảng 54 phút lưu mẫu nếu capture liên tục. Giữ owner, ACK/cursor, storage
format và kiểm `archive_ready` theo kết quả Connector thực. Test quota OTA của
Root/Manager vẫn theo quota của hai owner đó. Native VMware đạt runner 25/25
và IEC104 archive store 4/4, gồm ca đủ 4.096 row với 128 page, quota giữ qua
ACK/reopen và append được sau prune đúng policy. Kết quả store kiểm cơ chế quota,
cấu hình 16.384 row được kiểm ở fixture contract. R22 đã pin overlay health,
launcher và report parent r21.
[CP1 và hash overlay](../../build/evidence/rl09-vmware-release-proof-20261207/r22-archive-fixture-cp1-evidence.tar).

Cold reopen r22 boot B, ba service khỏe và Main gửi confirm. Intent durable
ở 511 ms, plan durable ở 929 ms, native health cuối qua ở 972 ms. Request kết
thúc khi unwind ở 1.042 ms với cửa sổ gốc 1.000 ms. Kiểm foreground cuối báo
`boot_capture/window_closed`, còn −35 ms, stop=false. Với cùng scope confirm,
r21 target ghi plan ở 826 ms, xác minh selected ở 948 ms và gửi grant ở
951 ms. Kiểm offline trên bản sao ext4 xác
nhận active head rev10 có admission, intent và plan, chưa có receipt hoặc
last-good mới. NOR chỉ đổi counter B từ 3 xuống 2 khi boot; phần còn lại của
sector khớp. Registry rev5 vẫn có release. Fallback chưa chạy. Giữ parent và
state/NOR của boot lỗi, dọn 739.418.112 byte ảnh sao trùng và bản offline.
[Terminal, journal và NOR r22](../../build/evidence/rl09-vmware-release-proof-20261207/r22-terminal-evidence.tar).

## Điều kiện nối job và rollover

`run-rl09-cow-lab.py --successor-inputs <cohort-đã-dừng>` in JSON chỉ đọc
để chuẩn bị đầu vào job kế tiếp. Runner kiểm binding boot/slot/operation với
Main receipt và source release, raw images và NOR, lineage của signed index,
slot/platform, rồi đối chiếu SHA của bundle, rootfs và manifest. Patch version
lấy từ vị trí trong bộ release đã ký, có tính hai ảnh factory. Đầu ra có
`live_manager_catalog_verified=false` và `install_authority=false`. CP1
native VMware đạt 26/26, gồm predecessor giả và bundle đổi, và đã kiểm trên
parent r21 thật để chọn A2 cho job 2. Bước source boot phải đọc lại catalog
qua Manager trước khi lập plan và cấp quyền Root.
RAUC `info` kiểm chữ ký theo purpose `codesign` và manifest binding đạt 4/4
bản của r21 dưới cùng CA LAB. A2 có version `0.2.3`.
[CP1 và manifest A2](../../build/evidence/rl09-vmware-release-proof-20261207/successor-cp1-evidence.tar),
[xác minh chữ ký](../../build/evidence/rl09-vmware-release-proof-20261207/r21-a2-codesign-evidence.tar).

Runner có `--successor-source-probe <cohort-đã-dừng> --successor-output
<thư-mục-mới>` để chuẩn bị nguồn job kế tiếp. Chạy trên bản sao riêng sau khi
xác minh image, state và NOR. Guest khởi chạy Manager/Runtime/Connector của
slot đã xác nhận. Updater LAB với UID catalog gọi `manager-catalog` qua IPC
trong thời hạn hữu hạn. Harness đối chiếu boot mới, branch và version đầy đủ
từ selection đã quan sát, cửa sổ catalog, inventory và digest với dữ liệu
thật của Manager. Báo cáo chỉ có `live_manager_catalog_verified=true` sau
khi kiểm này và shutdown đạt. Host kiểm ảnh signed không đổi và NOR chỉ giảm
counter boot tự nhiên. Probe dùng file backend tạm trong `/run` để đọc
catalog. Kết quả giữ `install_authority=false` và không cấp reserve, install
hay activate. Bước cài vẫn phải lấy lại nguồn và yêu cầu Root kiểm quyền.
Native VMware runner đạt 27/27, trong đó có catalog sai boot, stale, sai
revision, trùng primary và tự khai install authority. Kiểm IPC Manager riêng
đạt 4/4. `--successor-inputs` vẫn chọn B→A2 trên snapshot r21. Chưa chạy
`--successor-source-probe` trên khách ARM64.
[Bằng chứng CP1 kiểm catalog nguồn](../../build/evidence/rl09-vmware-release-proof-20261207/catalog-source-cp1-evidence.tar).

Sau khi probe xác minh nguồn, runner dựng `branch_plan_preview` theo format
`sbk.config.branch-plan` v1 và ghi SHA-256 của bytes canonical vào report.
Plan ghép version và inventory từ Manager với digest manifest của candidate
đã xác minh. Mỗi preview tạo bộ ID riêng cho job, operation và đích. Giai
đoạn này hỗ trợ một binding `local`, store format 1/2 và không có reset.
Nguồn không thuộc profile đó bị từ chối trước khi tạo plan. Không có thay
đổi schema, format hoặc migration của Manager. Report yêu cầu lấy lại nguồn
trước install. Root vẫn phải xác minh inventory cài đặt, slot và predecessor,
sau đó chạy reservation và giữ nguồn trước khi ghi slot.

Native VMware đạt 28/28. Bộ giải mã C++ chấp nhận và mã hóa lại khớp từng
byte với preview ghép snapshot r21, manifest A2 và catalog fixture. Nguồn
catalog thật còn cần kiểm trong guest. [Bằng chứng CP1 preview](../../build/evidence/rl09-vmware-release-proof-20261207/successor-plan-cp1-evidence.tar).

Probe nguồn gọi `--inspect-config-retention` trước khi khởi động Manager
để Root có thể đọc nhất quán registry và các reservation. Policy chỉ đọc
dùng các đường dẫn đã lưu của job trước và `retained_health_windows` cho
các job cũ còn tham chiếu. Runner đối chiếu manifest hai slot, generation
journal, cặp reservation metadata/records và bản ghi nhả nguồn trước khi
dựng preview. Khi Root báo hết quota, giữ danh sách blocker và bỏ preview.
Kiểm thử native 29/29. Đọc offline bản sao ext4 r21 xác nhận A0/B1, job 1,
registry rev5 có release và rolling head rev6; SHA ảnh gốc giữ nguyên. Kết
quả offline chỉ xác minh nguồn đầu vào. Root chưa chạy probe này trong guest.
[Bằng chứng CP1 retained source](../../build/evidence/rl09-vmware-release-proof-20261207/retained-source-cp1-evidence.tar).

`--stage-successor-inputs <cohort-đã-dừng> --successor-output <thư-mục-mới>`
chuẩn bị bundle và phần cố định của policy v4 trước boot. Runner kiểm lại
digest manifest integrity từ release đã ký, SHA/version của kernel và kích
thước slot, rồi so bytes bundle staged với signed index. Output gồm
`valid.raucb`, `policy-template.json` và report. Template chưa có job ID.
Policy thực chỉ được dựng sau khi guest có nguồn Manager mới và Root đã xác
minh đúng predecessor. Stage không sửa ảnh parent và không khởi động QEMU.
Native 30/30. A2 của r21 đã staged và đối chiếu SHA thực bên VMware. Các hash
state/NOR/slot A/B nguồn giữ nguyên.
[Bằng chứng staging A2](../../build/evidence/rl09-vmware-release-proof-20261207/stage-source-cp1-evidence.tar).

Probe nguồn nhận tùy chọn `--successor-staged-inputs <thư-mục-staged>`.
Runner kiểm lại bundle, snapshot và template từ signed metadata. Khi Root
inventory đủ điều kiện và catalog đã được đối chiếu, report dựng
`install_policy_preview` v4 với job ID của branch plan mới. Kiểm lại digest
manifest khi ghép hai phần. Bản preview chỉ nằm trong report, với
`install_authority=false`, và không dùng thay catalog mới khi cài thật.

Harness dùng hàm chung dựng policy `reserve`, `hold`, `prepare`, `install`
và `activate` từ branch plan và metadata/record reservation. CP1 native
31/31. Cả năm policy của job 1 khớp từng byte với bản lưu trong state r21.
Bundle/policy A2 thật được đối chiếu với branch plan từ catalog fixture.
Chưa chạy guest và chưa thực hiện reserve hay install A2.
[Bằng chứng CP1 policy](../../build/evidence/rl09-vmware-release-proof-20261207/policy-handoff-cp1-evidence.tar).

`--successor-reserve-probe <cohort-B1>` cùng `--successor-staged-inputs` và
`--successor-output` chuẩn bị một fork mới riêng cho reserve B1→A2. Guest
đọc lại Root retained inventory và Manager catalog trong cùng boot, dựng
branch plan mới, stage candidate vào namespace riêng, rồi gọi Root
`--reserve-config-generation`. Result phải có reader gate compatible đã
reap, inventory digest khớp retained journal và đúng cặp reservation ID,
job, generation, source B và target A. Guest kiểm registry giữ nguyên. Host
kiểm SHA hai slot và NOR chỉ đổi bộ đếm boot tự nhiên. Mode này không gọi
hold, prepare, install hay activate. Bản gốc đã xác nhận giữ nguyên.

CP1 native 32/32. CLI từ chối thiếu staged A2 trước khi tạo output khi dùng
snapshot r21 thật. Chưa chạy lệnh Root reserve trong guest ARM64.
[Bằng chứng CP1 reserve A2](../../build/evidence/rl09-vmware-release-proof-20261207/successor-reserve-cp1-evidence.tar).

`--successor-install-probe <cohort-B1>` nhận cùng staged inputs và một
`--successor-output` mới. Runner dùng một fork mới từ snapshot đã xác nhận.
Guest dùng catalog cùng boot và inventory của Root để dựng một job mới. Job
giữ bộ khóa peer hiện có và health window của B1. Harness tạo thư mục health
trống có `owner.lock` cho A2. Root sở hữu việc cấp phát journal trong thư mục
này. Supervisor chạy `reserve → hold → prepare → install → activate` trong
cùng boot nguồn. Đường reserve-only vẫn độc lập.

Host ghi `successor-install-report.json` sau khi quan sát đủ năm bước đúng
thứ tự, receipt install và activation cùng job/generation/boot, cả hai slot
được đọc trực tiếp và toàn sector NOR khớp receipt. NOR phải giữ phần đuôi
và counter B sau lần boot nguồn, chuyển primary sang A với đúng một lượt
trial. Report dừng ở `awaiting_reboot`. Boot A, health confirm và release
cần checkpoint riêng mới được tính đạt. API và format record không đổi.

CP1 native trên VMware đạt 35/35, gồm loader Supervisor, health root trống
và ca sai thứ tự, boot, slot, receipt, raw slot hoặc NOR. CLI kiểm lại staged
A2 thật từ r21 và từ chối đầu vào chưa stage trước khi tạo output. SHA của
state/NOR/A/B nguồn khớp trước và sau. Chưa boot guest hay thực hiện cài A2.
[Bằng chứng CP1 cài A2](../../build/evidence/rl09-vmware-release-proof-20261207/successor-install-cp1-evidence.tar).

`--successor-target-health-probe <fork-A2-đã-activate>` tiêu thụ report của
job 2 và dùng log `cold-2` riêng cho đúng một lần boot thử. Trước boot, host
đối chiếu index ký gốc, bytes A2/B1, dấu activation và SHA toàn sector NOR
với receipt của Root. Trên A, guest yêu cầu Manager đã chọn đúng branch
trong plan, install context và selection đều trỏ đúng job/generation, và
installed reference khớp signed A2. Counter A phải giảm tự nhiên từ 1 xuống
0 và B giữ 2.

Supervisor dùng job ID của A2 và health window đã reserve cho job 2. Sau
Main `receipt_verified` và inspect độc lập cùng boot, Root chỉ được release
hold khớp plan A2. Registry phải tăng đúng một revision và chỉ thêm release
của hold đó. Host đọc lại hai slot, kiểm sector NOR khớp receipt, A được
confirm lên 3, B giữ 2 và đuôi NOR giữ nguyên trước khi ghi
`target-health-report.json`. Semantics boot/confirm và policy wire của job 1
giữ nguyên. Log đã tạo chặn chạy lại cùng boot.

CP1 native VMware đạt 38/38. Kiểm trên fixture các ca plan/boot/selection
lệch, receipt Main sai, release sai revision và NOR sai. Kiểm chỉ đọc trên
r21 thấy receipt Main B1, release, health window và SHA toàn sector vẫn
khớp, A2 staged khớp bản ký. Hai CLI từ chối replay job 1 và dùng report job
1 cho A2, trong khi SHA state/NOR/A/B nguồn giữ nguyên. Chưa boot A2.
[Bằng chứng CP1 xác nhận A2](../../build/evidence/rl09-vmware-release-proof-20261207/successor-health-cp1-evidence.tar).

`--successor-inputs` và `--stage-successor-inputs` đọc report cài mới nhất
của fork đã xác nhận. Với job sau A2, host kiểm install job, generation,
plan, receipt Main, release revision, rolling health và cả checksum sector
Root lẫn checksum toàn ảnh NOR được ghi sau confirm. Cả hai ảnh slot phải
khớp đúng hai release liên tiếp trong signed index. Chỉ lấy bundle và kernel
từ thư mục ký gốc cùng cấp, với index, settings và lineage đúng từng byte.
Fork có thể giữ đĩa và report mà không copy lại bundle hay ảnh nguồn để
chọn release kế tiếp. Khi bộ ký kết thúc tại A2, selector từ chối B3 trước
khi tạo staging. Bước này vẫn chỉ chuẩn bị đầu vào cho Root.

CP1 VMware native đạt 38/38, trong đó kiểm chọn A2, B3, A4 và B5 từ fixture,
riêng r21 B1→A2 đã kiểm lại với bundle thật. RAUC xác minh r20 7/7 dưới CA
LAB r20. B3 r20 bị từ chối dưới CA của r21. Bốn ảnh release chung và ba
Root helper của r20 và r21 đều khác SHA. Cần một cohort mới đủ bảy release
từ cùng source snapshot cho lần tích hợp qua B5. Guest install và confirm
các job 3–5 vẫn cần tổng quát hóa và chạy riêng.
[Bằng chứng lineage và chữ ký](../../build/evidence/rl09-vmware-release-proof-20261207/successor-signed-lineage-cp1-evidence.tar).

Harness dùng cùng entry point cho reserve/install/activate và boot/confirm/
release của job 2–4. Slot luân phiên theo generation và phải khớp predecessor,
signed index, catalog, plan, selection, installed reference và receipt Root.
Mỗi fork tạo payload cho bundle mới và giữ map các rolling health window
cũ. Trước khi tạo workspace job, guest kiểm `installed_archive_inventory`
của Root, đúng manifest đang chọn và số archive/quota theo từng slot. Quota
đầy ở slot nguồn vẫn cho phép nhắm slot kia còn chỗ. Quota đầy ở slot đích,
archive không xác minh được hoặc blocker của Root dừng trước stage hay reserve.
Job 5 vẫn bị chặn tại CLI reserve/install cho đến khi có kiểm reader/rollover.

Native VMware đạt 39/39. Fixture kiểm A2/B3/A4 boot binding, confirmation
ở cả hai slot, quota đích B3 bị chặn trước khi tạo workspace hoặc gọi lệnh
ghi Root. Preflight chỉ đọc trên r21 đối chiếu signed A2 đã stage với policy
và payload guest, SHA r21 giữ nguyên. Chưa chạy reserve/install hay boot thật
cho job 2–4 ở checkpoint này.
[Bằng chứng CP1 quota và job 2–4](../../build/evidence/rl09-vmware-release-proof-20261207/successor-quota-cp1-evidence.tar).

Khi bật seed dữ liệu trước OTA, mỗi fork kiểm readback của predecessor theo
đúng job, slot, boot và witness trước khi chuẩn bị ảnh thử. Report install của
fork ghim SHA report predecessor và giữ witness của job 1. Boot target kiểm
lại SHA đó, lấy cursor và sequence đã quan sát ở predecessor làm mức tối
thiểu. Guest đọc bốn row gốc theo witness, kiểm cursor/sequence trước source
release và báo kết quả theo job đang chạy. Host kiểm lại cùng các mốc trước
khi lưu report target. Store Manager của target phải là format 2 và giữ các
document/schema trong witness. Fallback kiểm format của store nguồn ban đầu.
Nhánh chỉ thử OTA giữ witness vắng mặt. Scope này không tăng quota, sửa
store/schema hoặc thay đổi chính sách replay IEC104.

Native VMware đạt 41/41. Fixture kiểm job/boot/slot sai, report predecessor bị
đổi, bật/tắt seed và cursor/sequence lùi. Đọc r21 chỉ đọc xác nhận branch B1
format 2 và nhánh OTA không có bằng chứng dữ liệu, SHA ảnh nguồn giữ nguyên.
Chưa kiểm bảo toàn dữ liệu qua các lượt boot ARM64 trong checkpoint này.
[Bằng chứng CP1 dữ liệu](../../build/evidence/rl09-vmware-release-proof-20261207/successor-data-cp1-evidence.tar).

`--successor-quota-probe <snapshot-đã-confirm>` dùng output sibling mới,
cùng cặp slot đã ký và candidate kế tiếp trong cohort. Probe chỉ gọi Root
`--inspect-config-retention`. Guest đọc hai lần kết quả Root và so SHA của
health head, install context, selection, registry và toàn sector NOR ở
cùng boot. Probe yêu cầu blocker quota thật, từ chối nếu lẫn lỗi recovery hoặc
khác trạng thái được bảo vệ. Host gắn report với đúng job/boot/hai manifest,
đọc lại cả hai ảnh slot và toàn NOR sau khi guest tắt. Chỉ cho phép counter
nguồn giảm tự nhiên khi boot. Probe không nhận staged bundle và báo rõ
`root_reserve_called=false`; nó chứng minh harness chặn trước khi gọi Root
reserve, còn ca chạy thực tế cần boot snapshot có quota đã đầy.

CP1 native VMware đạt 45/45. Test từ chối thiếu predecessor, event ghi xen
vào, inventory sai, quota chưa đầy, đổi journal/head/registry/NOR và báo
nhầm slot. Kiểm chỉ đọc r21 đối chiếu các tệp thuộc owner thực, định dạng
sector theo `fw_env.config` trong slot B và SHA ảnh trước/sau khớp. Lượt này
chưa boot guest ARM64 để chạy quota observation tích hợp.
[Bằng chứng CP1 quota probe](../../build/evidence/rl09-vmware-release-proof-20261207/successor-quota-observation-cp1-evidence.tar).

Khi candidate là B3, quota probe yêu cầu Root xem trước thu hồi trên
checkpoint root chỉ có `owner.lock`. Cả hai lượt inspect phải trả cùng kết
quả. Nếu Root đã xác minh đề xuất, harness chỉ nhận generation 0, đúng hai
archive factory và danh sách reservation rỗng. Guest đối chiếu archive,
reference và bundle với inventory Root. Host đối chiếu lại manifest, checksum
và dung lượng A0/B0 từ signed index. Nếu Root chưa xác minh được, report chỉ
ghi trạng thái để chẩn đoán. Đề xuất không cấp quyền prepare, publish hoặc
reclaim.

Ubuntu VMware đạt 47/47 ca harness và 2/2 ca Root native hiện có về proposal
generation 0 và primitive reclaim khi mở lại. Đọc offline xác nhận r21 có
checkpoint root phù hợp và SHA hai slot, state, NOR, signed index giữ nguyên.
Chưa có preview Root từ guest đang chạy cặp A2/B1.
[Bằng chứng CP1 factory preview](../../build/evidence/rl09-vmware-release-proof-20261207/factory-reclaim-preview-cp1-evidence.tar).

- Trước job mới, lấy phiên bản, hardware/content digest và inventory từ
  `manager-catalog` trên **Manager của slot hiện hành**. Đối chiếu trả lời
  primary với actual Manager selection và report confirmation/release của
  generation trước. `retained_health_windows` giữ đường read-only đến các
  reservation còn tham chiếu. Không tái dùng `factory.json` làm nguồn cho A2.
- Kiểm quota archive của slot đích trước mỗi successor. CP0 offline r21
  đối chiếu committed context, selection và reference v2. Slot B có hai
  archive `B0` và `B1`, B1 đang được chọn. Slot A có một bản `A0` đang được
  chọn. Giới hạn là hai archive mỗi slot, nên trước B3 phải có factory reclaim
  sau khi A2 đã confirm/release. Khi A2/B1 được giữ, checkpoint generation 0
  được xét cho A0/B0. Chạy quota negative trên fork trước reclaim. Giữ riêng
  bài kiểm rollover/reader v3 và quota job 5 trên cặp giữ lúc đó.
  [Bằng chứng quota B3](../../build/evidence/rl09-vmware-release-proof-20261207/b3-archive-quota-cp0-evidence.tar).

### Root factory reclaim trước B3 — đã duyệt ngày 08/12/2026

`FullArchiveQuotaCanPlanFactoryRetirementAfterBothSlotsAdvance` và
`ArchiveReclamationResumesEachNamespaceStepAndPreservesTheOtherArchive` đã
đạt riêng trên native. Chúng kiểm proposal và primitive thu hồi. Cả source
frozen r21 và header hiện tại có guard chỉ cho inspect khi có rolling health
windows. Đường publish/reclaim hiện yêu cầu policy health v6 và mở lại suffix
không truyền map rolling window. Vì vậy ghép harness vào lệnh có sẵn vẫn
không chạy được factory reclaim cho cặp A2/B1 dùng rolling.

Đề xuất thay đổi `tests/lab/rauc_config_retention.hpp` và regression
`tests/unit/update/rauc_install_record_test.cpp` để xác minh và áp dụng riêng
factory retirement generation 0 qua lệnh Root hiện có. Phần harness dùng
`gateway_cow_health.py` và `run-rl09-cow-lab.py` trong phạm vi đã duyệt để
gọi inspect → prepare → publish → reclaim với cùng digest proposal và root
checkpoint. Đọc policy rolling hiện có của job đã commit, kiểm hai slot,
reader floor, storage lock/identity, signed pair và last-good từ Root trước
mọi cut. Cả hai slot phải có generation lớn hơn 0. Retirement phải chỉ chứa
archive factory đã xác minh, không có reservation cần xóa và không đụng
archive đang được chọn. Mọi lần mở lại phải giữ map health window của suffix
để khớp exact last-good, journal và cặp đang được dùng. Lỗi binding, revoke,
stop, expiry hoặc đổi head/reader phải dừng tại bước đang chạy. Quota sau
reclaim do Root đo lại, không tính từ cờ harness. Dùng lại payload checkpoint
v2 generation 0 và API hiện hành. Không đổi wire, schema, quyền cấp job hay
deadline. Guard retirement rolling của generation lớn hơn 0 giữ nguyên cho
đến khi tích hợp reader rollout riêng.

CP1 cần ca dương reclaim A0/B0 sau A2/B1 với rolling history, ca âm trước khi
hai slot đã tiến, reader thiếu floor, archive còn được chọn, source/policy
đổi hoặc expiry giữa các cut. Kiểm restart giữa prepare/publish/reclaim bằng
head exact, và trước/sau so đúng rolling suffix, hai ảnh slot, NOR, selected
branch và quota. Sau parity native/ARM64, ký một cohort đủ bảy release rồi
chạy CP2.

Đã triển khai cho đường LAB rolling. Root ghim policy foreground v2 của
từng slot đã chọn và ràng buộc policy với job đã commit của chính slot đó.
Root yêu cầu hai reader hỗ trợ rolling health và checkpoint v2. Checkpoint
đầu tiên chỉ chứa hai archive factory generation 0 và giữ nguyên suffix
rolling. Root kiểm lại cặp slot, metadata, reader, boot/NOR và head rolling
ở mỗi cut của đường ghi. Sau reclaim, Root mở lại suffix qua checkpoint,
so exact journal/last-good và kiểm lại quota. Runner gọi bốn bước Root theo
cùng proposal digest, so A0/B0 với manifest ký và yêu cầu quota đã giảm
trước khi tạo reservation B3. B3 truyền root checkpoint vào policy của
reservation và các job kế tiếp kế thừa root đó.

CP1 native trên Ubuntu VMware đạt 19/19 ca C++ và 48/48 ca runner Python.
Các fixture kiểm điều kiện thu hồi generation 0, policy của từng slot,
digest sai giữa các bước, replay và quota sau reclaim. Build lại Root
trial helper từ snapshot CP1. Việc thu hồi actual A0/B0, cold reopen, rollback
và chuỗi ký B3/A4/B5 vẫn cần kiểm tích hợp sau parity ARM64.
[Bằng chứng CP1](../../build/evidence/rl09-vmware-release-proof-20261207/b3-factory-reclaim-native-cp1-evidence.tar).

### Binding lưu trữ trong witness dữ liệu trước và sau OTA

R23 qua startup B→A→A. Install dừng trước reserve khi fixture tìm binding
`local` trong kho time. Đọc journal đã replay trên bản sao, đối chiếu ảnh gốc
bằng SHA, xác nhận `time-policy-v1` và `polling-v1` ở revision 2, cùng primary
`local` ở revision 1. Fixture r24 chỉ định binding theo owner ở cả lúc seed
và readback. Mã đọc chứng cứ kiểm binding trong nội dung selection khớp binding
đã yêu cầu, rồi giữ các kiểm tra file, generation và digest hiện có. Native
49/49. NOR, state và payload khởi tạo mới cho r24, cả 7 bundle dùng đúng bytes
đã verify codesign từ r23. [Terminal r23](../../build/evidence/rl09-vmware-release-proof-20261207/r23-install-evidence.tar),
[kiểm tra offline](../../build/evidence/rl09-vmware-release-proof-20261207/r23-owner-binding-offline.tar),
[native và provenance r24](../../build/evidence/rl09-vmware-release-proof-20261207/r24-signing-provenance.tar).

R24 qua startup và đọc được các binding. Install dừng trước reserve khi
fixture băm lineage IEC104 bằng JSON, vì SQLite trả hai trường dưới dạng
BLOB. Fixture nay dùng chung phép băm lineage lúc seed và readback, gắn kiểu
cho trường BLOB để phân biệt với chuỗi có cùng nội dung hex. Không đổi schema
SQLite hay format witness. Native 49/49. Đọc archive thật từ bản sao state
r24 xác nhận integrity OK, 4 hàng, cursor 1 và sequence 6. Kiểm lại SHA
của state gốc sau khi trích. [Terminal r24](../../build/evidence/rl09-vmware-release-proof-20261207/r24-install-evidence.tar),
[native, archive thật và provenance r25](../../build/evidence/rl09-vmware-release-proof-20261207/r25-signing-provenance.tar).

## Điều kiện nghiệm thu

- CP1 chạy fixture validation và replay/negative không cần boot, bao gồm manifest sai generation/slot/profile, identity đổi, missing data/row, stale or capped quota, và giả mạo evidence. Dùng lại kết quả native Manager rollover và service persistence đã pass khi nguồn liên quan khớp.
- CP2 lưu trace trước OTA, sau confirm, cold reopen, fallback và job 5 theo cùng identity lineage. Báo riêng tệp đã ghi, cấu hình, data/schema, credential, reader capability, bytes thu hồi và state của hai slot. Không coi fixture native, signed-reader smoke, hoặc QEMU đã pass là bằng chứng board/HIL.
- Chỉ đề xuất đóng RL09 khi target confirm có `receipt_verified` và source release, cold reopen/fallback giữ cặp software/profile/data, cùng bằng chứng thực về reader và signed job 5/quota/rollover/GC theo roadmap. [Tiêu chí RL09](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md), [service persistence native](native-service-persistence.md).

### Đối chiếu bằng chứng sau R33

Đã kiểm 17 tệp con theo SHA-256 trong hai gói R32/R33 và đọc báo cáo
ngoại tuyến. CP2 còn các điều kiện sau.

| Điều kiện | Bằng chứng hiện tại | Mốc cần chứng minh |
|---|---|---|
| B1 và cold reopen | R32 đọc lại receipt NOR và release đã ghi, hai slot khớp A0/B1 | Giữ checkpoint này làm mốc đối chiếu cho chuỗi kế tiếp |
| A2 nhả source | R33 receipt khớp NOR và có last-good, registry rev8 còn hold do lease Manager hết | Release bền vững đúng operation, đọc lại dịch vụ và registry trước khi mở B3 |
| Rollback | R32 chọn đúng A sau ba lần B lỗi, có intent/plan, sector NOR khớp trước xác nhận và chưa có receipt | Xác nhận A trong deadline, đọc lại receipt và dữ liệu/credential của nhánh fallback |
| B3 → A4 → B5 | B3 chưa chạy. Kiểm reader ký và fixture quota đã có. Runner vẫn chặn reserve/install job 5 tại gate reader/rollover | Thu hồi đúng archive, xác minh quota âm/dương và reader trên cặp giữ thực tế, đọc lại B5 sau chuỗi ký |

B3 và A4 dùng kết quả A2 theo thứ tự. Có thể kiểm rollback trên bản sao
B1 riêng và giữ lineage của chuỗi job. Chuẩn bị job 5 từ source hiện có
trong khi chờ A2, nhưng tiêu chí nghiệm thu job 5 cần state thực sau A4.
[R32 rollback và cold](../../build/evidence/rl09-vmware-release-proof-20261207/r32-cp2-through-fallback.tar),
[R33 A2](../../build/evidence/rl09-vmware-release-proof-20261207/r33-cp2-terminal-evidence.tar),
[R31 reader](../../build/evidence/rl09-vmware-release-proof-20261207/r31-signed-reader-floor-checked.tar).

### R34 A2 đạt, B3 dừng trước ghi checkpoint

R34 xác nhận A2 nhả source bền vững ở registry rev9, receipt khớp NOR
và đọc lại dịch vụ đạt. Ca âm quota B3 đo được cả hai kho archive đầy
2/2, `root_reserve_called=false` và state được bảo vệ giữ nguyên. B3
stage đạt. Ở lượt install, lệnh thu hồi A0/B0 dừng trước reserve, ở lần
kiểm `signed_pair`, mã 5 (`window_closed`). Log ghi elapsed 3.340 ms,
operation còn 26.660 ms, đồng hồ guest và steady đều còn mở. Đây là cửa
sổ ngắn của bằng chứng cặp slot lấy trước inventory.

Đọc trên bản sao đã replay journal của A2 và B3 cho thấy lineage vẫn chỉ
có `owner.lock`, job 3 vắng mặt, context/selection/registry khớp byte và
các namespace archive của hai slot giữ nguyên. Hai raw slot khớp SHA-256.
NOR chỉ giảm counter A một đơn vị khi boot. Đã kiểm SHA-256 ảnh gốc
trước/sau audit và dọn staging. B3 chưa cài và chưa có target receipt.
[Terminal R34](../../build/evidence/rl09-vmware-release-proof-20261207/r34-cp2-terminal-evidence.tar),
[đối chiếu ngoại tuyến có replay](../../build/evidence/rl09-vmware-release-proof-20261207/r34-cp2-b3-replay-offline.tar).

### R35 sửa cửa sổ xác minh thu hồi archive B3

- Mở `tests/lab/rauc_config_retention.hpp` và regression trong
  `tests/unit/update/rauc_install_record_test.cpp`. Giới hạn vào thu hồi
  factory generation 0 trước B3 với hai slot giữ A2/B1, checkpoint v2
  và hai archive A0/B0. Giữ schema, reader, Manager runtime và quy tắc
  quota hiện có.
- Tái sử dụng `InspectedPairIdentity` và đường xác minh của rolling
  inspect để kiểm lại cặp slot ngay tại từng cut cần ghi của prepare,
  publish và reclaim. Mỗi lần đo mới dùng cùng nguồn archive/reference
  đã xác thực dưới lock, so exact pin của slot/manifest, file identity,
  reader/device và context ban đầu. Phép đo mới thuộc riêng thao tác
  thu hồi trong deadline 30 giây ban đầu. Mọi guard journal/head, metadata,
  reader floor, reset, boot/NOR và quota vẫn chạy ở cut hiện có. Deadline
  xác nhận NOR 1.000 ms và lease xác nhận giữ nguyên.
- Regression native cần có inventory kéo dài qua cửa sổ proof cũ rồi
  đạt khi cặp slot còn đúng. Ca reference/manifest/device/reader hoặc
  NOR thay đổi, stop hoặc hết deadline gốc phải giữ state ở cut hợp lệ
  cuối cùng, giữ quyền thu hồi phụ thuộc checkpoint đã commit. Kiểm đọc
  lại quota 1/2 sau reclaim hai archive đúng, không tạo job 3 khi thiếu
  điều kiện. Đo thời gian từng cut với log hữu hạn trước khi ký.
- Sau native và parity ARM64, nếu ELF đã ký đổi thì ký cohort mới để
  helper chạy từ slot đã xác thực. Xác minh A2 rồi chạy B3 quota/reclaim,
  cài và xác nhận trong một chuỗi. Giữ R34 đã xác nhận làm mốc so sánh.
  Người dùng đã duyệt phạm vi R35.

#### Triển khai và CP1 R35

Nhánh ghi factory trước B3 đo lại cặp A2/B1 ngay sau các kiểm tra storage
tại cut. Nhánh này dùng chung phép đối chiếu với rolling inspect và giữ
archive/reference đã xác thực. Bản đo mới phải khớp manifest, inode,
thiết bị của hai slot, metadata, registry và boot/NOR gốc dưới cùng
deadline 30 giây. Reader/head và các kiểm tra quota vẫn giữ tại cut cũ.
Các đường ngoài cặp A2/B1 giữ thứ tự trước đó. Deadline xác nhận 1.000 ms
không đổi. Log thời gian kiểm cặp tại các cut có giới hạn mỗi operation.

Native VMware đạt 41/41 test C++ và 49/49 test runner trên harness sẽ
dùng cho CP2. Fixture kiểm cut publish sau cửa sổ đo cũ, từ chối khi
reference/device đổi, stop hoặc hết deadline trước commit. Ca signed
pair, archive reclaim và đọc quota thực vẫn cần QEMU. ARM64 relink tái
tạo byte R34 trước khi đổi duy nhất header retention trong closure trial,
153 đầu vào giao với native khớp SHA-256, reader notes giữ nguyên.
[Bằng chứng CP1 R35](../../build/evidence/rl09-vmware-release-proof-20261207/r35-cp1-evidence.tar).

#### CP2 R35 qua kiểm cặp slot, dừng ở job B1 còn giữ

Startup, B1 và A2 đạt trên QEMU. A2 đọc lại receipt, release và dịch vụ
đạt. Ca quota âm và staging của B3 đạt. Root vượt qua lần kiểm cặp slot
trước đây báo `window_closed`. Trong bước chuẩn bị thu hồi archive, Root
dừng ở `COW factory checkpoint committed slot job`, trước tạo capacity
checkpoint hoặc reserve job 3.

Kiểm ngoại tuyến thực hiện sau replay journal trên bản sao. Context và
selection hiện ở revision 3 của A2. Manifest B1 ở revision 2, hai dòng
slot B1 vẫn khớp chính xác context và selection hiện hành. SHA-256 của
hai ảnh sau B1 khớp lần lượt với hai hash trước A2. Guard
`read_committed_job` chỉ chấp nhận job khớp revision của head hiện hành,
nên không thể dùng trực tiếp để chứng minh job B1 còn giữ ở revision 2.
Lineage chưa publish, job 3 vắng mặt, context/selection/registry và hai
raw slot giữ nguyên. NOR chỉ giảm bộ đếm boot A một lượt.
[Terminal R35](../../build/evidence/rl09-vmware-release-proof-20261207/r35-cp2-terminal-evidence.tar),
[bằng chứng B3 sau replay](../../build/evidence/rl09-vmware-release-proof-20261207/r35-cp2-b3-offline.tar).

### R36 đề xuất xác minh lineage B1 qua manifest A2

- Thêm phép đọc lineage chỉ đọc cho cặp hai job liền nhau trong
  `apps/update-agent/config_branch_publication.cpp` và header tương ứng.
  `read_committed_job` giữ contract hiện tại. Job mới phải là head đã
  commit theo đúng kiểm tra hiện có. Hai manifest phải canonical, đúng
  inode/owner/reservation, không pending/retiring. Hai hash preimage của
  head phải khớp chính xác ảnh sau của job trước. Kiểm đủ cả revision,
  chỉ thay dòng slot của job mới, và job trước vẫn khớp chính xác slot
  giữ trong context/selection hiện tại. Đọc lại bytes và identity cả hai
  sau kiểm tra, trong deadline/stop ban đầu. Bằng chứng này không cấp
  lease hoặc quyền ghi.
- Dùng kết quả chỉ đọc này trong `tests/lab/rauc_config_retention.hpp`
  khi A2/B1 là cặp factory trước B3. Ràng buộc với exact record journal,
  policy/plan của từng slot và reset/signed pair đã xác minh. Giữ kiểm
  lineage ở các cut hiện có trước publish/reclaim. Các đường khác, NOR,
  deadline xác nhận 1.000 ms, wire/schema và quyền thu hồi giữ nguyên.
- Native trong `tests/unit/update/config_branch_publication_test.cpp`
  và `tests/unit/update/rauc_install_record_test.cpp` chứng minh hai lần
  publish liên tiếp, job lịch sử còn đúng, các ca sai preimage/dòng
  slot/manifest inode, pending/retiring, revoke hoặc hết hạn đều bị chặn
  và không cấp quyền thu hồi. Kiểm tra mã cũ vẫn từ chối đọc job cũ qua
  `read_committed_job`. Sau native và parity, ký lại nếu helper đổi rồi
  kiểm B3 đến receipt, release và dữ liệu. Người dùng đã duyệt R36.

#### Triển khai và CP1 R36

`read_retained_predecessor_job` dùng hai dòng inventory đã pin. Manifest A2
phải chứng minh lần commit đang được chọn. Hai ảnh sau B1 phải trùng chính
xác hai preimage của A2; áp dụng lại proposal A2 trên ảnh B1 phải tái tạo
đúng context và selection đang hoạt động. Phép đọc đối chiếu lại inode và
bytes manifest, metadata và lifecycle trước trả kết quả. Đường factory
rolling dùng kết quả này cho slot giữ lại và kiểm lại chain ở cut trước
publish/reclaim, cùng kiểm signed pair, reset và NOR hiện có. Deadline xác
nhận vẫn 1.000 ms và wire/schema giữ nguyên.

CP1 Ubuntu VMware đạt 56 kiểm thử publication, 42 C++ Root/retention và
49 runner. Có regression hai commit thật, preimage sai, manifest cùng
bytes nhưng khác inode, pending/retiring và stop/hết hạn. Depfile native
và ARM64 khớp 153 input trial và 11 input publication giao nhau. Chỉ trial
helper ARM64 thay đổi trong gói Root đã pin. CP2 dùng cohort R36 ký mới.
[Bằng chứng CP1 R36](../../build/evidence/rl09-vmware-release-proof-20261207/r36-cp1-evidence.tar).

#### CP2 R36 hoàn tất B3

Ngày 09/12/2026, QEMU trên Ubuntu VMware hoàn tất startup, B1, A2 và B3
trên một cohort ký mới. Nhánh quota âm B3 đạt. Nhánh dương xác minh
B1 qua manifest A2, xác minh thu hồi đúng archive A0/B0 trước reserve
và đọc lại số archive 2 → 1 trên từng slot. Cài B3 qua signed install
và activate; slot nguồn và đuôi NOR trùng ảnh trước. Boot B xác nhận
thành công, Root quan sát nhả source, dịch vụ đọc lại dữ liệu và giữ
identity/credential. Kiểm tra offline sau replay tìm thấy một last-good,
receipt của cùng operation và toàn sector NOR khớp effect trong plan.
Terminal bằng 0 và QEMU đã dừng. Các thư mục staging và quota tạm đã được
dọn sau khi niêm phong báo cáo. Giữ các snapshot B1/A2/B3 để truy vết và
dùng cho ca tiếp theo.

Kết quả này hoàn tất checkpoint B3. RL09 còn xác nhận rollback với
receipt/readback và chuỗi A4 → B5, gồm reader, rollover, quota và GC.
[Terminal R36](../../build/evidence/rl09-vmware-release-proof-20261207/r36-cp2-terminal-evidence.tar),
[offline B3](../../build/evidence/rl09-vmware-release-proof-20261207/r36-cp2-b3-offline.tar).

## Nghiệm thu RL09 trên Ubuntu VMware

RL09 hoàn tất ngày 09/12/2026 trên QEMU ARM64, ở phạm vi OTA back-end
trong roadmap. Các ca dương và âm dùng ảnh đã ký, mỗi ca lưu lineage
và báo cáo terminal riêng.

| Tiêu chí | Kết quả CP2 | Bằng chứng |
| --- | --- | --- |
| Xác nhận và nhả slot nguồn | B1 → A2 → B3 → A4 → B5 xác nhận và nhả source. B5 có receipt và last-good của đúng operation, toàn sector NOR khớp effect đã lập plan. Đọc lại dữ liệu và giữ identity/credential. | [B1 cold](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b1-cold.tar), [A2](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-a2-target.tar), [B3](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b3-target.tar), [A4](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-a4-target.tar), [B5](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-target.tar), [B5 offline](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-offline.tar) |
| Rollback | Ba lần boot B1 lỗi dẫn đến fallback tự nhiên về A. Cặp software/profile/data, identity và credential đọc lại đạt. Chỉ một effect xác nhận fallback với receipt khớp plan. Hai raw slot và vùng NOR ngoài boot environment giữ nguyên. | [R43 rollback](../../build/evidence/rl09-vmware-release-proof-20261207/r43-cp2-rollback.tar), [R43 offline](../../build/evidence/rl09-vmware-release-proof-20261207/r43-cp2-rollback-offline.tar) |
| Reader và quota trước job 5 | Ca signed reader v2 trả `retained_reader_floor` trước prepare/reserve. Ca quota chặn reserve từ cặp A4/B3 trước reclaim. State bảo vệ và hai slot được giữ trong cả hai ca. | [R39 reader](../../build/evidence/rl09-vmware-release-proof-20261207/r39-cp2-reader-v2-denied.tar), [R40 quota](../../build/evidence/rl09-vmware-release-proof-20261207/r40-cp2-b5-quota.tar) |
| Rollover, thu hồi và cài job 5 | Với hai reader đủ khả năng, checkpoint v3 giữ B3/A4 và thu hồi đúng B1/A2. Archive mỗi slot giảm từ 2 xuống 1. Registry Manager tăng revision 17 → 19 trước reserve, sau đó cài và activate B5 từ bundle đã ký. | [R42 B5 install](../../build/evidence/rl09-vmware-release-proof-20261207/r42-cp2-b5-install.tar) |
| Cold reopen B5 | Fork mới boot lại B5, đọc kho cấu hình, polling, time và đủ 4 dòng IEC104 theo witness. Cursor 1 và sequence 719. Identity/credential, Root state, hai raw slot và vùng NOR ngoài boot environment giữ nguyên. Effect dispatch bằng 0. | [R44 cold](../../build/evidence/rl09-vmware-release-proof-20261207/r44-cp2-b5-cold.tar), [đối chiếu nguồn và ảnh](../../build/evidence/rl09-vmware-release-proof-20261207/r44-cp2-b5-cold-provenance.tar) |

Native R44 đạt 57/57 kiểm thử. Đọc lại toàn sector sau effect xác nhận
B5 ở 965,556 ms và sau xác nhận fallback ở 950,429 ms, trong deadline
gốc 1.000 ms. Phạm vi dữ liệu gồm config, polling, time, IEC104 archive
và credential của cohort. MQTT outbox nằm ngoài fixture đã chạy. Board,
HIL và ma trận lỗi OTA phát hành thuộc nghiệm thu riêng.
[CP1 R44](../../build/evidence/rl09-vmware-release-proof-20261207/r44-native-cp1.tar).
