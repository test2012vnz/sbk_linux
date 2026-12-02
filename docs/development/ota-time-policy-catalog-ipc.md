# Time-policy catalog IPC

## Trạng thái theo checkpoint

T3A thêm wire/codec/negotiation và transport gates; T3B nối actual TimeOwner
worker/lease; T3C nối managed Manager executable và updater required-time. Ba mốc
có evidence/source riêng bên dưới. T3D đã đạt full Debug và QEMU256MiB hai boot trên
binary có pending-capture fix; source/giới hạn ở cuối tài liệu. Codec/catalog metadata không là
catalog completeness, prepare/pin hoặc quyền cài OTA.

| Contract | Giá trị |
| --- | --- |
| Feature | `manager.config.time-catalog.v1`, opt-in mặc định tắt |
| C++ / proto owner | `CatalogOwner::time_policy = 3` / `TIME_POLICY_CONFIG = 3` |
| Request/reply | GetConfigCatalog/ConfigCatalog tags58/59 hiện có |
| Role | catalog_reader64; time_reader32 chỉ đọc UTC status |
| Message cap | 4096byte toàn envelope như catalog cũ |
| Body | Metadata duy nhất time.json / sbk.config.time / schema1 |
| Binding | time-policy-v1; full ConfigVersion và original producer progress |
| Format | generation metadata2, store metadata2..3 |

Primary1/polling2, payload variant indices và tag/type cũ giữ nguyên. Không có
payload body/credential/seed/actor/trace trong catalog. Unknown enum sau3, wrong
binding/inventory/schema/format/presence, duplicate/unknown nested fields và vượt
budget đều reject. Query expected optional là full CAS; nếu owner time_policy,
expected.binding cũng phải time-policy-v1. Format3 ở store không nâng generation
format hoặc tự chứng minh khả năng rollback.

## Negotiation và quyền

ClientOptions.offer_time_policy_catalog và ServerOptions.enable_time_policy_catalog
mặc định false. Server chỉ select feature khi base catalog service enabled và
peer có role64; chỉ offer tên feature không cấp quyền. Client có thể offer feature
mới riêng, nhưng reader thu thập primary/polling/time phải yêu cầu cả base catalog
và feature mới. Required thiếu thì Hello fail. Server hỗ trợ base catalog mà chưa
bật feature mới không tự được coi là hỗ trợ time-policy.

Client chặn owner3 **trước send** nếu chưa negotiated, trả
CodecError::unsupported_feature không tạo message/header giả. Kết nối đã thương
lượng vẫn dùng được cho request cũ ngay sau local rejection; không reset/backoff
khi chưa gửi. Các lỗi peer/codec/clock thật vẫn giữ reset policy hiện có.

Server kiểm role/feature độc lập Client, trước handler: role không phù hợp nhận
forbidden, role64 chưa chọn feature nhận unsupported_feature. Reply gate theo
ConfigCatalog.owner; time-policy reply không được gửi theo base catalog feature
cũ. Direct authenticated DEALER test bỏ qua Client preflight để kiểm chính boundary
này, handler counter phải bằng0 cho hai rejection.

Không thay ZAP/key/socket policy, role bit, connection/session/queue cap, context
hoặc listener. T3A chưa thay provider/AdmissionLease. Khi T3B nối worker, catalog
phải chỉ phát lúc persisted==applied, giữ timestamp/sequence thật và dừng khi
pending_restart/recovery/stop; không dùng health/cache làm tiến triển nguồn.

## Tương thích descriptor

Manager descriptor cũ1a0bf909677756a768b211365ed7180e463b5fcfeb328a8eebdf0975ccd51c44
được giữ trước generator. Byte-preserving audit loại đúng enum value
CatalogOwner.TIME_POLICY_CONFIG3 từ descriptor mới cho lại bytes/hash cũ; không
chỉ so tên field. Baseline mới
b6357057614927a4857f542b989b751f03ff1698e5d4387f34eff73de92f00a5.
Runtime descriptor9a3d1081325de0383fdf24bacfb047b4cb1c099cd15bd1829af5891d6fbde135
và golden cũ giữ nguyên. Literal query pins field58, enum1/2/3 và reply field59;
archive golden literal tiếp tục kiểm payload cũ.

