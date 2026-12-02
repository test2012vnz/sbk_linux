# OTA U3C2C1: metadata cấu hình từ owner Manager

Triển khai ngày 01/12/2026 theo [kế hoạch target/catalog](ota-target-catalog-plan.md). Đây là API **in-process** lấy metadata tại worker, chưa là catalog IPC tổng hợp hoặc quyền cài OTA. [Native verifier](ota-native-release-verifier.md) chỉ chứng minh nội dung ký; cả hai vẫn cần actual target, completeness, maintenance và admission.

## Dữ liệu và quyền sở hữu

`storage::describe_config_snapshot()` chiếu `FileConfigSnapshot` của owner thành `ConfigCatalogMetadata`: `ConfigVersion` đầy đủ (store/binding/epoch/revision/generation), hardware/content SHA256, định dạng manifest generation, định dạng writer/retention hiện tại và danh sách name/schema_id/schema_version sắp theo tên. Hàm kiểm ID/digest/format và closed set tám tên document dùng chung với FileConfigStore; không đọc, hash lại hoặc sao chép document body. Mỗi chuỗi schema tối đa128 ký tự, tối đa8 document.

Hai số format khác nhau có chủ đích: nâng audit metadata lên v2 có thể giữ nguyên generation manifest v1 và ConfigVersion. Generation manifest nhận1..2; store control/retention nhận1..3 (control v3 là reset protocol hiện có), store không nhỏ hơn generation. Không dùng các số này thay cho toàn bộ storage schema/read-floor: journal, reset và compatibility của fallback reader vẫn phải được mô tả riêng. Đây cũng không là kiểm integrity mới trên disk; metadata dựa trên snapshot immutable đã được owner mở/validate.

`manager::ConfigCatalogSample` immutable chứa metadata, producer instance, sequence tăng trên worker và `sampled_at` gốc kiểu `steady_clock::time_point`. Restart owner tạo producer mới; sequence của read không làm tăng status/store revision. Consumer giữ nguyên timestamp/sequence, không đổi thành thời gian nhận hoặc tự gia hạn freshness khi đọc lại. Sample không chứa actor, document bytes, credential hoặc callback tới owner.

## API, deadline và lỗi

- Primary: append `OwnerAction::inspect_storage` (giữ giá trị action cũ), submit theo completion/control queue hiện có. Quyền này được authorize riêng; quyền `read_view` không tự cấp quyền inspect. Có thể truyền expected ConfigVersion. Worker yêu cầu readiness/store/retention/hardware nhất quán, kiểm stop/deadline/lease và authorize lại trước khi trả; kiểm deadline lần nữa sau callback authorize cuối.
- Polling: `PollingConfigOwner::inspect_storage(deadline, expected)` trả future `OwnerResult`, chạy trên cùng worker và queue bốn pending job hiện có. Đây là API trusted in-process; chưa mở quyền IPC cho peer. Deadline clamp tối đa5s; request đã hết hạn bị hủy ngay, request chờ sau I/O bị hủy khi worker trở lại. Reset fence hoặc view/store không nhất quán không trả catalog.
- Thành công trả `OwnerOutcome::loaded` cùng `catalog` và version. CAS lệch trả conflict; queue/sample credit đầy trả busy; timeout/stop trả cancelled; không ready/reset trả unavailable hoặc busy theo owner; hết sequence trả revision_exhausted. Lỗi cấp phát khi capture trả capacity, không làm mất view đang chạy chỉ vì một read thất bại.

Mỗi owner có pool tối đa8 sample còn được giữ, độc lập với completion handle. Thả completion mà vẫn giữ sample không hoàn credit; thả sample cuối hoàn credit. Credit state là shared state riêng, nên sample còn sống sau khi owner đã dừng/hủy vẫn an toàn. Không thêm thread/listener/store writer, không tăng cap bốn generation và không pin generation vật lý trên disk.

Worker bị kẹt không thể đáp capture bằng published cache từ thread socket. Timestamp chỉ được lấy khi chính worker thực hiện read. Tuy nhiên đây vẫn là snapshot tại một thời điểm: config/reset có thể đổi sau completion. Bước prepare/admission phải kiểm lại CAS/producer/reset và bảo vệ generation; không dùng shared sample làm maintenance grant hoặc bằng chứng disk pin.

## Tương thích và kiểm thử

Không đổi schema persistent, protocol/wire tag, network policy, topology, public IPC role hoặc release requirement. C++ API cùng codebase phải build lại vì OwnerResult được thêm trường; chưa tuyên bố ABI nhị phân độc lập. API không tự suy số cổng, không thêm default A/B capability cho QEMU direct-kernel.

CP0: projection3, primary6, polling2 và reset fence1 đạt12/12. CP1 Debug: toàn bộ primary83, polling10, Manager IPC56 và FileConfigStore101 đạt250/250; projection3 đạt riêng, tổng253 case component không skip/failure. Regression bao gồm worker thật bị chặn trong save, deadline qua final authorization, CAS/quyền, giữ8 sample, sample sống qua owner destruction, restart producer và generation format1/writer format2 sau upgrade.

Evidence ở `build/evidence/ota-u3c2c1-manager-catalog/verification.json`. Strict ASan/UBSan12/12 và Clang19 TSan12/12 đạt cho projection/capture/reset liên quan, không suppression hoặc skip. Manager development executable ARM64 Release đã compile/link và xác nhận ELF AArch64; chưa chạy guest scope này. Không công bố guest runtime/board/HIL pass từ native test hoặc cross-build. Không chạy lại full Debug1082 cho bước component nhỏ; CP2 tích hợp IPC/admission sẽ có kiểm thử riêng.

Kế tiếp: C2C2 negotiation/role và metadata projection qua Manager IPC, bảo toàn original worker progress và provenance; sau đó actual target/completeness/time-policy/archive lineage. Catalog chưa đầy đủ phải blocked/unknown, không được bỏ owner thiếu khỏi danh sách required để qua admission. Tunnel/board và real boot A/B vẫn ngoài checkpoint này.

Ghi chú sửa tại C2C2C: integration sau factory reset phát hiện C1 nhầm store format chỉ≤2, dù StoreRetentionView đã xuất control format3. Đã thêm regression tái hiện thất bại trên projection và real ConfigOwner reset/reopen trước fix; sửa nhận format3 đã tồn tại, format4 vẫn reject, không migration persistent hoặc đổi descriptor. Kết quả C1 ở trên là checkpoint lịch sử; xem [C2C2C](ota-config-catalog-ipc.md#c2c2c-manager-executable-và-updater-typed-client) cho source/evidence sau sửa.
