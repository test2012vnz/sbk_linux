# OTA U3A: release manifest và compatibility core

01/12/2026. [Kế hoạch](ota-release-admission-plan.md); library `sbk::edge::update_release`/header `<sbk_edge/update/release_manifest.hpp>`. Thành phần thuần C++ không I/O, thread, slot effect hoặc IPC transport. Chưa có signed bundle adapter, owner catalog collector hoặc production admission. `compatible` không là install permit, không tạo `BackendObservation.admitted`.

## Document và format

`parse_release_manifest(string_view)` trả immutable shared ReleaseDocument hoặc error enum, không echo payload/secret vào lỗi. Document chỉ parser tạo, giữ manifest typed và **SHA256 của bytes gốc**; thêm whitespace/newline cũng đổi digest. Không canonicalize trước hash hoặc giữ mutable JSON pointer. Không có field verified/signed=true được caller gửi để cấp quyền. Target snapshot typed do integration tin cậy cung cấp sau, không có loader nhận target JSON tùy ý từ API trong U3A.

[Schema](../../schemas/release-manifest-v1.schema.json) draft7 và [fixture model](../../tests/fixtures/update/release-v1.json) mô tả format `sbk.edge.release`, mode `system_ab`, major1/minor/minimum_reader_minor. Fixture QEMU A/B là metadata model, không chứng minh có U-Boot/image/driver tương ứng. Contract v1 đang hoàn thiện trước phát hành, prototype minor đơn đã đổi thành range cùng fixture/schema, chưa có production migration.

| Nhóm | Dữ liệu |
| --- | --- |
| Release | release_id/build_id, version major/minor/patch uint32, security_version, SBOM digest |
| Platform | compatible/ABI/libc/instruction/bootloader/resource labels, layout digest, kernel/update capabilities |
| Hardware | profile schema range và required capability IDs, không count/model branch |
| Components | Stable ID/version/hash/activation group, provided/required contracts và features |
| Data owners | Stable owner/schema ID, read range/write schema, shared_compatible hoặc copy_on_write migration ID/from schemas |
| Source/recovery | allowed source và fallback release IDs, compatible_fallback mode |
| Trial | TrialPolicy cùng đơn vị ms của U1, required services |
| Extension | Required và optional IDs, minimum reader minor |

C4A bổ sung optional `storage_support` có version/read-write ranges cho physical
storage contracts và startup configuration readers. Khi field có mặt bắt buộc
manifest minor/minimum_reader_minor≥1; reader hiện hỗ trợ minor1, legacy không
field vẫn giữ bytes/parse behavior. [Contract, reader floors và evidence](ota-storage-readers.md).

Mode system_ab bắt buộc yêu cầu ota.signed-verity/ota.inactive-slot/ota.trial-fallback, không được bỏ requirement để “vừa” direct-kernel target. Chưa hỗ trợ app-only mode. Release version là numeric triplet, không tự parse/prioritize SemVer prerelease; release/build IDs phân biệt build, RAUC version mapping sẽ ở bundle tooling. Platform labels từ update-platform descriptor đã admit, không tự lấy libc đang chạy của host làm tiêu chí board; thay baseline/profile cần compatible class/bridge rõ ràng.

Limits:128KiB bytes, depth16,8192 parse events,4096 byte mỗi JSON string,32 components,16 provided và16 required contracts mỗi component,32 features,16 data owners,32 source/fallback/extensions/service IDs,8 migration sources. Stable IDs lowercase ASCII alnum/underscore/dot/hyphen, first alnum,1–64 bytes. Digest32 bytes/lower hex/nonzero. Closed fields, duplicate JSON keys/IDs, booleans/string/float thay integer, negative/overflow, unknown mode/enums và invalid cross-reference đều reject. Có global parse budgets nên không cam kết mọi tích Cartesian của từng limit đều vừa128KiB.

Schema kiểm cấu trúc; C++ còn kiểm ordered ranges, component/feature/owner identity, provider/service references, reader minimum<=minor, migration mode, write schema nằm read range và policy U1. JSON Schema không phân biệt mọi raw integer spelling hoặc duplicate key đã parse; C++ wire parser cố ý strict hơn (ví dụ1.0 không là integer token được chấp nhận). Đây không là cơ chế xác thực.

## Contract graph và extension

