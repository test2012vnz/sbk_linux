# Site/network config validation — PL06.3A

Ngày 25/11/2026. Triển khai trong scope PL06.3A mục 2–5 đã được người dùng **duyệt**. [Contract](../architecture/config-owner-contract.md) ghi cả thiết kế owner về sau; tài liệu này chỉ mô tả validator in-memory thực tế trong `sbk::edge::config`. Kết quả kiểm thử và source snapshot nằm ở [báo cáo native](../releases/pl06.3a-site-config-native.md).

## API và ownership

Public header [site_config.hpp](../../libs/config/include/sbk_edge/config/site_config.hpp) chứa limits, typed DTO, diagnostics/result và `ValidatedSiteBundle`; [site_config_loader.hpp](../../libs/config/include/sbk_edge/config/site_config_loader.hpp) chứa `SiteConfigLoader`.

```cpp
SiteConfigLoadResult SiteConfigLoader::load(
    std::span<const SiteConfigInput> documents,
    std::shared_ptr<const domain::HardwareProfile> hardware_profile) const;
```

`SiteConfigInput` chỉ có borrowed `{name, bytes}` cho thời gian gọi. Loader không đọc file, gọi OS/network, authorize, save hoặc apply. HardwareProfile phải được tạo qua hardware loader hiện có; null profile bị từ chối. Validator không xác nhận tài nguyên vật lý đang tồn tại.

Loader constructor biên dịch hai schema nhúng một lần; schema hỏng ở build là exception khi khởi tạo. Các lần load dùng lại validator. Không có schema resolver mạng hoặc file bên ngoài. Constructor/copy của loader không tạo writer/worker; không công bố thread-safety guarantee mới cho việc dùng chung một instance.

Khi valid, result giữ `shared_ptr<const ValidatedSiteBundle>` sở hữu typed site/network DTO, normalized document bytes và hardware digest. Private constructor chỉ loader gọi sau tất cả bước kiểm. Getter trả const reference, snapshot không giữ view vào input hoặc cần giữ profile sống. DTO chứa giá trị riêng; sửa bản copy DTO không sửa bundle. Public API không lộ nlohmann hoặc storage internals.

## Schema và giá trị

Hai schema Draft 7 là [site](../../schemas/site.schema.json) và [network](../../schemas/network.schema.json). Mỗi bundle bắt buộc đủ đúng hai tên một lần, không nhận path/label từ caller. Metadata output cố định: `site.json` → `sbk.config.site`/`"1"`, `network.json` → `sbk.config.network`/`"1"`; hardware digest lấy từ profile đã cung cấp. Payload `schema_version` phải là integer token 1; `1.0`, string hoặc boolean bị từ chối. Integer version khác 1 trả unsupported.

Site required `site_id` nullable và `display_name`, optional `description`. ID phân biệt case, 1–64 ASCII alphanumeric/underscore/hyphen, ký tự đầu alphanumeric; null biểu diễn chưa gán site. Display name tối đa 128 UTF-8 byte, không rỗng/chỉ space ASCII. Description tối đa 512 byte; cả hai không có NUL/C0/DEL. `description: ""` được bỏ. Không thực hiện association transition hoặc cấp authority từ site ID.

Network cover mọi Ethernet port trong HardwareProfile đúng một lần bằng `port_id`; không rẽ nhánh board model hoặc infer role theo index. Tối đa 64 entry; profile zero Ethernet yêu cầu mảng rỗng. Disabled cấm `ipv4`; WAN/LAN cần `ipv4`. Tối đa một WAN, có thể nhiều LAN/zero WAN/all disabled theo desired; deployment admission và đường quản trị an toàn cần owner/net-agent sau này.

IPv4 DHCP chỉ nhận `mode=dhcp`, nghĩa DHCP **client**. Static required address/prefix, optional gateway/DNS. Prefix integer token 1..30; kiểm lại range trước shift mask. Địa chỉ nhận bốn octet decimal canonical, không leading zero/hostname/CIDR/whitespace, loại 0/8, 127/8, 224/3. Local/gateway không là network hoặc broadcast của subnet; gateway chỉ WAN, cùng subnet và khác local. Link-local host được biểu diễn, không đồng nghĩa kết nối Internet.

DNS tối đa bốn unicast IPv4 duy nhất, giữ thứ tự ưu tiên, không bắt cùng subnet. DTO dùng optional vector để giữ khác biệt absent/explicit empty array; normalized bytes giữ khai báo này, không tự điền DNS/gateway. Static enabled interfaces không trùng/chồng subnet; DHCP lease/route thực chưa được biết ở validation.

Exact keys ở mọi tầng; không giữ field lạ hoặc default injection. VLAN/bridge/VRF/IPv6, multi-WAN/failover, DHCP server, Wi-Fi/BT/4G/IPsec không nằm trong hai schema đầu. Sáu nhóm catalog chưa đăng ký trả unsupported; kế hoạch các tính năng đó vẫn giữ nguyên, chưa có network backend do schema này.