Older peer không chọn feature mới nên Client không gửi owner3. Raw peer gửi trái
negotiation vẫn bị Server gate; protobuf parser ở peer cũ không cần tự hiểu enum
mới. Chưa kiểm current/fallback signed reader floor từ wire support này; run-config2
và health tuple T2B2 cũng là compatibility requirements riêng.

## Kiểm thử

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-manager-config-tests -j2
"$LINUX_BUILD/tests/sbk-edge-manager-config-tests" \
  --gtest_filter='ManagerConfigCatalog.*:ManagerArchiveCatalog.*'
ctest --test-dir "$LINUX_BUILD" -R '^manager-config-schema-contract$' --no-tests=error --output-on-failure
```

CP0 đầu27/28 đạt; local rejection reset/backoff làm request primary ngay sau đó
thất bại. Giữ failure evidence, sửa Client session handling và không sleep/retry
để làm test xanh. CP0 r2 đạt28/28; sau direct DEALER boundary test đạt29/29. CP1 cuối
**50/50 Debug,50/50 strict ASan/UBSan và29/29 ARM64 user-mode Cortex-A53**, không
skip/failure. Debug/ASan gồm Codec12/Transport9/Catalog19/Archive10; ARM gồm
Catalog19/Archive10. Descriptor gate đạt cả ba build; ARM ELF AArch64 đã kiểm.
Không full P0 suite hoặc TSan mới vì flags/gates chạy trên owner thread hiện có,
không đổi synchronization.

[Evidence](../../build/evidence/ota-u3c3b4-time-wire/verification.json) xác nhận547
source inputs SHA8a8bdb730a27c6d505cf391bee4a78745930f09b100232c512ee6c16f09d95f9,
compile flags/static-library/binary hashes, descriptor audit và pre-fix failure.
Chỉ11 existing source/schema/fixture files thay đổi so với T2B2; Runtime descriptor
nguyên. Mọi build/test/collector terminal/reaped, đã nhả source freeze. Markdown sau
đó không build/test lại.

Tại mốc T3A chưa advertise từ Manager app/actual TimeOwner adapter/required updater, QEMU guest,
HIL hoặc real OTA từ T3A; existing application binaries vẫn có evidence checkpoint
riêng, không gán wire source mới cho binary chưa rebuild. T3B nối owned lease/cancel
và worker capture, T3C reader/app và T3D full native/QEMU256MiB hai Ethernet WAN/LAN
vẫn bắt buộc trước chốt composition. Catalog completeness/install authority vẫn false.

## T3B: adapter với TimeOwner thực

`ConfigCatalogIpcOptions` append optional `time` provider và `authorize_time`
resolver trả shared AdmissionLease; phải cùng có hoặc cùng thiếu. Legacy
primary/polling/fallback/default aggregate giữ nguyên. Provider/generic authorizer/
resolver chỉ chạy trên socket-owner thread, bounded/non-reentrant/không I/O.
Chỉ `lease.valid()` chạy cả worker và socket thread; lease tự sở hữu state và phải
thread-safe/bounded. Adapter không đưa resolver/borrowed context pointer vào worker.

Time source dùng `TimeOwner::inspect_storage` thật qua queue chung của worker,
giữ expected full ConfigVersion, original request deadline, owned stop_token và
admission. Không đọc file hoặc đổi hash/sequence/sample time từ status getter.
TimeOwner clamp capture≤500ms; deadline IPC ngắn hơn vẫn là deadline gốc, không
gia hạn khi poll kết quả. Bootstrap/store/hash/normalized bytes thuộc T1/T2A/T2B;
adapter không enroll/upgrade/reset/save/confirm hoặc tự tạo metadata cho legacy.

Pending cap4 chia sẻ cả primary/polling/time. Time pending chứa weak owner,
original admission, future TimePolicyReply và unique RAII cancellation scope.
Erase/expiry/closed/replacement/denied request stop; move slot khi vector erase
không cancel scope của entry được giữ. Không thêm queue, thread, socket/context
hoặc cap riêng cho time. `closed()` giữ semantics drain/reset như legacy handler;
có thể reuse handler, nhưng TimeOwner.stop là terminal. Source kẹt có thể giữ
queued canceled jobs tới khi worker tiến tiếp, vẫn bị queue cap4/deadline chặn.

Generic authorization và dedicated admission phải qua trước provider/budget.
Original lease kiểm suốt pending/final; final resolver phải tiếp tục cho phép,
generic session còn khớp. Grant mới không làm sống lại result của original lease
đã revoke. Provider instance/lifetime, source phase ready và applied==persisted
phải còn phù hợp trước publish. Final negative checks không dùng status cache làm
progress; sample duy nhất đến từ future worker đã xong.

Sample phải có operation version==metadata version, producer==TimeOwner instance,
applied version==sample version, hardware digest==configured scope; timestamp nằm
giữa received đầu tiên và now. DTO copy metadata immutable và original progress,
không giữ sample pool credit hoặc physical generation pin. Worker pool8 giữ chung
credit với consumer trực tiếp; đầy trả busy, không giữ thêm sample để retry.
active_sha256 là hash raw document, content digest là hash generation; không so hai
loại digest này như cùng một giá trị. UTC quality/generation thay đổi không đổi
policy ConfigVersion và không tự làm storage catalog unverified; UTC health gate
thuộc admission riêng.

| Trạng thái | IPC error |
| --- | --- |
| Known time owner nhưng adapter chưa cấu hình provider/resolver | unsupported_operation sau authorization |
| Provider absent, raw/empty/pending_restart/recovery/stopped | view_unavailable; replacement pending là view_changed |
| Generic/dedicated/original/final admission denied | forbidden |
| Expected version conflict | view_changed |
| Queue/pool đầy | busy |
| Capacity/sequence exhausted | resource_limit |
| Invalid input, request identity/deadline bị thay giữa pending | bad_request |
| Cancel/expiry | deadline_expired |
| Worker result failed/exception | internal hoặc negative source-unavailable nếu lifecycle đã đóng |

Prepare vẫn phải live CAS/revalidate/pin dữ liệu riêng. Metadata đã chụp không là
quyền install, không chứng minh file trên disk không đổi sau lần verify hoặc
current/fallback reader floor. T3B không advertise feature từ executable để tránh
nhận component unit integration là gateway composition đã hoàn tất.

Lệnh component:

```sh
cmake --build "$LINUX_BUILD" --target sbk-edge-time-policy-catalog-ipc-tests sbk-edge-config-catalog-ipc-tests -j2
"$LINUX_BUILD/tests/sbk-edge-time-policy-catalog-ipc-tests"
"$LINUX_BUILD/tests/sbk-edge-config-catalog-ipc-tests"
```

CP0 real worker/store adapter19/19 và legacy10/10 đạt, gồm real Server/Client test
đọc source và UTC-reader required-feature denial. CP1 r1: Debug/ASan18/19 vì test
deadline được tạo trước khi block worker, ARM19+10 đạt; Clang19 compile fail ở
nodiscard factory calls trong EXPECT_THROW. Đã sửa fixture tạo ctx sau gate, barrier
bằng inspect không I/O, test final deadline chờ đúng deadline+1ms và bắt buộc callback
thực sự chạy; không nới production cap/TTL, không bỏ Werror/assertion. R1 được giữ
riêng, không nhận là checkpoint hoàn tất.

CP1 cuối đạt **19/19 time bridge +10/10 legacy bridge mỗi Debug, strict ASan/UBSan,
Clang19 TSan và ARM64 user-mode Cortex-A53**, không skip/failure. ARM ELF AArch64
đã kiểm; Manager/Runtime descriptor khớp nguyên T3A ở cả bốn build. Đây gồm worker,
FileConfigStore và transport thật trong component test, chưa là executable gateway.

[Verification](../../build/evidence/ota-u3c3b4-time-bridge/verification.json) xác nhận
548 source inputs SHA `c69fade9d92b77b9e0053010b743d77765712f2191ef784dfc6cabb489ae74a2`,
compile flags/library/binary hashes, r1 failures và delta4 files changed/1 added so
với T3A. Collector đầu tham chiếu nhầm tên test và dừng trước ghi verification;
đã sửa đúng tên test thực và chạy lại collector, không build/test lại. Mọi job cuối
đã terminal/reaped, nhả source freeze; Markdown không làm phát sinh matrix mới.

Tại mốc T3B, T3C còn nối managed Manager executable/typed updater required-time trên cùng
Client/original deadline500ms; T3D còn full native và QEMU256MiB hai Ethernet WAN/LAN.
Chưa có evidence guest mới, reader floor, physical pin, prepare hoặc install
authority từ T3B; catalog completeness vẫn chưa được công bố.

## T3C: executable và required reader

Manager development composition chỉ khi `catalog_ipc` và managed `time_store`
outer run-config2 mới nối T3B provider/owned lease và enable negotiated feature.
Provider giữ đúng TimeOwner; generic auth và dedicated LAB grant chỉ principal
catalog/role64. Lease là immutable trusted local grant dùng chung cho worker,
không là production identity/revocation design. Raw outer1 giữ UTC feature/role32,
không advertise time-policy metadata; managed empty vẫn negotiate nhưng capture
trả unavailable. Không cấp filesystem read/write time-store cho updater/Connector.

`ManagerCatalogClient` có named `CatalogRequirements{archive,time_policy}` và
overload bool archive cũ delegating. `ManagerConfigCatalog.owners` vẫn đúng hai
phần tử primary/polling, append optional `time_policy`. Reader bật required feature
trong Hello; thiếu feature không đọc trước primary rồi trả success cục bộ. Khi
required time, thứ tự là primary/polling/time/archive nếu có archive. Một Client/
socket và deadline min(caller,now+500ms) duy nhất cho cả capture, không reset TTL
theo source hoặc retry partial. Các nguồn bind cùng Manager instance/boot/clock/
hardware; time producer sequence phải tiến, sampled_ns không lùi khi producer giữ.
New producer được reset sequence, metadata version vẫn là persisted/applied binding.
High-water tồn tại cho lifetime client và không là published metadata cache.

Final validity là min(original deadline,earliest config/time sample+500ms,archive
original valid_until nếu có). Bất kỳ required source thiếu/expired/unsupported/
pending/unverified/progress sai đều trả failure và không có catalog. UTC validity
vẫn là health/admission gate riêng, không tự cấp hoặc chặn storage metadata.
Catalog này chưa coverage mọi store/target/reader floor, `catalog_complete` và
`install_authority` vẫn false; prepare cần live CAS/pins/admission riêng.

```sh
sbk-edge-update-lab --development-catalog ENDPOINT KEYDIR HARDWARE --require-time-policy
sbk-edge-update-lab --development-catalog-archive ENDPOINT KEYDIR HARDWARE --require-time-policy
```

CLI cũ giữ nguyên. Report thêm boolean `requires_time_policy`; ready capture có
`time_policy` metadata cùng shape config owner nhưng tên owner `time_policy`,
ở ngoài `owners` array2. `config_owners_only` true chỉ khi không required time/archive.
Failure không phát `owners`, `time_policy`, `archive` hoặc document bodies. Shared
native/QEMU CatalogClient helper opt-in defaultfalse và kiểm typed field/window;
chưa nhận guest required-time đã chạy chỉ vì có helper.

CP0 r1 reader22/23: fixture mong typed progress nhưng sample trước request đã bị
wire correlation chặn đúng; test cũng nhầm immediate recovery không có reconnect
backoff. Chỉ sửa assertions: kiểm sequence recovery trước malformed sample, sau
đó bắt unavailable/no catalog; không sleep/retry hoặc nới wire gate/deadline.
Production source không đổi sau r1, logs/manifest cũ được giữ riêng.

CP1 cuối **23/23 reader mỗi Debug, strict ASan/UBSan, Clang19 TSan và ARM64
user-mode Cortex-A53**; **12/12 managed time-policy +4/4 legacy catalog +4/4 archive
process mỗi Debug và ASan** đạt, không skip/failure. Actual Manager/updater có UID
riêng/cap rỗng/NNP; managed process kiểm save pending/reconcile/crash restart/source
progress, SIGSTOP/missing/UTC role/raw legacy denial. All-four-source success và
deadline được kiểm bằng real transport/unit fixtures; actual Connector archive
process vẫn raw time legacy, chưa actual all-four gateway composition. ELF AArch64
ba binaries và descriptor T3A cả bốn build giữ nguyên.

[Verification](../../build/evidence/ota-u3c3b4-time-reader/verification.json) xác nhận
548 inputs SHA `34a3f58f3c2ff9724cc19fa16ce3892edb049913bde6ce55e07fe4eb6154eab8`,
delta9 changed/no added/removed so T3B, source trước/sau, compile flags/libs/binaries
và r1 chỉ đổi test. Mọi build/test/collector terminal/reaped, đã nhả freeze;
Markdown sau đó không test lại. Chưa mới full matrix/package/QEMU guest/HIL/real A/B
hoặc hosted CI. T3D shared gateway required-time/reboot/permission/memory còn mở;
completeness/actual target/read floors/pins/prepare/job/U3D vẫn chưa hoàn tất.

## T3D: composition native và guest

Shared gateway `exercise_update` opt-in required-time khi deployment có
`time_policy_store`. Updater yêu cầu primary/polling/time/archive qua cùng Client
và deadline gốc≤500ms; report giữ config owners2 và time metadata riêng. Harness
đối chiếu full ConfigVersion và producer với private Manager applied status,
persisted==applied/phase ready; so content digest/formats/inventory với generation
manifest thực, raw time.json SHA với document record và active_sha256. Hai loại
digest không bị coi như cùng giá trị. Root test oracle chỉ đọc file để kiểm chứng;
updater UID21005 vẫn chỉ nhận metadata qua IPC, không đọc body hoặc giữ physical pin.

Khi Manager SIGSTOP, capture phải fail; sau tiếp tục, config/time metadata giữ
persisted tuple và time producer giữ/sequence tiến. Reference persisted time
metadata được lưu cùng test receipt; boot hai phải cùng version/content/formats/
documents, producer khác. Existing reset/restart/time-health/IEC104 archive branch
checks vẫn giữ. Report `time_policy_verified` chỉ mô tả oracle của bài thử; không
thành signed target/reader floor/prepare hoặc quyền install. Reference không tạo
production authority và metadata trong cuối report không là live admission.

Permission probes thêm updater đọc store.json và tạo file trong time-store đều
phải bị từ chối, ngoài năm catalog/archive probes cũ; tổng bảy trong OTA managed
composition. Các counters provisioning/runtime/Connector denial giữ riêng. Runner
hai boot kiểm exact count, time binding/inventory/formats/persisted tuple và producer.
Không thay message500ms, worker interval/caps, RAM256MiB/hai NIC hoặc watchdog540s.

Wiring ban đầu T3D chỉ shared harness/runner assertions, không đổi C++/schema;
reader/bridge sanitizer T3B/T3C được giữ theo source/artifact audit. Đợt phát hiện
pending-capture sau đó sửa production worker header và chạy lại các checks liên
quan, xem final checkpoint bên dưới. Pending/save/reconcile được kiểm ở
actual process12 T3C; không tự ghi guest đã chạy fault đó.

T3D native CP0 gateway1/1 đạt105,85s (CTest106,93s). Full Debug terminal đạt
**1277 pass/1 optional vpn-credential-store-process skip/0 failure trên1278**,
448,25s. Native source548 SHA f522f06dac239fa68e8dbc279dc113f2b5c9ebb7080ba18b40b87141803ff844.
QEMU r1 fail sau factory_reset_again vì package thiếu gateway_ota_health (import
dependency của gateway_update từ T2B2). Giữ r1 log/serial/manifest/command/artifact
hashes; đây là lỗi đóng gói thực, không timeout/RAM hoặc TimeOwner failure.

Sau full Debug terminal mới sửa runner OTA install dependency, stage-only import
smoke (không dùng module ngoài staged directory) và checksum module. Không đổi
production binary/TTL/RAM/watchdog. [Reuse audit](../../build/evidence/ota-u3c3b4-time-gateway/runner-reuse-audit.json)
xác nhận chỉ runner thay đổi, tám binary hashes nguyên và1278 native test commands
không chạy ARM guest script. Dùng lại full native/T3C focused evidence đúng phạm vi,
không chạy full matrix lần nữa. Guest r2 source548 SHA
d31031854a0b463feac9dcbbae0d0b388a7e8f6c920c85456ce7aed64a9f4ec7 đang freeze;
QEMU r2 ở thư mục mới đang kiểm, chưa nghiệm thu hai boot.

R2 sau đó đã terminal/reaped exit1: smoke import đạt, đến OTA time recovery thì
Manager/Runtime khỏe và time valid nhưng Connector archive_ready=false, health
gate chặn đúng; chưa có boot2. Source archive health hiện lấy cumulative faults;
chưa có counters đủ để kết luận quota/mailbox/I/O hoặc thay policy. Không nhận
failure này là chỉ cần tăng timeout hoặc bỏ archive health gate.

Đã thêm diagnostic bounded archive counters quanh catalog/Manager resume/Connector
resume/time-invalid/time-recovery, giữ nguyên production binary/caps/timing. R3
source548 SHA7517e91591e17b2d06a7a646cd06410adb7dc8701602a2981480c61eb6d1c94b
đang freeze cho QEMU chẩn đoán; [audit](../../build/evidence/ota-u3c3b4-time-gateway/diagnostic-reuse-audit.json)
giữ r2 logs/source manifest và tám binary hashes, chỉ gateway_update.py thay để
đọc counters. Đây chưa là fix hoặc guest acceptance. Full native1277/1skip vẫn
thuộc snapshot native trước diagnostics, [native-only evidence](../../build/evidence/ota-u3c3b4-time-gateway/native-verification.json)
không nhận source r3 là full native mới đã chạy.

R3 cuối cùng đạt hai boot/19pha trên source diagnostic7517e915…, được lưu riêng
ở [observation](../../build/evidence/ota-u3c3b4-time-gateway/r3-verification.json),
không là bằng chứng logging đã sửa r2. Rà nguồn và regression worker tiếp theo
chứng minh lỗi pending telemetry sample có thể bị ghi đè khi worker stall; guard
backpressure đã thêm và component11+bridge12 mỗi Debug/ASan-UBSan/TSan/ARM-user đạt.
Native gateway source mới đạt riêng102,07s. [Contract và red/fix](ota-archive-capture.md#pending-telemetry-capture-và-backpressure)
giữ nguyên health/quota/cadence/retention/TTL/RAM; R2 exact cause chưa quy chắc cho
mailbox vì r2 không có counters. Full Debug và QEMU r4 mới đang chạy trên
source548 SHAcdbd8d5020322088569c9de415a8351799b180ca6e19992921445c38e1cf0e9b;
chưa lấy observation r3 hoặc native full trước guard làm current composition pass.

## Chốt composition T3D sau backpressure fix

Các build/test/collector đã terminal/reaped, nhả source freeze. Current source548
SHA `cdbd8d5020322088569c9de415a8351799b180ca6e19992921445c38e1cf0e9b` có
guard pending mailbox và deterministic durable-sample regression; source delta
so R3 chỉ worker header/test. Full Debug **1278 pass/1 optional VPN credential
process skip/0 fail trên1279**,412,36s, inventory đối chiếu đủ tên test gồm regression
mới. CP1 worker11+bridge12 mỗi Debug/strict ASan-UBSan/Clang19 TSan/ARM-user đạt;
ba Connector CTest mỗi Debug/ASan và native gateway1/1 source mới đạt riêng.

QEMU r4 **hai boot/19pha, Cortex-A53/RAM256MiB/hai Ethernet WAN/LAN** đạt trên
artifacts rebuild. Bốn nguồn primary/polling/time/archive thật, applied tuple và
persisted version/content/schema/format giữ qua reboot, producer/Manager/boot mới;
Manager/Connector SIGSTOP không renew source, time invalid chặn trial và phục hồi
đạt với mọi archive observation fault0/quota=false. Bảy catalog permission denials
cộng hai provisioning time-store read denials mỗi boot; actual service UID/caps/NNP
và source/profile/package/dependency hashes được kiểm. File-model receipt/lost ACK
qua reboot vẫn không là boot A/B hoặc mark-good thật.

Min sampled MemAvailable **96284KiB (~94,0MiB)**. Max sampled PSS KiB:

| Process | PSS KiB |
| --- | ---: |
| Manager | 8145 |
| Runtime | 7226 |
| Connector | 8166 |
| Supervisor lab | 14279 |
| Updater file model | 2683 |
| Updater catalog | 4864 |

Các max không đồng thời; không là reservation, board guarantee hoặc workload
production đầy đủ. [Final evidence](../../build/evidence/ota-u3c3b4-archive-backpressure/verification.json)
xác nhận compile/sanitizer flags, descriptors nguyên, red/fix proof, full inventory,
284 existing QEMU input rows+87 package rows,18 exported files không private keys;
20 cleaned scratch paths tách riêng. Không test lại sau Markdown.

R1 missing dependency đã sửa bằng package/import smoke/hash. R2 không đủ counter
để quy chắc nguyên nhân; R3 logging-only observation giữ riêng và không là fix.
Pending-sample overwrite có proof độc lập và đã sửa/kiểm trên R4; không tuyên bố
mọi lỗi concurrency đã hết. T3D đạt composition CP2 theo phạm vi trên; whole catalog
completeness/current-fallback signed target/reader floors/retention authority/pins/
maintenance/prepare/signature/job/U3D inactive install/trial/rollback vẫn mở. Không
board/HIL/tunnel hoặc commit/push/hosted CI mới.
