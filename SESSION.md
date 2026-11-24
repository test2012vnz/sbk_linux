# Session phát triển sbk-edge-linux

Ngày cập nhật: 24/11/2026. File bàn giao để tiếp tục công việc giữa các phiên; cập nhật sau mỗi checkpoint hoặc thay đổi quyết định, không ghi từng tool call. Đọc cùng [AGENTS.md](AGENTS.md), [kế hoạch tổng](KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md) và technical docs của component trước sửa code.

## Trạng thái hiện tại

G0.2 library/native/lab đã hoàn thành cùng review R1–R4, S1–S4 và T1–T8. Linux host/WSL2 dùng C++20/CMake, public include `sbk_edge/`, namespace `sbk::edge`; firmware đa board lấy inventory từ hardware profile. CLI có validation và run-lab/duration/SIGINT/SIGTERM. Production configure vẫn bị chặn vì thiếu real backend/bootstrap.

CP3 G0.2 lịch sử: Debug/Release/ASan 280/280 mỗi preset; TSan Clang 19 159/159; Release UID/GID 65534 pass 277 C++ test, 13 validation, 16 process case và ba profile lab. [Nghiệm thu T1–T8](docs/releases/g0.2-third-review-native.md) giữ source/artifact/evidence; CP3 mới nhất là G0.3 bên dưới.

G0.3.1/A/B đã duyệt/hoàn thành. **G0.3.3 đã hoàn thành CP2 native** theo [scope cụ thể](docs/development/g0.3.3-query-transport-plan.md) và [báo cáo](docs/releases/g0.3.3-query-native.md). ROUTER/DEALER, ZAP/User-Id/role, endpoint lock/ACL, trusted clock/session/deadline, byte ledger và composition lab riêng đã có; [technical query](docs/development/ipc-query-transport.md) phản ánh code. Mốc G0.3.3: full Debug 339/339 trước review cuối; bản cuối 20/20 query cases pass Debug/ASan/UBSan/TSan và Release UID 65534, cùng multi-process. Inventory lúc đó 341 không là claim full 341/341 mới; dùng lại 320 case ngoài component không đổi. PUB/subscription đã thêm tiếp ở G0.3.4 bên dưới; OTA chưa triển khai.

**G0.3.4 đã hoàn thành CP2 native** theo [scope](docs/development/g0.3.4-status-subscription-plan.md), [technical status](docs/development/ipc-status-subscription.md) và [báo cáo](docs/releases/g0.3.4-status-native.md). PUB chung cache/cursor, hai listener chung lock/closure trước ZAP, status-domain role gate; SUB/DEALER một owner, bootstrap/resync hữu hạn và immutable current kiểm clock/age. RPC còn sống không che PUB silence; quota encoded atomic dùng chung process. CP2 full Debug 372/373 rồi sửa một assertion harness query và tăng kiểm monitor PUB auth, focused cuối 2/2 đạt; dùng lại 371 case không đổi, không nhận một lượt full 373/373 mới. Status 31 và query 20 có coverage ASan/UBSan/TSan/Release UID 65534 từ component + focused cuối. Process integration và query hai chiều artifact G0.3.3/G0.3.4 đạt. Build `build/g034-asan`, `build/g034-tsan`, `build/g034-release` dùng cache persistent `/var/tmp/sbk-edge-linux-g034/`; không sửa preset/CI/pin/wire hoặc Runtime core.

**G0.3 đã chốt CP3 native/lab ngày 24/11/2026**, sau [R1–R6/O1–O2 đã “duyệt tất cả”](docs/development/g0.3.5-preclose-review.md). [Báo cáo cuối](docs/releases/g0.3-native.md): Debug coverage 386 qua CP1/focused/remainder (không là lượt full sạch mới), Release và ASan/UBSan full **386/386**, TSan **220/220**. Nonroot 23 query +38 status, hai process integration, G0.3.3↔G0.3.5 query cohort/foreign UID negative và Z01–Z08 đạt. Source 131 input SHA `ccaca1f3849b6dc3e441d79dda562d47d38b444faf7a53ed3507d130afd3b39e`; manifest SHA `325749dfc9becb3df9b8e4e22518f0e405aa9ec4ba796e801574c1a51ceb9460`, source ZIP và frozen Release lab giữ riêng. Gián đoạn usage đã được khắc phục; không còn test chạy dở. Chưa commit/push/CI mới, target hoặc production.

