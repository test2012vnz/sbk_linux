# Config owner — schema và admission PL06.3

Ngày 25/11/2026. **PL06.3A và B đã được duyệt/triển khai, hoàn thành CP2 native**. Hai schema/typed validator theo [technical A](../development/site-config-validation.md)/[report A](../releases/pl06.3a-site-config-native.md); Config owner/metadata 2/apply model theo [addendum B](config-owner-v2-contract.md), [technical](../development/config-owner.md) và [report B](../releases/pl06.3b-config-owner-native.md). Tài liệu cụ thể hóa [contract tổng](file-config-contract.md); daemon/field apply/reset vẫn chưa có.

## 1 Phạm vi và nguồn cấu hình

Manager là writer của cấu hình công trình. `libs/config` tạo DTO đã validate; `libs/storage` lưu generation; consumer nhận projection immutable theo version. Hardware profile, device-profile package, update-platform và secret store có owner riêng. Không sao chép inventory hoặc credential vào site config.

Bundle yêu cầu `site.json` và `network.json`. OP01.1 thêm `storage.json` v1 tùy chọn, cùng revision và manifest. Năm tên còn lại của catalog (`devices.json`, `vpn.json`, `schedules.json`, `time.json`, `access.json`) trả `unsupported` trong bundle này. [Chính sách volume và tương thích](../development/op01-history-storage.md).

Thêm nhóm về sau phải bổ sung schema/version, semantic validator, typed DTO/projection, required participant, compatibility và regression. Không thêm một JSON map tùy ý để vượt admission; không suy absent thành default có khả năng điều khiển.

## 2 Interface validator A

Đầu vào gồm danh sách `{name, bytes}` và `shared_ptr<const domain::HardwareProfile>` từ trusted composition. Bundle có hai tên bắt buộc và tối đa một `storage.json` theo mục 1. Loader từ chối tên trùng, đường dẫn và tên ngoài catalog hỗ trợ. Caller không gửi schema label, digest hardware hoặc cờ `validated=true` để tự xác nhận.

`SiteConfigLoader` trong namespace `sbk::edge::config` trả `SiteConfigLoadResult` gồm outcome (`valid`, `invalid`, `unsupported`, `capacity`, `internal_error`), diagnostics bounded và `shared_ptr<const ValidatedSiteBundle>` khi hợp lệ. Constructor của bundle được giữ private cho loader. Dữ liệu chỉ đọc gồm typed site/network/storage DTO, normalized documents và hardware-profile digest lấy từ profile đã kiểm. DTO public không lộ JSON library, Linux descriptor hoặc storage internals.

Loader không đọc filesystem, commit, kiểm quyền hay áp dụng mạng. Validation không chứng minh port đã hiện diện ngoài đời; resource resolution/admission trước apply vẫn bắt buộc. Chỉ declared inventory có trong HardwareProfile được dùng để kiểm tham chiếu. Schema được nhúng khi build, không tải `$ref` từ mạng hoặc đường dẫn do caller cung cấp.

Các `$id` v1 là `urn:sbk-edge:config:site:1`, `urn:sbk-edge:config:network:1` và `urn:sbk-edge:config:storage:1`. Metadata do loader sinh tương ứng `sbk.config.site`, `sbk.config.network` và `sbk.config.storage` với `schema_version="1"`. Payload v1 bắt buộc có `schema_version: 1`. Manager chuyển các document sang storage candidate. Khi reopen, owner đối chiếu label, payload version và hardware digest.

## 3 Giới hạn và normalization v1

| Đối tượng | Trần hiện tại |
| --- | --- |
| Document/bundle | `site.json` 4 KiB, `network.json` 64 KiB, `storage.json` tùy chọn 4 KiB, tổng tối đa 72 KiB |
| Parser riêng cho site config | Depth 16; 16384 event/bundle; decoded string tối đa 512 byte |
| Diagnostics | 32 mục; mỗi message 160 byte, location 128 byte |
| Ethernet | Tối đa 64 entry theo hard ceiling hardware schema; số thật lấy từ inventory |
| DNS static | Tối đa 4 địa chỉ IPv4 duy nhất mỗi interface |

