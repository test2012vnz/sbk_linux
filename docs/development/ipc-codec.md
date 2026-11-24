# Schema và codec IPC Runtime read v1

G0.3.2B được người dùng duyệt ngày 24/11/2026 theo [kế hoạch IPC](g0.3-ipc-plan.md), [contract 1.3](../architecture/ipc-contract.md) và [thiết kế mở rộng/OTA](../architecture/service-evolution-ota.md). [CP1 B](../releases/g0.3.2b-codec-native.md) là mốc lịch sử 38 C++ case; code hiện đã có query/status composition ở các bước sau và đạt [CP3 G0.3 native](../releases/g0.3-native.md), codec hiện có 40 case. Chưa có OTA implementation mới.

## Schema và module

`schemas/ipc/common/v1/header.proto` giữ header/clock/error; `runtime_read/v1/runtime_read.proto` import common và giữ payload của Runtime read. Common không import ngược service payload. Generated `.pb.h/.pb.cc` và descriptor set chỉ nằm trong build. Public API của `sbk::edge::ipc` tại `libs/ipc/include/sbk_edge/ipc/` dùng value types C++20, không expose generated message hoặc ZeroMQ handle. Consumer khi publish/cache phải giữ DTO qua immutable ownership của service; value DTO không phải pointer mutable vào Runtime.

Wire major/minor đầu tiên 1.0. Envelope header tag 1; payload oneof tags 16..23 lần lượt HelloRequest, HelloReply, GetSnapshot, Snapshot, GetServiceStatus, ServiceStatus, ViewUnavailable, Error. Dành namespace tag 16..63 cho payload tương lai: decoder cũ từ chối unknown trong khoảng này kể cả frame còn chứa body đã biết, không để oneof mới bị che bởi body cũ. Optional envelope metadata tương lai dùng tag ngoài khoảng đó. Đây là registry quy ước, không `reserved` các tag chưa dùng làm chúng không thể bổ sung về sau. Tag/name đã xóa phải reserve và không reuse.

Golden hex được viết theo wire/tag thủ công trong `tests/fixtures/ipc/v1/`: GetServiceStatus, Hello bootstrap, Error INTERNAL và ViewUnavailable status có prefix NUL. Các mẫu này khóa explicit zero/presence, UUID bytes, tag và framing; không dùng protobuf bytes làm canonical business hash. Roundtrip Snapshot/profile 1/1 và 64/64 kiểm riêng semantic identity/cursor/hash và mọi resource.

## API và thứ tự sử dụng

| Header | Trách nhiệm |
| --- | --- |
| `types.hpp` | DTO, error/result, limits, Header/Payload và metadata; nullable giữ optional |
| `codec.hpp` | `encode`, `decode`, structural/semantic `validate_message`, pure `assess_received` |
| `compatibility.hpp` | Offer/selection validators, baseline catalog và pure `negotiate` |
| `time.hpp` | Seal/effective age, deadline và fixed-baseline ClockGuard bằng sample truyền vào |
| `projection.hpp` | Copy allowlisted data từ pinned HardwareViewEnvelope hoặc RuntimeDiagnostics; không gọi Runtime hay OS I/O |

Đường nhận tương lai: transport xác thực/giới hạn frame → `decode` → `assess_received` với trusted local boot/clock/instance/pending → kiểm Hello selection/session/role → consumer state/cursor/freshness trước sử dụng. HelloReply cần validate với offer/catalog đã lưu trước tạo session. `decode` thành công không đủ để công bố current hoặc được điều khiển. Caller bảo đảm ClockGuard đã có sample hợp lệ tại event/timer path, session/capability/role và state Synced; các phần OS/auth/session/cursor thuộc G0.3.3–4.

`Result<T>` chỉ thành công khi có value và không error. Invalid/missing/unsupported/budget/allocation failure trả mã local ổn định, không exception text/raw payload. Error payload wire được giữ riêng với dữ liệu thành công: known code yêu cầu constant reason đúng code; future unknown error chỉ giữ số opaque và reason local `unknown_error`, bỏ free text của peer. Không chuyển error thành snapshot rỗng healthy.

## Parser và semantic bounds

Frame request tối đa 4096 byte; reply/status tối đa 262144 byte, status tính cả `sbk.runtime.status.v1` + NUL. Kiểm cap/prefix trước parse. Allocation-free descriptor scan kiểm wire type, varint/length, field count, repeated count và ambiguity trước generated parser: tối đa 4096 field toàn message, 64 unknown field, depth 16, 133 resource và 32 ID trên mỗi feature list. Known string/bytes tối đa 64 byte trừ constant error reason 128; exact UUID/hash length kiểm thêm khi chuyển DTO. Unknown bytes vẫn tính trong cap toàn frame.