CP0 ban đầu có evidence `build/evidence/g0.3-step1/contract-review.json`; review ở `build/evidence/g0.3-contract-review2/`. Đã đọc hai image mẫu TL536: Linux 5.10.198 standard/RT97, TIME_NS=y/NAMESPACES=y, chưa là target cuối. B kiểm pure validators; G0.3.3–4 bổ sung OS/socket/session/auth/deadline/pressure theo report riêng. Standalone Z01–Z08 ở A đã chạy riêng. Source/docs A/B/G0.3.3–4 và thiết kế mới chưa commit/push; HEAD vẫn f262b8e.

Review docs trước source ngày 24/11/2026 kiểm 9 Markdown và 73 source hash khớp, record ở `build/evidence/g0.3-contract-review2/review-verification.json`. Sau đó người dùng “duyệt” A: thêm root lock hai pin, standalone target và harness. CP1 cuối 1/1 CTest group Z01–Z08 pass 3,38 s, chạy riêng UID/GID 65534 đạt 3,281 s; mỗi lượt reap 41 child, FD cuối bằng baseline. Raw missing/unbind ZAP cho key lạ nhận nonce; controller chờ listener CLOSED rồi đóng REP đạt. Root configure/graph pass, 72 input G0.2 giữ nguyên và lock entry cũ giữ nguyên; không chạy lại full matrix. Evidence `build/evidence/g0.3.2a-zap-spike/`.

Lượt thiết kế mở rộng/OTA trước B chỉ CP0 Markdown; evidence `build/evidence/g0.3-service-evolution/review-verification.json`. Sau đó người dùng duyệt B: pin Protobuf 36.2/C++ 7.36.2, Abseil 20250512.1, cppzmq 4.11.0; tạo schema/codec và tests. CP1 cuối Debug 38 C++ + descriptor + variant smoke =40/40 CTest (26,69 s), generator gate 3/3 đạt riêng (14,25 s). ASan/UBSan codec 38/38, 1,429 s wall; regression mixed-ASan Protobuf ABI đã sửa. GCC upstream dependency dùng ASan vì constexpr UBSan issue; project/generated giữ cả hai, không claim upstream UBSan. Evidence `build/evidence/g0.3.2b-codec/`; không full matrix/CI/QEMU/board mới.

## Các bước đã làm