Provided contract có major, min_minor/max_minor và feature{id,min_minor}. Required contract chỉ rõ provider ID/family/major/minor range/required feature IDs. Assessment lấy giao provider-consumer, nâng minimum theo từng required feature; giao rỗng/major sai/thiếu feature là incompatible. Server minor mới vẫn phục vụ client cũ khi khai range bao phủ nó. Feature xuất hiện ở minor1 không được cấp qua minor0. Kết quả chỉ xét tập candidate trọn release, chưa rolling update hoặc trộn các activation group đang chạy.

Engine reader minor0 có thể parse future minor nếu minimum_reader_minor=0, body vẫn đúng closed format và không có required extension chưa hỗ trợ. Required extension hiện chưa có implementation mở rộng → unknown; optional ID được giữ và không cấp thêm quyền. Trùng required/optional bị từ chối. Thêm semantic/field bắt buộc phải yêu cầu reader/extension phù hợp; không âm thầm nhận rồi truncate.

## Target và assessment

ReleaseTarget là bản sao typed: platform descriptor; current/fallback release/security floor; actual hardware/config/data digests, hardware schema/capabilities; required components/services và available_health_services; owner generation/schema/fallback read-write ranges; minimum probation/maximum deadline/age/gap/suspend/time policy. Default/thiếu/dị dạng/duplicate catalog → unknown. Caller phải dùng immutable/current snapshot và bind lại với job ở prepare sau; report không được cache như authority sau khi target/config/data đổi.

Decision priority là incompatible > unknown > needs_migration > compatible, tối đa16 issue nhưng vẫn tính mọi điều kiện sau khi issue buffer đầy. Subject chỉ là ID bounded, không là payload/log unbounded. Các kiểm chính:

- Platform ABI/profile/layout labels khớp và đủ kernel/update capability, hardware schema/capability đạt. Không mặc định ARM64 dùng chung image/ABI.
- Current source và fallback release nằm allowlist; candidate security version>=current/floor, fallback catalog hiện còn đạt floor. Numeric version không thấp hơn target minimum. Không tự nâng fuse/counter hoặc mặc định version string chứng minh compatible.
- Required components/services có đủ; required service chưa có trong health adapter catalog → unknown. Candidate không được nới trần age/gap/suspend, hạ probation hoặc bỏ time requirement của deployment.
- Owner/schema family đầy đủ. Shared compatible chỉ khi candidate/current/fallback cùng write schema và đọc được schema đó. Owner/schema thiếu không tự tạo default generation.
- Copy-on-write có migration-from khớp → needs_migration, kể cả app mới chỉ đọc schema đích; migrator có thể đọc schema nguồn riêng. Sai migration source/family → incompatible. Không giả migration đã prepare, không thực thi hoặc sửa store trong assessor. New-boot/software/data pairing/late rollback vẫn cần owner transaction và Backend.

Target snapshot có digests/generation để integration bind; U3A chưa lấy catalog thật từ Manager/Connector hoặc xác minh installed image. Signature hợp lệ và compatibility report phải được cùng VerifiedBundleView/pinned artifact ràng buộc ở U3C trước admission. Hai lớp độc lập, không dùng metadata JSON này làm authority.

## Build/test và checkpoint

```sh
cmake --build NATIVE_BUILD --target sbk-edge-ota-release-tests -j2
ctest --test-dir NATIVE_BUILD -R '^ReleaseTest' --output-on-failure
cmake --build ARM_BUILD --target sbk_edge_update_release -j2
```

19 focused cases kiểm schema/golden raw digest, malformed/duplicate/budgets/types/ID/hex, graph ranges/features/old client/new server, ABI/hardware/security/source/fallback, owner read/write/migration, weak health/unknown service/extensions/default target. Evidence `build/evidence/ota-u3a-release-manifest/`: Debug19/19, strict ASan/UBSan19/19 và ARM64 Release library compile đạt. Không full matrix/TSan hoặc QEMU mới cho pure serial component chưa link service. U2.2 QEMU pass là checkpoint trước; không dùng làm memory/runtime evidence của U3A.

[U3B host RAUC spike](ota-rauc-bundle-spike.md) và [U3C1 bounded full-payload reader](ota-release-reader.md) đã có checkpoint riêng. Actual target/catalog/admission/prepare, RAUC daemon/install/real A/B và board/HIL còn mở. Technical/docs/SESSION đi cùng source, chưa commit/push/hosted CI mới.
