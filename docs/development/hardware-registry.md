# HardwareRegistry và snapshot trong process

Ngày cập nhật: 23/11/2026. Phạm vi: thư viện registry của G0.2 bước 4. [Runtime engine bước 5](runtime-lab-engine.md) đã tích hợp startup/worker/heartbeat trong native test; P2/bước 6 đã nối main vào runtime lab, xem [CLI/process](runtime-lab-cli.md).

Registry giữ topology cố định của một phiên lab; status giữ quan sát có revision và timestamp. Consumer nhận một envelope immutable để đọc hai phần cùng epoch/generation. Không có transport, owner hoặc raw config trong view.

## 1 API và dependency

| API | File và trách nhiệm |
| --- | --- |
| HardwareProfile, HardwareRegistry, build_registry | [hardware_registry.hpp](../../libs/domain/include/sbk_edge/domain/hardware_registry.hpp): profile immutable, kiểm report, lookup và lifetime |
| RuntimeEpoch, RegistryVersion, RegistryError | [runtime_identity.hpp](../../libs/domain/include/sbk_edge/domain/runtime_identity.hpp): version và lỗi của registry/status/store |
| StatusUpdate, ResourceStatusSnapshot | [resource_status.hpp](../../libs/domain/include/sbk_edge/domain/resource_status.hpp): availability/health/lifecycle, timestamp và freshness |
| HardwareRegistryStore, HardwareViewEnvelope | [hardware_registry_store.hpp](../../platform/include/sbk_edge/platform/hardware_registry_store.hpp): publish/query trong process và optimistic revision |

| Loader profile và ProfileHasher | [hardware_loader.hpp](../../libs/config/include/sbk_edge/config/hardware_loader.hpp): validate/hash cùng buffer, giữ API validation cũ |
| RuntimeEpochProvider, EpochResult | [platform/runtime_identity.hpp](../../platform/include/sbk_edge/platform/runtime_identity.hpp): boundary tạo epoch |
| LinuxRuntimeEpochProvider, EntropySource | [linux/runtime_identity.hpp](../../platform/linux/include/sbk_edge/platform/linux/runtime_identity.hpp): OS entropy và seam kiểm lỗi/partial read |

Header `HardwareRegistryStore` include trực tiếp `<memory>` cho
`std::atomic<std::shared_ptr<...>>`; đây là sửa dependency compile, không đổi
contract/runtime behavior. Build process native cần libstdc++ có specialization
C++20; trên Ubuntu 22.04 đã kiểm GCC 11.4 thất bại ở minimal repro và GCC 12.3
đạt với cùng `-std=c++20 -pthread`.

Target `sbk::edge::domain` và `sbk::edge::platform` hiện là STATIC, giữ alias/include C++20. Target `sbk::edge::platform_linux` thêm provider Linux; `sbk::edge::platform_mock` giữ backend bước 3. Domain chỉ dùng standard library. OpenSSL chỉ nằm trong config, header/syscall Linux chỉ nằm trong Linux adapter.

Build native cần `libssl-dev`, CMake tìm `OpenSSL::Crypto` theo API minimum 3.0 trong [dependency lock](../../dependencies.lock.json). Bốn archive dependency trước đó giữ pin/hash. Package native lấy từ distro và version thực tế được ghi trong evidence; mục tiêu image sản phẩm OpenSSL 3.5 LTS vẫn theo kế hoạch tổng.

## 2 Nạp profile và hash

`HardwareConfigLoader::load_profile_text` và `load_profile_file` trả `ProfileLoadResult` gồm profile immutable hoặc diagnostic/failure. `valid()` chỉ true khi có profile và không có lỗi. Profile chỉ được loader tạo; caller không thay inventory/hash sau khi nạp. `validate_text/load_file` cũ vẫn trả ValidationResult và không đổi JSON/exit code CLI.

Loader đọc file giới hạn byte, tạo buffer riêng, validate rồi hash đúng buffer đó. File không được đọc lại để lấy hash. Việc thay file trong lúc provider đang hash không thay profile đã validate. Buffer raw không được giữ trong profile hoặc xuất qua diagnostic. Sau review R1, config private-link platform chung, chọn Linux descriptor-pinned file input; không stat pathname rồi readable-open pathname lần hai. Đây không là cơ chế transactional filesystem/provisioning cho production. Xem [file input contract](file-input-and-review-fixes.md).