| Mốc | Kết quả | Nơi lưu chi tiết |
| --- | --- | --- |
| Khảo sát và kế hoạch | Kế thừa Aster ESP32, đa board; thiết kế WAN/LAN, IPsec, northbound Modbus/IEC104 và OTA; chọn công nghệ lõi | Kế hoạch tổng mục 3–19 và `docs/architecture/` |
| Tên và cấu trúc | Chốt sbk-edge-linux, cây repository, public include sbk_edge và rule duyệt trước chỉnh source | `docs/development/repository-layout.md`, `AGENTS.md` |
| G0.1 | CMake/native dependency, hardware schema/loader/validator, fixture đa inventory và CLI validation | `docs/releases/g0.1-native.md`, `g0.1-rename.md`, `include-layout.md` |
| G0.2 bước 1–4 | Resource contract, mock resolver/catalog/lease, profile hash/epoch, immutable registry/status/store và revision | `docs/development/hardware-registry.md`, `mock-resource-backend.md` |
| G0.2 bước 5, P1 | Worker/queue/probe/heartbeat, lifecycle và cleanup; tách RuntimeCore khỏi concrete backend, gate production | `docs/development/runtime-lab-engine.md`, `runtime-core-variants.md` |
| P2 | Runtime lab CLI, JSONL, duration, signal bridge, bounded stdout và process integration; sửa shutdown race đã duyệt | `docs/releases/p2-runtime-cli-native.md` |
| Review R1–R4 | Descriptor-pinned input chống FIFO race, canonical selector, hash failure đúng internal error, giảm copy/allocation | Source 603bb32; `docs/releases/g0.2-github.md`, hosted Debug/Release 227/227 tại mốc đó |
| Review S1–S4 | Giữ runtime fault khi output/stop chồng nhau, bảo toàn genuine probe fault, chặn interface sai, lifecycle getter và collect theo key | `docs/releases/g0.2-second-review-native.md`, 252/252 local ba preset |
| Review T1–T8 | Stdout mọi mode, đúng fatal resolution, startup fault trước late cancellation, heartbeat budget, status allocation, mapping và sanitizer CI | `docs/releases/g0.2-third-review-native.md`, 280/280 local ba preset, 159/159 TSan |
| Quy trình checkpoint | Vòng nhỏ focused; full matrix ở milestone, dùng lại evidence khi input không đổi | `docs/development/testing-checkpoints.md` |
| G0.3.1 và review | Đã duyệt tài liệu, contract 1.1 có byte admission, suspend guard cụ thể, clock mode compatibility và I01–I17; đọc kernel image/config mẫu | `docs/architecture/ipc-contract.md`, `docs/development/ipc-contract-review.md`, CP0 |
| G0.3.2A | Pin libzmq 4.3.5/libsodium 1.0.22 stable, standalone PUB/SUB/ZAP + harness; phân biệt raw fail-open và controller giữ auth đến listener closure | `docs/releases/g0.3.2a-zap-spike-native.md`; CP1 native UID 0/65534, 8 nhóm mỗi lượt |
| Thiết kế mở rộng/OTA | Common/payload độc lập, required feature và base feed riêng RPC; signed manifest/migration/rollback/cohort policy | `docs/architecture/service-evolution-ota.md`; phần pure negotiation đã có ở B, updater vẫn thiết kế |
| G0.3.2B | Common/Runtime read proto, DTO/bounded codec/projection, time/compatibility validators, golden/descriptor và generator gates | `docs/releases/g0.3.2b-codec-native.md`; 38 C++ Debug/sanitizer cases, CP1 |
| G0.3.3 | Query transport/OS/auth/budget, lab composition, 32 contexts, full-size pressure và review lifecycle/allocation | `docs/releases/g0.3.3-query-native.md`; CP2 native, bản cuối 20 query cases và process pass |
| G0.3.4 | PUB/subscription/bootstrap/resync/freshness, hai listener/ZAP, process ledger; query cohort cũ/mới | `docs/releases/g0.3.4-status-native.md`; CP2 native, 31 status + 20 query coverage và process pass |
| G0.3.5 / CP3 | R1–R6/O1–O2 đã duyệt/sửa, chốt codec/query/status/lifecycle/auth/budget native | `docs/releases/g0.3-native.md`; source 131 input, Release/ASan 386, TSan 220, Debug coverage/reuse ghi rõ |
| Kế hoạch tiếp theo | Config owner file JSON/revision/atomic commit/recovery, sau đó Runtime/API | Theo yêu cầu file config ngày 24/11/2026; component mới chưa duyệt source |

## Git và checkpoint đã chốt

Ngày 24/11/2026 người dùng yêu cầu **đóng G0.3 và commit/push**. Đã đối chiếu remote main vẫn f262b8e, 131 source input và 41 artifact/44 record khớp CP3; không lặp full local matrix. [Publication Git/CI G0.3](docs/releases/g0.3-github.md) ghi commit/run sau khi thực hiện. Đưa source/docs G0.3 và quyết định config file/storage/reset vào publication; giữ nguyên bốn file UI ngoài phạm vi, không đưa build/cache/credential. Chưa có hosted CI mới tại lúc chuẩn bị commit.

