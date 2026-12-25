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

Constructor mặc định biên dịch ba schema v1 nhúng một lần. Constructor có `NetworkSchemaSupport::v1_and_v2` biên dịch thêm schema network v2. Schema hỏng ở build gây exception khi khởi tạo. Các lần load dùng lại validator. Không có schema resolver mạng hoặc file bên ngoài. Constructor của loader không tạo writer/worker.

Khi valid, result giữ `shared_ptr<const ValidatedSiteBundle>` sở hữu typed site/network/storage DTO, normalized document bytes và hardware digest. Private constructor chỉ loader gọi sau tất cả bước kiểm. Getter trả const reference. Bundle sở hữu DTO và normalized bytes, nên caller có thể giải phóng input và profile sau khi gọi. Public API không lộ nlohmann hoặc storage internals.

## Schema và giá trị

Hai tài liệu bắt buộc là `site.json` và `network.json`. Tài liệu `storage.json` tùy chọn được nhập theo [OP01.1](op01-history-storage.md). Metadata v1 do loader cấp là `sbk.config.site`, `sbk.config.network` và `sbk.config.storage`, cùng version `"1"`. Mỗi tên xuất hiện tối đa một lần. Hardware digest lấy từ profile đã cung cấp. Payload `schema_version` phải là integer token thuộc phiên bản được constructor hỗ trợ. Token float, string hoặc boolean trả invalid. Integer version chưa bật trả unsupported. [Site](../../schemas/site.schema.json) · [Network](../../schemas/network.schema.json) · [Storage](../../schemas/storage.schema.json).

Site required `site_id` nullable và `display_name`, optional `description`. ID phân biệt case, 1–64 ASCII alphanumeric/underscore/hyphen, ký tự đầu alphanumeric; null biểu diễn chưa gán site. Display name tối đa 128 UTF-8 byte, không rỗng/chỉ space ASCII. Description tối đa 512 byte; cả hai không có NUL/C0/DEL. `description: ""` được bỏ. Không thực hiện association transition hoặc cấp authority từ site ID.

Network cover mọi Ethernet port trong HardwareProfile đúng một lần bằng `port_id`; không rẽ nhánh board model hoặc infer role theo index. Tối đa 64 entry; profile zero Ethernet yêu cầu mảng rỗng. Disabled cấm `ipv4`; WAN/LAN cần `ipv4`. Tối đa một WAN, có thể nhiều LAN/zero WAN/all disabled theo desired; deployment admission và đường quản trị an toàn cần owner/net-agent sau này.

IPv4 DHCP chỉ nhận `mode=dhcp`, nghĩa DHCP **client**. Static required address/prefix, optional gateway/DNS. Prefix integer token 1..30; kiểm lại range trước shift mask. Địa chỉ nhận bốn octet decimal canonical, không leading zero/hostname/CIDR/whitespace, loại 0/8, 127/8, 224/3. Local/gateway không là network hoặc broadcast của subnet; gateway chỉ WAN, cùng subnet và khác local. Link-local host được biểu diễn, không đồng nghĩa kết nối Internet.

DNS tối đa bốn unicast IPv4 duy nhất, giữ thứ tự ưu tiên, không bắt cùng subnet. DTO dùng optional vector để giữ khác biệt absent/explicit empty array; normalized bytes giữ khai báo này, không tự điền DNS/gateway. Static enabled interfaces không trùng/chồng subnet; DHCP lease/route thực chưa được biết ở validation.

Các schema v1 dùng exact keys ở mọi tầng. Storage áp mặc định ở typed view và giữ nhóm/field vắng mặt trong normalized documents. VLAN/bridge/VRF/IPv6, multi-WAN/failover, DHCP server, Wi-Fi/BT/4G/IPsec không nằm trong network v1. Năm nhóm catalog chưa đăng ký cho bundle này trả unsupported.

## Network v2 của VP02.1