## Bounded parsing và lỗi

| Giới hạn | Hành vi |
| --- | --- |
| Site/network input | 4 KiB / 64 KiB, bằng trần được nhận nếu còn hợp lệ |
| Normalized output | Kiểm lại từng trần và tổng 68 KiB trước tạo bundle |
| Input list | Trên 8 entry trả capacity ngay; trong trần vẫn chỉ hai tên được hỗ trợ |
| Parser | Depth 16, tổng 16384 callback event cho cả hai file, decoded key/string tối đa 512 byte |
| Diagnostics | Tối đa 32; message literal dưới 160 byte, location allowlisted dưới 128 byte |

Trần parser độc lập hardware loader. Parse dùng `string_view` trực tiếp và từ chối byte NUL thô trong cả hai tài liệu trước parser. Invalid UTF-8, trailing JSON và numeric parse overflow cùng trả `malformed_json`. Key trùng được kiểm sau decode kể cả escape alias và nested object. Cấu trúc sâu, quá nhiều event hoặc string vượt trần trả `capacity`.

| Outcome | Ví dụ |
| --- | --- |
| valid | Có bundle, diagnostics rỗng |
| invalid | Thiếu/trùng document, null profile, malformed/duplicate JSON, field/type/semantic sai |
| unsupported | Tên nhóm chưa hỗ trợ hoặc integer payload version khác 1 |
| capacity | Input list/bytes/parse work hoặc normalized output quá trần |
| internal_error | Allocation/library exception ngoài lỗi input đã phân loại; không có bundle, có thể không có diagnostic |

Mọi failure không tạo bundle. Schema error handler chỉ báo document name và generic message, không đưa pointer/message/instance của upstream ra ngoài. Semantic location chỉ dùng field đã biết và bounded array index, không echo ID hoặc value. Exception nội bộ không được ghi thành lỗi input hay `no_change`. Allocation-failure outcome đã có đường xử lý, chưa có fault injection global allocator trong scope kiểm thử này.

## Normalization và tương thích

Object keys sort theo JSON representation hiện có, serialize indent 2 + một LF cuối file. Documents sort theo tên (`network.json` trước), Ethernet sort theo port ID. Một thứ tự sắp xếp theo port ID được dùng chung cho DTO và JSON chuẩn hóa. Kiểm topology giữ thứ tự đầu vào để báo đúng vị trí lỗi, và DNS giữ thứ tự ưu tiên khai báo. Normalization lặp cho cùng bytes, được kiểm bằng golden fixtures.

Validator không cấp revision/no-change; Manager adapter sau này chuyển documents sang FileConfigCandidate, rồi storage quyết CAS/dedup. Không thêm dependency config → storage hoặc ngược lại. FileStore format 1, hardware schema/loader, Runtime/IPC và dependency pins giữ nguyên. Generic storage fixture `lab.site` không tự được admit là site config.

Validator trả lỗi với unknown schema. ConfigOwner kiểm lại schema và hardware binding khi mở hoặc reconcile store trước khi công bố view usable. Việc đổi schema tương lai cần migration và reader floor tương thích với rollback. [ConfigOwner](config-owner.md) · [Contract OTA](../architecture/service-evolution-ota.md).

## Build và kiểm tra

Target mới `sbk-edge-site-config-tests` và label CTest `site_config`; thêm vào development build hiện có. Ví dụ từ root Linux sau configure:

```sh
cmake --build build/linux-debug --target sbk-edge-site-config-tests -j 2
ctest --test-dir build/linux-debug -N -L site_config
ctest --test-dir build/linux-debug -L site_config --no-tests=error
```

Fixtures dưới `tests/fixtures/config/site/` chỉ là lab: site/network input, normalized golden và hardware hai Ethernet. Test dùng HardwareConfigLoader để dựng thêm inventory 0/1/4/64 và kiểm 64 static interface/DNS; không mở adapter mock/driver thật hoặc cổng mạng.

Local `.gitattributes` trong thư mục fixture ép `*.normalized.json` dùng LF khi checkout, kể cả Windows Git có `core.autocrlf=true`; byte golden phải khớp serializer. Không thay EOL policy toàn repo. Rule được kiểm bằng `git check-attr`; thêm checkout metadata sau CP2 không đổi bytes source/schema/fixture hoặc executable đã kiểm nên dùng lại kết quả native.

CP0/CP1 chạy executable gộp cho vòng nhanh và hardware-loader/profile smoke lân cận. ASan/UBSan subset kiểm parser/DTO boundary; CP2 full Debug một lần và Release component. Không thêm thread/TSan job hoặc lặp full Release/ASan matrix. Chỉ [report native](../releases/pl06.3a-site-config-native.md) ghi kết quả đã chạy; ví dụ lệnh không thay evidence.