Đã push S1–S4/T1–T8 cùng tài liệu checkpoint/session vào main bằng commit [bee60bf](https://github.com/test2012vnz/sbk_linux/commit/bee60bf2e45b9416b6ad94da2d72f5129f411572), 54 file. Baseline trước push là 2860d471e91acadca8cc6b9f36896647b22d76de; repo private, push thường không force. Cả 73 committed source input khớp snapshot native.

[GitHub run 45175546186](https://github.com/test2012vnz/sbk_linux/actions/runs/45175546186) completed/success trên đúng bee60bf: Debug/Release/ASan 280/280 mỗi job, TSan 159/159. Đã kiểm API và log bốn job; [báo cáo Git/CI](docs/releases/g0.2-review3-github.md) lưu số liệu/checksum. Đây là CP3 đã chốt; không chạy lại local matrix khi chỉ bổ sung Markdown. Commit tài liệu kết quả sau source dùng `[skip ci]`, giữ source nguyên byte.

Snapshot G0.2 đã chốt: 73 source/build/schema/fixture/workflow input, aggregate SHA-256 `d7cb6f7a0ab76011ec778f6f6af43ebbbcdd67eea4f11676bf200c315f5e57aa`. Sau A, root lock thay đổi có chủ đích, 72 input cũ còn lại giữ nguyên. Năm source/build/dependency/test input A có aggregate SHA-256 `b36686e6cd1eb5e76d135f165c9b7be134124d1cd170a01c5c77d8fdeda2f127`, xem manifest/report A. Evidence và stage đều được ignore; không đưa build/cache/binary/log hoặc credential vào Git.

Snapshot B có 104 input, aggregate SHA-256 `a1807ae1143d0864f62bf013632fd09e2f36d7653388df45ca212e866f55d11d`. So với 73 input G0.2, chỉ root CMake, dependency helper/lock và tests CMake đổi; 69 input cũ còn lại nguyên byte. Runtime source/CLI/hardware schema không đổi, graph executable không link IPC/Protobuf/ZeroMQ. Descriptor SHA `64d9087b87ff00c9c1067ddac0a6f0fcc003a9d5401e38c7ede6e57bad307bb8`, vẫn khớp bốn cấu hình G0.3.3.

Snapshot G0.3.3 có 116 input, SHA `c1e8b21fae87c9ab0cf4a78698e7b808e0ac4ec4d075baa0e4d0323c2860da54`; so với B có 7 input đổi, 12 mới, 97 input cũ nguyên byte. Evidence `build/evidence/g0.3.3-query/manifest.json` SHA `b0e770471002ef912ecce3aba7187c886eea9fdf9740fb09eac206c42e8a2f1d`, 26 artifact records, logs/flags/archive/descriptor/link hashes. Bản cuối query Debug 6,668 s; ASan/UBSan 6,086 s; TSan 5,825 s; Release UID 65534 5,540 s. Không có commit/CI G0.3 mới.

Snapshot G0.3.4 có **128 input**, SHA `2b432c41c511da5123d109b308739bb6e639037e2f169c8a74fe3c5053666a48`; 10 input sửa, 12 mới, 106/116 input G0.3.3 nguyên byte. Evidence `build/evidence/g0.3.4-status/manifest.json` SHA `e0c64fe18f7b2aba6facb62b2b5efcf6a0c24cb8a29c41f194d154a698272fe8`, 32 artifact và 64 log/record. Source ZIP SHA `2c8c5b6bcf1d0726aecbc17de3c47a922e31b742f258c327114f1447ea61521e`; schema/descriptor/pin giữ nguyên. Có cả log thất bại harness và focused pass; report phân biệt coverage dùng lại với lượt full sạch. Chưa CP3 hoặc commit/CI mới.

## Quyết định giữ cho phiên sau

- Ngày 24/11/2026, CP0 tài liệu tiếp theo: người dùng chọn **config persistent bằng file để dễ quản lý**. Đã đồng bộ kế hoạch tổng mục 3.4/8.1/19, proposal storage/reset, layout, README storage và bước kế tiếp G0.3: Manager sở hữu file JSON có schema/revision, atomic generation/active pointer và recovery; không có config DB hoặc hai nguồn config. SQLite dành cho history/event/audit/outbox; PL06 không thêm SQLite chỉ để lưu cấu hình. Cơ chế file/generation còn là thiết kế, chưa duyệt source; factory reset vẫn một hàm, nút giữ 10 giây tích hợp sau. Chỉ kiểm Markdown/link/diff, không build/CTest hoặc sửa schema/runtime/build/dependency.
- Ngày 24/11/2026, CP0 tài liệu: người dùng yêu cầu phương án storage tối ưu và thu gọn reset thành một hàm factory reset; board thật sẽ gắn nút cứng giữ liên tục 10 giây. [Đề xuất mục 5/10](docs/proposals/functional-gap-review-2026-11-24.md) đã ghi layout critical/hot, SQLite WAL/FULL + batch, archive chọn lọc/quota, benchmark và flow reset có intent/generation. Đây là đề xuất storage và yêu cầu chức năng reset, **chưa duyệt source** hoặc tích hợp baseline kế hoạch tổng. Chỉ kiểm Markdown/link/diff; không build/CTest, commit/push hoặc thao tác dữ liệu/board.
- Mọi sửa source/test/schema/build/dependency phải có kế hoạch và người dùng “duyệt” đúng scope. Đã duyệt và hoàn thành G0.3.1–5 cùng R1–R6/O1–O2; chưa duyệt Config owner, production/OTA hoặc tự động phân mức CI mới.
- G0.3 đã đóng phạm vi native/lab; commit/push và kiểm hosted CI đã được người dùng yêu cầu ngày 24/11/2026, kết quả theo report publication. Không tự kèm production/OTA/board hoặc mở tính năng mới.
- Mỗi đợt code cập nhật technical docs tương ứng; SESSION tóm tắt không thay đặc tả component hoặc report nghiệm thu.
- CP0 chỉ incremental build/focused test; CP1 kiểm component; CP2 tích hợp; CP3 chốt milestone. Không lặp full matrix sau chỉnh Markdown hoặc khi source/test input không đổi.
- Lab/mock không phải production, không fallback từ driver thật sang mock. Consumer dùng immutable envelope, không mở thêm bus owner.
- OTA thường xuyên: phiên bản release/IPC/config schema độc lập; capability không cấp quyền. Base PUB feed có version riêng, không encode per-subscriber. Rootfs A/B là default, app-only transaction có gate riêng; migration qua persistent owner và rollback giữ software/data pair, không replay control sau boot.
- Chưa có field I/O, northbound protocol server, Web/API, SQLite owner, IPsec/OTA thực thi hoặc QEMU/board/HIL evidence. Không deploy/flash khi scope chỉ host.

## Việc tiếp theo và backlog

Tiếp theo lập kế hoạch **Config owner file JSON/revision/atomic commit/recovery** theo yêu cầu người dùng; sau đó `factory_reset()` và nối Runtime/API. SQLite chỉ triển khai theo workload history/event/audit/outbox, không là dependency bắt buộc của file Config owner. G0.3 không còn bước nghiệm thu native bắt buộc đang dở. Giữ IDs wire unprefixed và compiler pair TSan từ đầu. [Report](docs/releases/g0.3-native.md) và [checkpoint đã đóng](docs/development/g0.3.5-checkpoint.md) là nơi tiếp tục truy vết; không chạy lại matrix sau Markdown. Nếu yêu cầu commit/push, dùng source/artifact hashes đã nghiệm thu và kiểm CI đúng commit; chưa tự thao tác Git/board.

Pressure query tại G0.3.3 (lịch sử): 8 connection 1/2 principal, app peak 266240 byte, Release FD 17→41→17, peak RSS 35244/35840 KiB. PUB G0.3.4 hiện tại: app peak 524288, Release FD 20→44→20, peak RSS 23952/24544 KiB gồm hai phía cùng process. Process server Release nonroot FD 21→21, peak RSS 9040→12184 KiB. Không là hard process bound. Cache `/tmp` mất object làm phát sinh compile lại; đã dùng cache Linux persistent và build directory mới khi đổi dependency source path, không sửa preset. Không lặp full matrix cho vòng nhỏ hoặc Markdown.

O23/C2–C5, entropy retry production, OS file-input leaf separation và tách mock-specific binding khỏi domain còn backlog/gate riêng. Xem đối chiếu A–E và production plan; không tự mở rộng review sửa code chỉ vì đổi session.

## Mẫu cập nhật ở checkpoint sau

Ghi ngày, mục tiêu/scope đã duyệt, file/component thay đổi, checkpoint CP0–CP3, source commit/hash, lệnh và kết quả test thực tế, technical docs/evidence, commit/CI, phần còn mở và bước tiếp theo. Giữ bảng lịch sử gọn, đưa chi tiết vào report riêng; không ghi secret/token hoặc raw log chứa thông tin nhạy cảm.
