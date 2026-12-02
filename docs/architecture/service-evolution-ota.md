# Thiết kế mở rộng service và OTA

Ngày 24/11/2026. Yêu cầu: bổ sung tính năng qua OTA thường xuyên, giữ giao tiếp giữa service và đường rollback hợp lệ. [B codec/pure negotiation](../development/ipc-codec.md) đã được duyệt/đạt [CP1](../releases/g0.3.2b-codec-native.md). Session/process negotiation, migration, updater và image pipeline còn thiết kế; source G0.3.3/OTA cần duyệt đúng phạm vi.

## 1 Ranh giới module

Mỗi service sở hữu nghiệp vụ và contract riêng: Runtime sở hữu thiết bị/điều khiển, Manager sở hữu cấu hình persistent, Connector sở hữu northbound, net-agent sở hữu policy mạng, update-agent điều phối UpdateBackend. Module mới thêm vào đúng owner; đọc trạng thái không cấp quyền mở bus, ghi config, thay route hoặc ghi slot.

Tách common header/error conventions khỏi payload nghiệp vụ. Schema Runtime không import schema Manager/net-agent/updater; các schema nghiệp vụ chỉ import common và value type cần dùng. Không dựng một global oneof chứa mọi operation của mọi service. Chỉ tạo file/message/handler khi triển khai chức năng có phạm vi duyệt, không tạo endpoint trống cho tính năng tương lai.

G0.3.2B tạo phần common và Runtime read v1 trước; package dự kiến `sbk.edge.ipc.common.v1` và `sbk.edge.ipc.runtime_read.v1`. Envelope của từng contract ghép common header với oneof payload riêng. DTO/adapter map sang domain bằng code tường minh; public domain không include generated Protobuf hoặc ZeroMQ. Generated code nằm trong build directory. Chưa hứa ABI plugin C++ hoặc hot-load shared object; module nghiệp vụ được build và phân phối trong release đã ký.

## 2 Các loại phiên bản độc lập

| Phiên bản hoặc định danh | Dùng để quyết định |
| --- | --- |
| Release/build ID và digest | Bộ binary/artifact cụ thể, truy vết và cặp upgrade/rollback |
| Service implementation version | Diagnostic và release inventory; không tự quyết wire compatibility |
| IPC contract major/minor theo family | Schema/semantics giữa hai process; bước đầu Runtime read 1.0 |
| Feature ID và version semantics | Tính năng có thể dùng trong contract đã thương lượng |
| Config/data schema read/write ranges | Binary nào đọc/ghi được dữ liệu persistent nào |
| Hardware-profile schema/capability | Board/tài nguyên có được driver và release hỗ trợ |
| Target ABI/layout và security version | Cài đúng platform; policy chống downgrade và recovery |

Không so chuỗi version sản phẩm để suy ra wire, khả năng rollback hoặc quyền truy cập. Runtime epoch, generation, status revision và stream sequence tiếp tục là identity/cursor dữ liệu, không là phiên bản firmware.