Từ chối duplicate singular, nhiều known oneof body, unknown payload tag, deprecated group wire type, bool khác 0/1, uint32/enum tràn và malformed length/varint. Không merge nhiều Header/payload để chọn last-wins. Sau preflight, CodedInputStream có total-byte/recursion caps; conversion kiểm explicit presence và enum map tường minh. Không ép ordinal enum domain sang wire: ResourceKind domain bắt đầu 0, wire bắt đầu 1. Unknown field không đi vào DTO và không được hứa preserve khi re-encode.

Snapshot giữ full collection, không key/ID trùng, tối đa 64 RS485 + 64 Ethernet + năm singleton của hardware schema v1. Không hard-code số port đang dùng; năm singleton luôn được khai báo trong profile v1 kể cả not-present. Producer projection so declaration/status cùng pinned envelope và preserve logical ID/epoch/generation/hash/revision. Decode không có bản hardware profile độc lập để suy lại digest hoặc xác minh số resource do một peer được tin cậy khai; completeness của inventory gốc được kiểm tại projection, binding/profile admission ở integration.

Resolution/availability/health/reason/progress phải nhất quán với registry semantics, không default unknown enum về healthy. Snapshot/resource ages đã seal có producer guard tối thiểu 7 ms; progress absent vẫn absent. G0.3 lab bắt buộc simulated=true/resources_verified=false/ready_for_control=false. Selector/path/physical ID/adapter/context/worker vector/profile diagnostic và credential không serialize.

Encoded buffer được kiểm ByteSize trước allocate output; encode/decode nhận FrameLimits hiệu lực, chỉ cho giảm từ cap implementation, và tính cả prefix status. Hello request có limits client, negotiation chọn minimum từng chiều với offer server; reply tự nới limit bị client validator từ chối. Snapshot sort bằng mảng pointer tối đa 133 phần tử, không deep-copy collection chỉ để sort. Đây là per-frame bounds; ledger tổng 2 MiB, libzmq queue/RSS/FD và backpressure chưa triển khai trong B, phải admission riêng ở G0.3.3.

## Clock, deadline và age

`CaptureSample` chứa tick trước/sau và domain now do trusted caller đo; bracket capture ≤5 ms. Projection từ chối observation/progress tương lai hoặc âm, tính age bảo thủ và seal producer guard đúng một lần. `effective_age` cộng elapsed từ capture và consumer guard 7 ms bằng checked arithmetic; duplicate/read lại không reset tuổi. `resource_usable` cần DTO hợp lệ, state/clock/session admission của caller, kiểm record thuộc snapshot, resolution/health/progress và age. Kết quả này không cấp control readiness.

ClockGuard nhận MONOTONIC-before/BOOTTIME/MONOTONIC-after, bracket ≤1 ms. Baseline offset interval cố định, lệch >5 ms ngoài bounds latch discontinuity; equality không latch và nhiều dịch chuyển nhỏ không làm trôi baseline. Invalid/overflow sample không báo healthy. Không đọc `/proc`, không biết boot/suspend thật và không tự chạy idle timer trong B; OS sampling/admission ở bước sau.

Request TTL ≤5 s tính từ request sample, deadline equality là expired. Reply echo absolute deadline và correlation gốc; snapshot có thể capture trước request nên không lấy capture tick để áp lại một TTL 5 s khác. `assess_received` trả effective age để consumer quyết usable; stale status metadata có thể vẫn đọc như history. Error sau mismatch clock/version chỉ là diagnostic khi route/auth/correlation/deadline/server admission hợp lệ, không current data.

## Negotiation và cập nhật

Baseline catalog có `snapshot.full`, `service_status.read`, `status.subscribe`, minimum minor 0; ID public trong `feature_id` và `baseline_features()` là nguồn chung cho transport. G0.3.5 R1 sửa helper codec cũ có prefix `runtime.` để khớp wire đã dùng ở G0.3.3–4; không tự thêm alias hoặc đổi ID đang chạy. Consumer đã build theo helper prefixed cũ cần rebuild trước release đầu. Hello bootstrap ở 1.0; reply selected minor có thể khác base status feed 1.0 khi triển khai minor sau này. Pure policy chọn giao minor/feature, required hai phía phải đạt, unknown optional không được chọn, list không duplicate/over-limit. Mỗi feature có stable ID và minimum minor trong catalog local. Peer không tạo quyền, không yêu cầu downgrade clock/auth và không tăng cap cục bộ qua capability.