`OpenSslProfileHasher` dùng SHA-256 qua EVP, kiểm return/length và giải phóng context RAII. Kết quả là 64 hex thường. Hash raw byte nên whitespace, line ending hoặc BOM có thể đổi hash; semantic binding vẫn theo ID. Lỗi provider, exception hoặc hash sai format trả `ProfileLoadFailure::hash_failed`, không tạo profile. Overload nhận ProfileHasher phục vụ kiểm thử/integration với provider tin cậy; hash không phải chữ ký, board identity hoặc quyền control.

Review R3 sửa propagation ở RuntimeCore: internal_error của loader được xử lý trước invalid-profile, trả RuntimeError::internal_error/CLI exit 5 và không publish registry. Input I/O/schema vẫn exit 3/4. R4 reserve status vector theo registry size, không đổi revision/ownership/quality contract.

## 3 Xây registry candidate

`build_registry(profile, report, version)` trả `RegistryBuildResult`. Backend hiện chỉ tạo candidate lab; epoch phải khác zero và generation phải bằng 1. Chưa có hot-reload/generation replacement.

Builder dựng tập declaration từ profile và kiểm lại toàn report: đúng số entry và key, required, adapter, selector, path; binding đúng kind/identity/context/provenance; physical ID không trùng kể cả known unavailable. Entry thiếu/thừa/trùng, batch error, report bị sửa hoặc required unresolved đều bị reject. Diagnostic vector không là nguồn quyết định và không được giữ trong registry.

Optional unresolved giữ declaration, known identity và reason. Singleton absent giữ not_declared. Registry deep-copy entry, giữ profile immutable và chỉ công bố interface đọc. Consumer dùng `find(ResourceKey)` hoặc `find_port(id)`; số cổng suy từ collection, không dùng thứ tự làm identity. Pointer trả về mượn lifetime của registry/view đang được giữ.

Candidate pass chỉ chứng minh consistency của cấu hình và resolution. LabRuntime bước 5 đã xác minh required owner/worker và probe đầu tiên trước startup commit. Registry builder riêng không tự công bố Running hoặc control readiness.

## 4 Status và freshness

`initial_status(registry, now)` tạo StatusUpdate ở lifecycle Created. Resource resolved bắt đầu unknown/not_started, không tự có last_progress. Optional unresolved là unavailable/not_started với reason; singleton absent là not_applicable. Ethernet link chỉ là metadata mô phỏng, không thay availability của NIC.

`build_status_snapshot(registry, update, revision, now)` kiểm đúng version, tập key, enum, timestamp và trạng thái. Healthy cần available, last_progress hợp lệ và không có reason lỗi; unresolved không thể được báo healthy/available. Running cần mọi declared resource healthy; Degraded cần mọi required resource healthy. Stopped yêu cầu resource đã khai báo có health stopped. Đây là kiểm dữ liệu quan sát do producer tin cậy cung cấp, không thay worker readiness probe.

Timestamp dùng steady_clock time_point; duration dùng steady_clock duration, không dùng UTC để đo age. Snapshot observed_at không vượt now; last_progress không vượt thời điểm quan sát resource. `fresh(now, max_age)` kiểm age của snapshot. `resource_fresh(key, now, max_age)` còn kiểm availability/health cùng age của quan sát và tiến độ. Snapshot mới không làm heartbeat cũ trở thành fresh. max_age phải dương; timestamp tương lai hoặc đảo clock trả false. Không so timestamp giữa hai epoch.

Snapshot deep-copy payload và chỉ đọc. T4 kiểm duplicate bằng visited vector có kích thước theo immutable registry, tìm entry bằng ResourceKey; index chỉ là chi tiết local của lần validation. Số key bằng registry, mọi key phải thuộc registry và không trùng nên cũng không thể thiếu key. Snapshot chỉ sort bản copy khi input chưa sorted; không move từ caller có thể còn retained mutable alias. Lịch sử status tại startup trong registry không thay đổi khi publish status mới. Consumer phải kiểm lifecycle, freshness và version trước sử dụng; giữ shared pointer không chứng minh dữ liệu còn hiện hành.

T6 dùng peripheral_kind_from_name chung trong domain/mock, trả optional cho closed set wifi/bluetooth/cellular/rtc/watchdog. Unknown/empty không tự ánh xạ thành watchdog; registry/model/resolver fail closed. Đây không loại bỏ các mock binding constraint còn thuộc gate production.