Kiểm cả input bytes và normalized output theo trần từng document/tổng; whitespace hoặc Unicode escape không được làm lọt ngân sách sau decode/serialize. Invalid UTF-8, duplicate key ở mọi depth, trailing JSON, nesting/event/string quá trần đều bị từ chối trước khi tạo candidate. Parser budget độc lập hằng số hardware loader hiện tại; không đổi contract CLI/hardware.

Schema Draft 7 dùng exact object keys (`additionalProperties: false`) ở mọi tầng, không tự chèn default. `maxLength` của JSON Schema tính theo ký tự; giới hạn UTF-8 byte được kiểm riêng bằng semantic validator. [Đặc tả Draft 7](https://json-schema.org/draft-07/draft-handrews-json-schema-validation-01)

Normalization dùng object key có thứ tự, JSON indent 2 space và một LF cuối file, tương thích kiểu serialize của FileConfigStore hiện tại. Sort danh sách document theo tên và `ethernet` theo `port_id`; không sort DNS vì thứ tự thể hiện ưu tiên resolver. Không đổi case ID hoặc tự đổi vai trò port. `description: ""` được bỏ; các field optional khác giữ nghĩa absent theo contract dưới đây. Normalization lặp lại phải cho cùng bytes. Không gọi đây là canonical JSON theo một tiêu chuẩn ký số khác.

Diagnostic chỉ có code và location an toàn: field đã biết, tên nhóm đã allowlist và chỉ số bounded. Với key/file name lạ dùng placeholder, không echo key/value/payload hoặc nội dung exception của validator thư viện. Lỗi allocation/internal không được gán nhầm thành cấu hình hợp lệ hay `no_change`.

## 4 `site.json` v1

| Field | Kiểu và quy tắc |
| --- | --- |
| `schema_version` | Required, số nguyên 1 |
| `site_id` | Required, `null` khi chưa gán công trình, hoặc ASCII `[A-Za-z0-9][A-Za-z0-9_-]{0,63}` |
| `display_name` | Required, UTF-8 1–128 byte; không chỉ whitespace ASCII, không chứa NUL/C0/DEL |
| `description` | Optional, UTF-8 tối đa 512 byte; không chứa NUL/C0/DEL; chuỗi rỗng được bỏ khi normalize |

`site_id` là association với công trình, có phân biệt case; không thay board identity, store ID, cloud identity, semantic PointId hoặc UUID thiết bị. `null` là uncommissioned; empty string không hợp lệ. Giá trị non-null chưa chứng minh commissioning/control-ready.

Validator A chỉ kiểm giá trị. Owner B còn phải kiểm transition có authority: cho phép gán lần đầu `null` → site ID; đổi/xóa một association non-null bị chặn trong save thường, chờ workflow rebind hoặc hàm factory reset đã đặc tả riêng. Không tự tạo nhiều kiểu reset để xử lý trường hợp này. Timezone thuộc `time.json` về sau, không lưu lặp ở đây.

Ví dụ minh họa, chưa là fixture hoặc config runtime:

```json
{
  "schema_version": 1,
  "site_id": null,
  "display_name": "Gateway chưa gán công trình"
}
```

## 5 `network.json` v1

Root bắt buộc `schema_version: 1` và `ethernet: [...]`. Danh sách cover **đúng một lần từng Ethernet port ID** trong HardwareProfile, kể cả port disabled; profile không có Ethernet thì dùng mảng rỗng. Không dùng field count, interface index, model board hoặc tên Linux do người dùng nhập để chọn port.

| Trường hợp | Field hợp lệ trong entry |
| --- | --- |
| Disabled | `port_id`, `role: "disabled"`; cấm `ipv4` hoặc cấu hình ẩn còn sót |
| Enabled | `port_id`, `role: "wan"` hoặc `"lan"`, `ipv4` required |
| IPv4 DHCP | Chỉ `{ "mode": "dhcp" }`; cấm thông số static còn sót |
| IPv4 static | `mode: "static"`, `address`, `prefix_length` required; `gateway`, `dns` optional |

`port_id` có grammar/length giống ID hardware v1, phải tồn tại trong **Ethernet inventory**, không nhận RS485 ID. Role là chính sách mạng, không suy từ vị trí entry hoặc tên Linux. V1 hỗ trợ tối đa một Ethernet WAN; có thể nhiều LAN, không đồng nghĩa tự bridge. Mẫu hai cổng của dự án khai báo rõ một WAN/một LAN. Inventory một hoặc nhiều cổng vẫn dùng cùng logic; không auto-assign role bị thiếu. Không bắt mọi board có LAN bằng cách hard-code số cổng: yêu cầu có đường quản trị an toàn là admission/apply policy của deployment, trước khi cho mạng thực hoạt động.

### 5.1 IPv4 static và kiểm chéo

- Parser riêng nhận bốn octet thập phân 0–255, không leading zero; không nhận hostname, CIDR trong `address`, dấu hoặc whitespace. Chỉ dùng JSON Schema `format` là chưa đủ. Grammar địa chỉ theo [RFC 3986 §3.2.2](https://www.rfc-editor.org/rfc/rfc3986.html#section-3.2.2).
- `prefix_length` là số nguyên **1..30**, giới hạn sản phẩm v1; /31, /32 hoặc IPv6 cần scope sau, không diễn giải đây là giới hạn của chuẩn IP.
- Host address không thuộc 0.0.0.0/8, 127.0.0.0/8, multicast/reserved 224.0.0.0/3; không là network hoặc broadcast của subnet. Giữ link-local IPv4 nếu giá trị host hợp lệ; không ngầm biến nó thành Internet-ready.
- Gateway nếu có phải là host IPv4 hợp lệ cùng subnet, khác local address, không network/broadcast. Chỉ Ethernet WAN được có gateway. WAN không gateway vẫn biểu diễn được direct underlay, chưa có lời hứa default route.
- `dns` là danh sách có thứ tự tối đa 4 IPv4 resolver hợp lệ, không lặp; không nhận hostname hoặc secret. V1 chỉ nhận unicast theo cùng loại trừ dải đặc biệt ở trên. Không yêu cầu DNS cùng subnet interface.
- Các static interface enabled không trùng address và không có subnet chồng nhau, vì v1 chưa có bridge/VRF. Entry disabled không giữ địa chỉ để né kiểm chéo.
- DHCP lease/topology thực tế chỉ có ở apply; net-agent phải kiểm lại địa chỉ, overlap, route và zone. Validator desired không khẳng định đã có lease hay kết nối.

Ví dụ tham chiếu hai port có ID `eth_wan` và `eth_lan`; ID thực phải khớp hardware profile, không cố định hai tên này trong source:

```json
{
  "schema_version": 1,
  "ethernet": [
    {
      "port_id": "eth_wan",
      "role": "wan",
      "ipv4": { "mode": "dhcp" }
    },
    {
      "port_id": "eth_lan",
      "role": "lan",
      "ipv4": {
        "mode": "static",
        "address": "192.168.10.1",
        "prefix_length": 24
      }
    }
  ]
}
```

### 5.2 Những phần chưa được schema này cấp khả năng

Không có cấu hình DHCP server, firewall/listener, VLAN/bridge, IPv6, multi-WAN/failover, Wi-Fi/BT/4G hoặc IPsec trong schema đầu. DHCP ở đây là **client** IPv4 của interface. Lưu role LAN không tự mở Web/northbound vào zone đó. Lưu WAN không tự cấp route/firewall hoặc cho phép plaintext fallback khi IPsec mất. Các tính năng này vẫn nằm trong kế hoạch hệ thống, cần schema và backend net-agent/VPN riêng.

## 6 Mô hình owner B đã triển khai native

Chi tiết B được cụ thể hóa trong [addendum metadata/lifecycle/apply](config-owner-v2-contract.md) và [source plan B1–B3](../development/pl06.3b-config-owner-plan.md), hiện đang trình duyệt source. Addendum là nguồn quyết định chi tiết nếu đoạn overview ở đây chưa đủ.

Owner là thư viện `sbk::edge::config_owner` trong `apps/manager`, chưa là HTTP daemon. Một worker độc quyền gọi FileConfigStore; thread khác submit request bounded hoặc acquire view lease có ngân sách; private atomic giữ OwnerView immutable. Một view chứa desired version/typed snapshot và trạng thái nhất quán; không publish hai atomic rời khiến status và config lệch nhau. I/O, validation và callback ngoài không chạy dưới state/queue lock.

Giới hạn hẹp cho hai schema đầu: một mutation in-flight, 4 pending, tổng serialized bytes pending + in-flight tối đa 512 KiB. Đây là giới hạn chặt hơn ceiling 16 MiB của catalog tổng PL06.1; không phải RSS bound. Mailbox receipt/control riêng tối đa 8 mục, mỗi mục 1 KiB; có ưu tiên và quota chống đói mutation. Stop qua cờ/token riêng, không cần chỗ trong queue. Decoded DTO/allocator, retained snapshots và completion handles cần ledger/lifetime riêng trước source B.

Lifecycle one-shot: created → starting → running → stopping → stopped; lỗi thật có trạng thái failed cùng primary reason và cờ worker-stopped riêng. Stop trước start có nghĩa xác định, không để partial start tạo queue không có worker. Không biến genuine I/O failure thành cancel chỉ vì stop đến cùng lúc. Future/completion hoàn tất đúng một lần, không callback vào object đã chết.

`request_stop()` không chờ filesystem. `wait_stopped(deadline)` có thể timeout nhưng vẫn báo stopping; không detach/kill worker đang fsync. Destructor join theo lifetime contract; deadline không cam kết ngắt syscall kernel. Cancellation trước publication có thể trả cancelled/not-committed; sau publish phải giữ outcome saved/indeterminate đúng storage, không trả false rollback.

### 6.1 Bootstrap và authority

1. Trusted composition cung cấp store root/binding, HardwareProfile immutable, policy và participant catalog. Không nhận đường dẫn/cờ factory/role từ JSON để cấp quyền.
2. Open/reconcile backend; chỉ khi state `ready` mới dùng snapshot làm desired authoritative. `current()` còn cache lúc backend không ready không chứng minh disk active.
3. Kiểm labels, schema nghiệp vụ, hardware digest và group set trước publish typed view. Schema/nhóm mới không hỗ trợ thì giữ bytes, chặn ghi; không strip unknown rồi overwrite.
4. Thiếu/hỏng store không tự initialize. Initialize chỉ qua provisioning authority với bộ document đã validate riêng; defaults không cứu corruption. Test defaults của PL06.2 với label `lab.site` không tự trở thành config công trình hợp lệ.
5. Auth do trusted backend/context cấp, deny mặc định; kiểm trước queue và trước mutation. Admission lease giữ hardware/profile/policy ổn định qua commit. Revoke sau khi đã bắt đầu bước durable không được giả vờ undo commit.

Schema A không đưa authority vào payload; sealed DTO giảm khả năng bỏ qua validation trong composition, không thay authorization hoặc isolation của tiến trình.

### 6.2 Save và retry

```text
trusted request -> bounded admission -> worker
  -> parse/validate đúng schema + hardware binding
  -> recheck authority cho request/query kết quả
  -> kiểm operation đã nhớ và request digest
       cùng operation/body: trả kết quả lịch sử, giữ desired hiện hành
       cùng operation/khác body: conflict
  -> với operation mới: recheck authority/transition/CAS/admission
  -> FileConfigStore.commit -> publish OwnerView theo backend state
  -> saved/pending hoặc outcome lỗi có recovery gate
```

Phải xử lý retry trước các check transition/CAS mới có thể từ chối request đã lưu thành công. Không chỉ nhìn `operation_status == saved` rồi chấp nhận body bất kỳ: dùng đường dedup có kiểm request digest của FileConfigStore. Kết quả operation cũ có thể mang version cũ trong khi snapshot là bản hiện hành; không gắn hai identity thành một hoặc apply lại payload lịch sử. Unknown operation từ backend hiện mang outcome `not_initialized`; owner map thành `operation_unknown`, không coi đây là first boot.

Khi backend yêu cầu reconcile/recovery, chặn mutation; chỉ trả thông tin operation/read-status phù hợp. Saved nhưng terminal journal lỗi vẫn là saved với recovery gate, không viết cấu hình cũ để “hoàn tác”. `no_change` không tăng revision hoặc ghi định kỳ. Deadline dùng monotonic, không UTC.

### 6.3 Saved, applied, confirmed

Save thành công chỉ publish desired và pending. Apply là transaction riêng, tối đa một/binding, có trusted participant/session catalog; thiếu participant thì unavailable/pending, không tự báo applied. Receipt test adapter phải được khai báo rõ tới khi có IPC thật.

Receipt phải bind manager instance, apply ID, đầy đủ ConfigVersion, participant ID/epoch, sequence và kết quả. Duplicate/stale/wrong-session không nâng health. Partial failure giữ per-owner reason và maintenance gate; không biến enqueue/sent thành physical applied. Khi đang apply, chặn save có thể xung đột trong baseline đầu.

Sau owner restart, applied là unknown tới fresh receipts; confirmed persisted chỉ là lịch sử. Chỉ mark confirmed sau đủ required receipts và health/confirmation policy. Network probation/rollback thực, IPC distribution và control readiness vẫn là scope sau. Dispatcher là bounded nonblocking mailbox, không transport I/O trong owner worker. Control intent luôn qua Runtime arbitration.

OP02 thêm `OwnerOptions::completion_observer` tùy chọn, mặc định null. Sau khi
`OwnerResult` có `store_state`, Owner gọi observer ngoài state lock trước khi
hoàn tất job. Adapter opt-in chỉ chuyển `confirm` đã lưu bền vững thành DTO
revision/UTC vào mailbox hữu hạn; SQLite do worker riêng ghi. Event journal là
projection chẩn đoán, không thay POSIX config journal hoặc trạng thái applied
hiện tại. Xem [contract OP02 Manager](../../apps/manager/observability/README.md).

### 6.4 Metadata và retention đã mở rộng ở B

FileStore format 1 không có actor/source/trace metadata. B bổ sung audited store/manifest/journal 2 và trusted change context theo [addendum](config-owner-v2-contract.md), explicit upgrade/reader floor, digest/idempotency và replay/reconcile. Không đặt sidecar ngoài layout store hoặc audit trong site.json; legacy không được bịa attribution mới.

Storage đã expose retention cache immutable và operation-info; owner dùng chúng để publish active/confirmed/pins cùng config/status. [Technical B](../development/config-owner.md) mô tả bounded pools qua restart và receipt/confirm model; [report](../releases/pl06.3b-config-owner-native.md) ghi regression/migration/fault/TSan thực tế của B1–B3.

## 7 Tương thích và OTA

PL06.3A không đổi FileStore format, hardware schema, IPC wire hoặc dependency pin. Adapter sau này chuyển normalized DTO sang storage candidate; không tạo dependency `libs/config` → `libs/storage` hoặc ngược lại chỉ để tái sử dụng một struct.

Version payload/metadata/schema khác software release version. Owner cũ gặp nhóm/version mới giữ dữ liệu và chặn mutation thay vì giảm cấp; chiến lược read-only/export có quyền được chốt ở boundary API sau. Migration có authority và software/data binding riêng, không tự sửa generation immutable tại open. Rollback cần giữ phần mềm đọc được generation/schema được bind; rootfs rollback đơn thuần chưa đủ.

Việc tạo schema mới không sửa/migrate những fixture generic của storage. Hai nhóm đầu không có secret; schema nhóm sau dùng logical secret reference và projection theo quyền, không mở raw generation qua IPC. Quản lý offline vẫn sửa **candidate** rồi import qua cùng validator/CAS, không sửa active generation hoặc watcher tự apply.

## 8 Tiêu chí và bằng chứng

PL06.3A có golden normalized bytes, multi-board inventory, positive/negative schema/semantic và bounded parser/diagnostic tests. B có serialized writer/CAS/retry/current/stop/restart/fault/receipt regression và TSan theo [kế hoạch đã duyệt](../development/pl06.3b-config-owner-plan.md). Kết quả cụ thể theo các report, không coi nội dung contract là bằng chứng test.

Kết quả theo [report A](../releases/pl06.3a-site-config-native.md), [storage PL06.2](../releases/pl06.2-file-config-native.md) và [owner B](../releases/pl06.3b-config-owner-native.md). Apply B là model dùng test participants; chưa chứng minh daemon Manager/IPsec/field apply/reset/OTA hoặc QEMU/board/HIL.