Loader opt-in dùng [network v2](../../schemas/network-v2.schema.json) và trả `network.json` với label `sbk.config.network`/`"2"`. `NetworkConfig::policy_v2` hiện diện cho v2, kể cả policy chỉ chặn. `site.json` vẫn là v1. Manager mặc định dùng v1. VP02.2 nối loader opt-in vào ConfigOwner lab và tái dùng validator ngữ nghĩa cho projection v2 dựng từ DTO. Consumer đối chiếu membership với hardware inventory riêng. [Technical Manager](manager-config-ipc.md#network-v2-của-vp022).

| Trường | Hành vi validator |
| --- | --- |
| `ethernet` | Cùng shape và kiểm inventory như v1. WAN được khai báo static hoặc DHCP. Tunnel và rule LAN → WAN yêu cầu binding LAN static để kiểm source subnet. Net-agent sẽ xác minh lease WAN thực tế trước apply. |
| `firewall.protected_destinations` | Tối đa 16 CIDR IPv4 canonical, disjoint với nhau, static WAN/LAN và các dải `0/8`, `127/8`, `224/3`. `0.0.0.0/0` bị từ chối. Một danh sách duy nhất biểu diễn policy chặn và remote selector. |
| `firewall.local`, `firewall.forwarding` | Tối đa 32 rule mỗi nhóm, TCP/UDP có cổng đích integer `1..65535`. Kiểm port ID và role, source của forwarding nằm trong LAN đã bind. Peer/destination của rule thường không được chồng lên protected CIDR. Hai rule forwarding chồng range trên cùng đường, giao thức và cổng phải đồng nhất `masquerade`. |
| `ipsec` | `null` biểu diễn policy chưa có tunnel. Object chọn một tunnel, một WAN, một LAN, peer IPv4 literal, identity dạng FQDN chữ thường và proposal `ikev2-aes256gcm-sha256-ecp256`. Peer tránh các mạng protected, mạng LAN và địa chỉ WAN không dùng được. Peer ngoài WAN static subnet cần gateway. Khi `enabled=true`, bắt buộc cả `credential_ref` và `trust_ref` là ID theo grammar của port ID. `enabled=false` nhận cả hai ID hoặc vắng cả hai. Giữ danh sách protected ở cả hai trạng thái. |
| `firewall.vpn_acl` | Tối đa 32 rule theo `gateway_input`, `gateway_output`, `lan_to_peer`, `peer_to_lan`. Remote CIDR phải nằm trong một protected prefix, phía local phải nằm trong LAN static đã bind. Hai hướng gateway kiểm đúng IP LAN của gateway dạng `/32`. TCP/UDP cần cổng đích, ICMP echo dùng `icmp_echo`. `ipsec: null` yêu cầu danh sách VPN ACL rỗng. |

Các mảng policy là tập hợp và được sắp theo thứ tự DTO trước khi chuẩn hóa, cùng encoder JSON indent 2/LF của v1. Từ chối key lạ, phần tử trùng, port số thực và CIDR có host bits hoặc leading zero. Trần file và parser hiện có tiếp tục áp dụng. Các lỗi thuộc policy chỉ báo đường dẫn cố định, giữ tham chiếu credential và input thô ngoài diagnostics. Selector và ACL đã validate là desired config. Kiểm hành vi chặn packet trên kernel thuộc VP02.3–.4.

CP1 WSL Debug ngày 27/11/2026 đạt **64/64** ca `site_config` và **2/2** smoke `ConfigOwner`. Schema Ethernet v2 khớp các định nghĩa v1. Fixture chuẩn hóa v2 và ca 64 Ethernet kiểm khả năng đọc lại canonical bytes và trần file. Xem log và JUnit local ở `build/evidence/vp02-1/`. [Checkpoint VP02.1](vp02-ipsec-integration-plan.md#6-kết-quả-vp021-ngày-27112026).

## Bounded parsing và lỗi

| Giới hạn | Hành vi |
| --- | --- |
| Site/network/storage input | 4 KiB / 64 KiB / 4 KiB, bằng trần được nhận nếu còn hợp lệ |
| Normalized output | Kiểm lại từng trần và tổng tối đa 72 KiB trước tạo bundle |
| Input list | Trên 8 entry trả capacity ngay. Bundle hợp lệ có hai hoặc ba tài liệu. |
| Parser | Depth 16, tổng 16384 callback event cho cả bundle, decoded key/string tối đa 512 byte |
| Diagnostics | Tối đa 32; message literal dưới 160 byte, location allowlisted dưới 128 byte |

Trần parser độc lập hardware loader. Parse dùng `string_view` trực tiếp và từ chối byte NUL thô trong mọi tài liệu đã gửi. Invalid UTF-8, trailing JSON và numeric parse overflow cùng trả `malformed_json`. Key trùng được kiểm sau decode kể cả escape alias và nested object. Cấu trúc sâu, quá nhiều event hoặc string vượt trần trả `capacity`.

| Outcome | Ví dụ |
| --- | --- |
| valid | Có bundle, diagnostics rỗng |
| invalid | Thiếu/trùng document, null profile, malformed/duplicate JSON, field/type/semantic sai |
| unsupported | Tên nhóm chưa hỗ trợ hoặc integer payload version chưa bật |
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