## 5 Publish envelope và revision

`HardwareRegistryStore::publish_initial` nhận registry candidate và status, tạo envelope revision 1. Unit test có thể dùng dữ liệu Created/Starting; LabRuntime bước 5 chỉ gọi sau gate required owner/first probe. Main executable chưa gọi engine/store.

`acquire()` trả shared_ptr const envelope, chứa registry và status cùng version. `acquire(expected_version)` trả null nếu version khác hoặc store đã đóng. View pinned vẫn đọc được sau khi store đóng; nó là metadata lịch sử, không cấp quyền I/O.

`update_status(update, expected_revision, now)` kiểm version, revision, payload và thời gian ngoài writer lock. Khi commit, store kiểm current envelope chưa bị writer khác thay rồi publish nguyên khối. Hai writer dùng cùng expected revision chỉ một writer được nhận; writer còn lại nhận status_revision_conflict. Status update không đổi topology/generation. Revision tăng từng bước, không reset/wrap; `next_status_revision` từ chối zero/max.

Lifecycle transition hỗ trợ Created → Starting → Running/Degraded → Stopping → Stopped, cùng các nhánh Failed và dừng sớm hợp lệ. Stopped/Failed không quay lại Running trong cùng store. Timestamp quan sát/progress không được lùi hoặc bị xóa để che quan sát cũ.

Store chỉ giữ current envelope, không tích lũy history. `close()` terminal và idempotent, gỡ current view và chặn publish mới. Không có I/O hoặc callback bên ngoài trong writer lock; reference cũ được giữ tới khi consumer thả. Registry/status không giữ lease/descriptor/thread; release owner vẫn giải phóng bus khi consumer còn giữ view.

## 6 Epoch Linux

`LinuxRuntimeEpochProvider` đọc 16 byte bằng getrandom với GRND_NONBLOCK, kiểm deadline/cancellation tại các checkpoint. Partial read được ghép; EINTR có giới hạn 32 lượt; lỗi entropy, đọc zero, kết quả quá dài hoặc epoch toàn zero đều fail. Không fallback timestamp/PID hay random mặc định khác. Header public có EntropySource để test fault một cách khai báo; provider mặc định dùng OS.

GRND_NONBLOCK tránh chờ entropy chưa sẵn sàng; syscall báo EAGAIN và provider trả failure. Xem [Linux getrandom manual](https://man7.org/linux/man-pages/man2/getrandom.2.html). Hash dùng [API EVP OpenSSL](https://docs.openssl.org/3.5/man3/EVP_DigestInit/), không có implementation SHA-256 riêng trong domain.

`EpochResult::successful()` kiểm epoch hợp lệ và không có error. Backend context ID của mock catalog là counter process-local riêng, không thay epoch. Epoch/generation và hash cũng không là security version OTA hoặc trusted board identity.

## 7 Lỗi và kiểm thử

Registry/status/store trả RegistryError có nhóm lỗi invalid_profile/resolution/status, required_resource_unavailable, physical_resource_conflict, registry_version_mismatch, status_revision_conflict/exhausted, already_published và store_closed. Không trả raw input hoặc exception message. EpochError phân biệt entropy unavailable, invalid epoch, invalid operation, deadline và cancellation. Profile hash failure tách khỏi validation diagnostic để không báo config sai khi backend hash lỗi.

Chạy từ root trên Linux/WSL2:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
./build/linux-debug/tests/sbk-edge-registry-tests
```

Lặp configure/build/CTest với linux-release và linux-asan. Test mới ở `tests/unit/config/hardware_profile_test.cpp`, `tests/unit/domain/hardware_registry_test.cpp` và `tests/unit/platform/hardware_registry_store_test.cpp`. Golden fixture hash được CMake tính độc lập từ raw file để giữ đúng line ending của checkout; SHA-256 empty/abc có golden vector riêng.

Các test bước 4 kiểm registry/status/hash/epoch, có 166/166 CTest pass trên snapshot đó; [hồ sơ bước 4](../releases/g0.2-step4-native.md) giữ source/artifact lịch sử. Bước 5 thêm Runtime engine/worker/heartbeat và 37 test, tổng 203/203 pass ba preset; xem [hồ sơ bước 5](../releases/g0.2-step5-native.md). Chưa có process runner/signals, IPC, target/HIL hoặc OTA/boot-health.