G0.3.5 O1: `encode_into` validate và dựng một wire object, dùng cùng object để tính size và serialize; vẫn kiểm cap/output trước khi ghi. `Buffer` có preflight riêng để reserve credit trước allocation, nên đường Buffer giảm từ ba xuống hai lần dựng wire object. Không tăng quota, đổi bytes/golden hoặc nhận tỷ lệ tăng tốc chưa đo. Parity/cap/short-buffer/canary cases và CP3 đã đạt; xem [báo cáo G0.3](../releases/g0.3-native.md).

Additive field vẫn phải xét unknown/byte budgets của peer; ví dụ một optional field trên mỗi record của inventory 133 phần tử vượt cap 64 unknown của client cũ. Encoder của minor/feed cũ phải giữ projection baseline, không thêm field đó chỉ vì protobuf wire parse được. B kiểm count boundary và pure old/new policy; full projection matrix khi có minor thực và transport còn gate integration/release.

Hiện codec thực tế chỉ có semantics wire 1.0; policy minor 1/feature mới trong tests là fixture synthetic để kiểm thuật toán, không phải một minor đã phát hành. Runtime read transport sau này phải offer chỉ các minor/features có encoder/handler thực. Feed mới cần encoder/cache/budget/admission riêng theo contract, không encode RPC minor lên feed nền.

Release/IPC/config/data versions độc lập; compatibility OTA và migration/rollback theo [service evolution](../architecture/service-evolution-ota.md). B không tạo updater/manifest schema/migration. Scalar status simulated không là boot-health confirmation.

## Dependency và build

Root lock pin Protobuf release 36.2 (C++ runtime 7.36.2), Abseil 20250512.1 đúng dependency upstream, cppzmq 4.11.0 cho transport sau. Archive theo immutable commit/SHA-256; UTF8 provider vendored trong cùng Protobuf archive. Abseil được nạp trước, Protobuf LOCAL_DEPENDENCIES_ONLY bật; zlib/shared/install/upstream tests/examples/conformance tắt. cppzmq chỉ pin, không populate/link vào codec; Runtime executable chưa link IPC/Protobuf.

Native dùng protoc build từ cùng source, kiểm `libprotoc 36.2` trước generate. Cross-build hoặc reuse host tool yêu cầu `SBK_EDGE_HOST_PROTOC` cùng `SBK_EDGE_HOST_PROTOC_SHA256` tường minh, hash/version phải khớp; không chạy protoc target ABI trên host hoặc lấy tool hệ thống ngầm. Header generated cũng kiểm runtime version của cùng release. Không cài generator vào gateway.

Protobuf có message globals phụ thuộc ASan macro, nên dependency/Abseil/UTF8 và generated/project phải cùng ASan mode. Checkpoint đã bắt crash do runtime chưa instrument và sửa recipe dependency; không mix generated ASan với runtime non-ASan. GCC có [constexpr UBSan issue trong Abseil](https://github.com/abseil/abseil-cpp/issues/1634), nên upstream dependency trên GCC dùng ASan; project/generated code vẫn ASan+UBSan. Nhánh Clang instrument upstream cả hai, chưa có kết quả Clang trong B. Không ignorelist hoặc giảm check của codec. Compile commands và regression trong report ghi rõ phạm vi coverage.

Whole-descriptor SHA baseline `tests/fixtures/ipc/v1/descriptor.sha256` kiểm toàn bộ tag/type/enum/presence, bổ sung cho bốn golden hex. Đổi baseline cần review semantic/compatibility và đúng phạm vi duyệt; không tự refresh khi test báo khác. Descriptor không có source-code-info, không dùng làm profile/business identity.

```sh
cmake --preset linux-debug
cmake --build build/linux-debug --target sbk-edge-ipc-tests --parallel 2
ctest --test-dir build/linux-debug -L ipc --output-on-failure --no-tests=error
```

Tại CP1 đã chạy nhóm IPC và build-variant smoke do đổi CMake, sanitizer subset cho parser/codec; không lặp full Debug/Release/ASan/TSan G0.2. [Báo cáo B](../releases/g0.3.2b-codec-native.md) ghi source/dependency/schema/toolchain/hash và kết quả thực tế; build artifact/evidence bị ignore.