Protobuf C++ yêu cầu generated code và runtime khớp đúng version; upstream không bảo đảm ABI giữa các release. Vì vậy từng binary đóng gói dependency khớp pin; nếu dùng shared runtime thì toàn bộ tập binary phụ thuộc phải đi cùng transaction release. Hai process có thể dùng runtime khác nhau chỉ khi wire contract và compatibility matrix cho phép, không trao C++ object qua IPC. [Bảo đảm runtime upstream](https://protobuf.dev/support/cross-version-runtime-guarantee/#c-and-rust-specific-guarantees).

## 3 Tiến hóa schema

| Thay đổi | Quy tắc dự án |
| --- | --- |
| Thêm trường mô tả optional | Giữ tag cũ; tăng minor khi công bố, định nghĩa hành vi khi absent; peer cũ vẫn phải hiểu đúng nghiệp vụ |
| Thêm operation hoặc payload oneof | Tag mới, feature riêng, chỉ gửi sau khi peer đã chọn feature; không gửi body lạ rồi trông chờ bỏ qua |
| Xóa trường | Deprecate qua cửa sổ hỗ trợ; khi xóa reserve cả tag/name, không tái sử dụng |
| Đổi type/đơn vị/dấu/ý nghĩa/default bắt buộc | Major mới hoặc trường/operation mới có nghĩa riêng và migration tường minh |
| Thêm enum | Đánh giá semantic compatibility; không xem unknown thành GOOD/success hoặc tự map sang enum gần nhất |
| Thêm required resource kind | Peer cũ không biểu diễn được full snapshot thì incompatible; không cắt resource để giữ kết nối |

Binary Protobuf có thể đọc field mới nhưng ứng dụng vẫn có thể hiểu sai. Giữ explicit presence, semantic validation, size/depth/count caps trước khi công bố dữ liệu usable; numeric zero không thay cho missing. Unknown optional field được parse/skip trong budget; domain DTO chỉ lấy field đã biết. Không dùng JSON trung gian để hứa giữ toàn bộ unknown field, không chuyển raw unknown data vào lệnh nghiệp vụ. [Proto3 evolution](https://protobuf.dev/programming-guides/proto3/#updating), [field presence](https://protobuf.dev/programming-guides/field_presence/).

Wire v1 không dùng `Any`, arbitrary JSON/key-value extension hoặc message type URL do peer đưa để chạy handler tùy ý. Feature mới thêm schema/validator/handler và quyền riêng; khả năng mở rộng không bỏ closed-set validation của dữ liệu an toàn.

## 4 Hello và capability negotiation

G0.3.2B phải biểu diễn và kiểm bằng hàm thuần; bind session/role/endpoint thực thuộc G0.3.3–4. Hello bootstrap dùng schema nền v1.0 cố định của family v1. Tag và quy ước bootstrap được giữ xuyên các minor; không cần biết schema mới để báo không tương thích. Major khác dùng endpoint/adapter được bootstrap cho phép riêng, không thử đoán parser trên cùng message.

Client gửi supported minor range, `supported_features`, `required_features` và frame limits cục bộ. Server chọn minor cao nhất nằm trong giao hai range và trong policy local, rồi chọn feature thuộc giao hai phía, đúng minor và được policy local cho phép. Từng frame limit chọn minimum hai offer; client kiểm reply không lớn hơn limits đã đề nghị. Required feature của một phía thiếu ở kết quả làm Hello thất bại với UNSUPPORTED_FEATURE; không tạo session thành công một phần. Required feature phía server đến từ trusted service/deployment policy. G0.3 không dùng payload để hạ clock mode hoặc auth policy.

Feature ID là ASCII tối đa 64 byte với semantics ổn định. Baseline wire G0.3 hiện có `snapshot.full`, `service_status.read`, `status.subscribe`; R1 thống nhất public helper theo các ID này trước release đầu, không nhận prefix `runtime.` làm alias. Mỗi danh sách supported/required/selected tối đa 32 ID, không duplicate; toàn bộ Hello vẫn trong trần request 4 KiB/reply tương ứng. Required ID phải nằm trong supported của bên yêu cầu. Unknown optional ID không được chọn; unknown required ID làm thất bại. Catalog local gắn feature với minimum minor, message/payload, privilege và limits; ý nghĩa thay đổi dùng ID mới, không diễn giải lại ID đã phát hành.

Reply khai báo minor/feature đã chọn, feed profile/version, limits hiệu lực, server instance và build ID phục vụ diagnostic. Build ID có giới hạn 64 byte, không raw path/toolchain/secret và không là credential. Effective payload limit không vượt cap cục bộ của bên nào; nếu full snapshot không vừa thì RESOURCE_LIMIT, không truncate. Peer không được tăng queue budget hoặc nới heartbeat/stale/auth policy qua Hello.

Capability hỗ trợ khác quyền truy cập: backend vẫn kiểm principal/role theo trusted policy cho từng operation, kể cả feature đã thương lượng. Các field “role”, “enabled”, “actor” tự khai không cấp quyền. Unsupported operation/unknown payload bị từ chối, không chạy handler gần giống hoặc fallback plaintext.

Sau reconnect, IPC reset, đổi server instance hoặc policy/key maintenance, bỏ negotiation/pending/cursor cũ và thực hiện Hello/bootstrap mới trong deadline. Không kéo dài request deadline hoặc replay lệnh control qua update/reboot. Contract tương lai cho control phải có arbitration/idempotency riêng; metadata chung không tự cung cấp các bảo đảm đó.

## 5 Phiên bản feed PUB/SUB

Một PUB feed phát cùng bytes cho mọi subscriber. Không thể encode minor/feature riêng cho mỗi consumer trên cùng feed cache. G0.3 giữ **base status feed wire 1.0**, prefix `sbk.runtime.status.v1` + NUL, chỉ baseline semantics; Hello khai báo rõ profile này. RPC dùng minor đã chọn cho session; validator event dùng version feed đã chọn, không mặc định bằng RPC minor.

Consumer có thể chỉ dùng base feed nếu compiled support và required feature đều được đáp ứng. Thêm field/operation riêng RPC không ép tăng version của base feed. Snapshot base vẫn đầy đủ theo contract, giữ nguyên kind/ID/đơn vị/quality/age và epoch/generation/cursor; không bỏ resource hoặc đổi unknown thành healthy để làm vừa peer cũ.

Khi cần feed semantics mới, chọn kế hoạch riêng: giữ base profile và mở feed/topic version mới với encoder/cache riêng trong ngân sách, hoặc migration major có maintenance. Hello chỉ chọn từ feed catalog do local bootstrap tin cậy cho phép; endpoint/topic từ peer không được tự dùng làm đường kết nối. Cùng domain logical sample có projection tương đương phải giữ known semantics; projection khác semantics dùng stream identity/profile riêng và consumer bootstrap lại. Mỗi cache/copy vẫn tính vào ledger 2 MiB, không tự tăng cap khi thêm version.

Chưa có dual-feed implementation hoặc extra cache trong scope B. Thay đổi framing feed cần kiểm integration/subscriber cũ và OTA matrix trước phát hành.

## 6 Cửa sổ hỗ trợ và release matrix

Mục tiêu mỗi candidate N hỗ trợ giao tiếp hai chiều với **release confirmed liền trước trong cùng dòng hỗ trợ**, nếu contract/capability và config admission cho phép. Ghi chính xác release ID/digest và tổ hợp service trong matrix; không dùng “N−1” thay cho bằng chứng và không hứa tương thích mọi phiên bản cũ. Trước release đầu tiên, fixture minor cũ/mới chỉ là test thiết kế, chưa là fleet compatibility result.

Kiểm cả client cũ → server mới và client mới → server cũ, cùng các feature required/optional và feed profile. Release chứa semantics/resource mới mà peer cũ không hiểu phải chặn tổ hợp đó hoặc nâng cả nhóm phụ thuộc trong một transaction. Major mới cần release chuyển tiếp/adapter đã kiểm hoặc maintenance upgrade toàn nhóm. Không duy trì adapter vô thời hạn; release notes ghi version bị loại và đường nâng cấp bắt buộc.

Nâng từ release rất cũ cần chuỗi bridge release/migration đã ký nếu không có đường trực tiếp được test. Policy security version có thể cấm một đường downgrade; không bỏ signature/admission để đi tắt. Diagnostic phân biệt protocol mismatch, unsupported feature và data schema incompatibility.

## 7 Đơn vị cập nhật

Mặc định sản phẩm đầu tiên cập nhật **bộ release nhất quán bằng rootfs A/B** theo [production build plan](../development/production-build-plan.md). Cùng release có inventory binary/library/profile và contract requirements; inactive slot được chuẩn bị trước activation. Tách service giúp phát triển độc lập, không tự tạo bảo đảm rolling update không gián đoạn.

Ứng dụng và profile dữ liệu có thể có nhịp phát hành khác hệ điều hành. App-only update là hướng mở rộng sau, cần transaction cho cả nhóm binary/dependency, activation nguyên tử có recovery, restart theo dependency graph, health và rollback software/config/data. Không ghi đè từng binary/shared library đang chạy. Thay hardware topology/owner hoặc chức năng điều khiển dùng maintenance gate; không mở hai Runtime để “rolling” cùng một RS485 bus.

Giảm tải cho OTA thường xuyên theo thứ tự: bỏ dependency không cần khỏi app, xác định nhóm thành phần đổi, cache/download tiếp được trong quota và ngân sách ghi storage, rồi đánh giá adaptive/delta download theo backend/target. Tối ưu truyền tải không đổi xác minh image cuối và quy trình trial/rollback. Không chọn container hay plugin loader như điều kiện bắt buộc cho modularity.

## 8 Manifest tương thích đã ký

Release manifest đã có [schema/parser và metadata compatibility U3A](../development/ota-release-manifest.md), cùng [RAUC bundle spike U3B](../development/ota-rauc-bundle-spike.md) ràng buộc product digest trong signed meta. Bảng dưới vẫn là contract tổng; actual owner catalog/VerifiedBundle admission/install chưa triển khai. Metadata ngoài RAUC chỉ được tin khi được chữ ký bao phủ hoặc digest của nó nằm trong nội dung đã ký. Gateway không giữ signing private key release.

| Nhóm | Metadata cần kiểm trước activation |
| --- | --- |
| Provenance | Manifest format version, release/build ID, component versions/hashes, dependency/SBOM digest |
| Platform | Update-compatible class, ABI/libc/instruction baseline, kernel capabilities, layout/slot/bootloader constraints |
| Hardware | Profile schema và capability/driver requirements; số cổng vẫn lấy từ profile, không đóng cứng model trong business logic |
| Service graph | Contract family/major/minor mà mỗi service provide/require, required features/feed profiles và activation group |
| Persistent state | Từng owner, read/write schema range, migration ID/from/to, data binding policy và rollback mode |
| Recovery/security | Allowed source releases/bridge path, rollback target, signing trust/security version, recovery policy |
| Trial health | Required services/capabilities, startup deadline, probation window, offline/degraded policy và bounded retry |

update-agent/UpdateBackend xác minh artifact/platform, tính compatibility của tập service sau activation và yêu cầu owner kiểm dữ liệu. Không dựa vào filename/SemVer hoặc `compatible` chung để bỏ qua schema/IPC dependency. Signature đúng không đồng nghĩa candidate phù hợp board/cấu hình đang chạy.

Manifest fleet khai báo policy/schema/migration, không chứa site config, secret hoặc ID generation cụ thể của từng gateway. Prepare trên thiết bị tạo trusted journal bind job/release/slot với actual config revision và data generation qua owner. Admission tính cả committed config/capability phần cứng tại thiết bị; một version range hợp lệ không thay thế việc kiểm release mới và rollback target còn biểu diễn được topology/control policy đang dùng.

## 9 Migration và rollback dữ liệu

Manager giữ quyền ghi config và migration config; owner của database/outbox khác giữ migration tương ứng. update-agent điều phối maintenance/prepare/health, không tự sửa các persistent store của service khác. Trước triển khai phải có contract phối hợp và journal/recovery, không gọi shell tùy ý từ manifest do API đưa vào.

Phân loại dữ liệu: config/site/hardware-profile revisions; telemetry/outbox có retention; credential/trust material được provision riêng. Không serialize queue/pointer/lease/control request đang chạy thành state để replay sau boot. Không rollback counter chống replay, trust revocation hoặc security state bằng cách chép nguyên snapshot cũ; mỗi loại có owner/policy riêng.

Ưu tiên migration additive: bản mới đọc schema cũ, thêm trường/bảng trong khi bản rollback vẫn đọc/ghi được. Khi chưa thể đảm bảo điều đó, tạo generation dữ liệu mới cách ly, giữ generation cũ có checksum và bind rõ release/slot → generation. Thiếu dung lượng hoặc không giữ được cặp rollback hợp lệ thì chặn install; không migration destructive trên dữ liệu chung rồi hy vọng rootfs A/B sửa lại được.

Trial giữ config write API ở maintenance/read-only. Prepare quiesce đúng owner, checkpoint/đóng transaction và tạo snapshot nhất quán; database đang có WAL cần cơ chế snapshot của engine, không copy file sống tùy ý. Journal và data binding phải recover được sau power cut tại mỗi phase. Owner thực hiện migration có ID, có thể resume/reconcile, không chạy chồng hai migration. Candidate mở data generation đã chuẩn bị, không tự mở schema mới bằng default rỗng khi admission fail.

Sau confirm cũng chưa mặc định xóa dữ liệu rollback. Manifest phải khai báo rollback sau confirm: shared-compatible schema, reverse migration đã kiểm, hoặc generation riêng cùng policy reconcile dữ liệu mới; restore generation cũ phải ghi rõ revision/data có thể mất và có được chấp nhận hay không. Với config/control-relevant state, chỉ bật lại write API khi đã có đường rollback không âm thầm mất thay đổi; nếu chưa có thì giữ maintenance. Credential/key rotation phải giữ đường verify/boot của candidate và recovery theo policy, không xóa key cũ chỉ vì HTTP download hoàn tất.

Các yêu cầu trên là trách nhiệm ứng dụng: RAUC cung cấp slot/update và hooks, không tự quyết migration nghiệp vụ. [RAUC data migration](https://rauc.readthedocs.io/en/latest/advanced.html#application-data-migration).

## 10 Flow OTA

```mermaid
flowchart TD
    A[Nhận job và tải candidate trong quota] --> B[Xác minh chữ ký hash platform và service compatibility]
    B --> C[Maintenance và prepare dữ liệu qua owner]
    C --> D[Ghi inactive slot và journal binding]
    D --> E[Activate trial và boot bộ service candidate]
    E --> F[Hello capabilities schema và local health]
    F --> G{Đạt health trong probation?}
    G -- Có --> H[Confirm và công bố active release]
    G -- Không --> I[Rollback software cùng data binding hoặc recovery]
    H --> J[Mở lại write theo rollback policy và dọn retention]
```

Mọi phase có deadline, trạng thái persistent và recovery action. Không dùng lệnh config/control cũ để “tiếp tục” sau reboot. Tại lỗi prepare, release cũ chỉ resume khi owner xác nhận state còn nhất quán; lỗi install không làm active slot/data trỏ sang candidate chưa đủ. Lỗi boot/data/negotiation không lặp vô hạn: boot trial count hữu hạn, rollback đúng pair hoặc vào authenticated recovery.

Health confirmation cần required service graph, schema admission, IPC negotiation/cursor mới, required local I/O progress và watchdog/storage health theo target. Bind socket, process alive hoặc hardware snapshot lab simulated không đủ để confirm production. WAN/Cloud đang offline không tự làm boot fail nếu deployment cho phép local operation; IPsec-required flow vẫn fail closed. Critical control/OTA operation mới phải có capability, role và admission riêng.

Bootloader/UpdateBackend phải thực hiện trial/fallback thật; install thành công chưa là boot thành công. [RAUC boot confirmation](https://rauc.readthedocs.io/en/latest/basic.html#boot-confirmation-and-fallback). Chỉ nâng minimum security version sau khi đã có confirmed image và recovery còn hợp lệ theo board policy; fuse/provision vẫn cần kế hoạch và HIL riêng.

### 10.1 Phát hành theo đợt

Phân phối cùng artifact đã ký qua lab/target pilot, nhóm canary nhỏ rồi mở rộng theo cohort. Release policy đặt tiêu chí dừng rollout khi có crash loop, IPC/schema mismatch, lỗi required I/O hoặc boot rollback vượt ngưỡng đã chốt cho công trình; không đẩy đồng loạt fleet ngay khi CI pass. Cloud theo dõi tiến độ/audit nhưng gateway tự quyết trial health theo local policy khi mất WAN; cohort pause không đồng nghĩa replay hoặc hủy tùy tiện transaction đang ghi slot.

Tách deploy binary khỏi enable feature: bản mới có thể được cài trong khi tính năng mới còn disabled ở committed config. Chỉ enable sau khi hardware/capability, toàn bộ required service, quyền và migration/rollback đều đạt; flag không được vô hiệu validation/fail-safe. Nếu enable làm thay control topology, vẫn cần maintenance và phê duyệt công trình theo contract tương lai. Rollout metadata ghi target cohort/release/job, bounded retry/backoff+jitter và download/storage budget để tránh nhiều gateway 4G tải lại đồng thời.

## 11 Tính năng mới đi từ thiết kế đến OTA

Ví dụ thêm CAN: tạo adapter/capability và hardware-profile schema được version, thêm representation resource nếu cần, đánh giá enum/full-snapshot compatibility của consumer, cập nhật manifest requirements và matrix, rồi mới build/ký OTA. Hardware config chọn từ capability có thật; không biến một config field thành driver đã cài sẵn.

Ví dụ thêm northbound connector: giữ Runtime owner và canonical Point mapping, thêm consumer contract/profile/role tối thiểu, khai báo required Runtime feature trong release. Nếu không cần đổi Runtime semantics, không ép mọi contract tăng major. API/backend chỉ bật tính năng sau khi binary, hardware, committed config, license/policy nếu có và quyền người gọi cùng đáp ứng; GUI thấy version mới chưa đủ để bật chức năng ghi.

## 12 Checkpoint và việc cần đưa vào B

| Gate | Thời điểm | Kiểm cần có |
| --- | --- | --- |
| E01 | B, CP0/CP1 | Missing vs explicit zero, field optional mới, reserve tag/name và unknown enum/body không thành success |
| E02 | B, CP1 | Minor ranges, required/optional feature, duplicate/unknown/over-limit ID, limits nhỏ hơn full snapshot |
| E03 | B pure model; G0.3.3–4 integration | Client cũ/server mới và chiều ngược lại; RPC minor khác base feed 1.0; feature mới không lọt feed cũ |
| E04 | G0.3.3–4, CP1/CP2 | Reconnect/reset bỏ negotiation/cursor cũ; role không lấy từ capability tự khai; auth lifecycle giữ invariant |
| E05 | Release/OTA component | Manifest sai ABI/layout/required contract/schema/security policy bị chặn trước activation |
| E06 | Migration component và QEMU | Nâng/rollback trên dữ liệu thật đại diện, storage đầy, snapshot/WAL consistency, mất điện ở mỗi phase, resume không double migration |
| E07 | Target/HIL | Trial watchdog, required I/O, boot attempt/fallback và software/data pair đúng; không confirm từ mock/online-only check |
| E08 | Mỗi release candidate | Exact old/new component matrix, upgrade/rollback từ nguồn được hỗ trợ và evidence/artifact hashes |

B đã tạo common/runtime read schema, DTO/codec/semantic validators và fixture thuần; không tạo OTA job API/updater. CP1 codec/sanitizer và phạm vi coverage ở [report B](../releases/g0.3.2b-codec-native.md); full matrix vẫn ở milestone theo [checkpoint](../development/testing-checkpoints.md). Evidence lượt thiết kế CP0 trước B giữ riêng, không thay evidence code hoặc thử lại spike A.

## 13 Phần cần chốt theo target

U1 đã có [TrialHealthGate thuần](../development/ota-trial-health.md) gắn job/release/slot/boot attempt/boot/config/data/hardware và proof age/graph generation; đây chỉ là eligibility. U2 có [journal](../development/ota-trial-journal.md), [confirmation owner/Backend contract](../development/ota-confirmation-owner.md), [service proof](../development/ota-service-health.md) và [Backend marker/executable development](../development/ota-file-backend.md). RAUC adapter, signed manifest admission và boot trial thật vẫn ở bước sau. Health candidate không tự gọi production mark-good; file model pass không là boot A/B pass.

Layout A/B/data generation, UpdateBackend/RAUC version và bootloader integration, probation/deadline/retention/storage budget, security counter/key rotation cùng app-only activation cần target descriptor và gate riêng. Không suy ra các thuộc tính đó từ Linux/ARM64 hoặc số RS485/Ethernet. SDK/BSP chưa cần cho schema/codec host; cần trước khi chứng nhận boot chain/OTA thật. Mọi flash/OTA board vẫn theo phạm vi người dùng ủy quyền.
