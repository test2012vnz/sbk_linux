# VP03.3B.1 — Transport VICI cho credential

Ngày 28/11/2026. Đây là adapter opt-in cho Linux lab, chưa phải đường tích hợp production.

## Trách nhiệm và giới hạn

`ViciLab` cung cấp bốn thao tác có kiểu dữ liệu: nạp private key, nạp chứng thư/CRL, đọc inventory key do VICI đang giữ và gỡ key theo ID. Adapter dùng lại socket Unix, peer PIDFD, namespace và cặp `socket_epoch`/`peer_epoch` đã pin. Mỗi client chỉ chạy một request đồng bộ tại một thời điểm. Adapter không quyết định route, firewall, activate generation hoặc quyền provision.

| Dữ liệu | Giới hạn và quy tắc |
| --- | --- |
| Private key | Binary view mượn đồng bộ, 1–32 KiB. Chỉ algorithm RSA hoặc ECDSA. Caller giữ buffer và chịu trách nhiệm xóa; credential store hiện dùng `CredentialKeyBuffer` đã có cleanup. |
| Chứng thư/CRL | Binary view mượn đồng bộ, 1–16 KiB. Leaf ánh xạ `X509/NONE`, issuer `X509/CA`, CRL `X509_CRL/NONE`. |
| ID key | Chính xác 40 ký tự hex thường. Chỉ có ý nghĩa trong epoch trả kèm. Inventory tối đa 8 ID, sắp thứ tự và từ chối ID sai/trùng/quá số lượng. |
| Kết quả | Chỉ mã trạng thái, epoch và ID key. Không giữ `errmsg`, private bytes hoặc chuỗi trả lời thô của daemon. |

`ViciLab::request()` vẫn phục vụ các thao tác VICI lab không chứa credential, như `get-conns`. Nó từ chối `load-key`, `load-cert`, `get-keys`, `unload-key` để không có đường JSON song song với API typed. Các call site credential trong probe đã chuyển sang API mới.

## Trạng thái và reconcile

| Status | Ý nghĩa |
| --- | --- |
| `ok` | ACK hợp lệ, hoặc inventory đã kiểm tra. Nạp key phải có đúng một ID hợp lệ. |
| `rejected` | Daemon trả `success=no` theo cấu trúc hợp lệ. Error text không được đưa ra ngoài. |
| `invalid_input` | Kiểu, độ dài hoặc ID đầu vào không hợp lệ; không gửi request. |
| `unavailable` | Không có connection dùng được, request khác đang chạy hoặc không tạo được builder. |
| `cancelled` | Deadline/điều kiện tiếp tục đóng trước khi queue; builder được hủy và không có tác động từ command. |
| `reconcile_required` | Request đã queue nhưng timeout, peer mất, ACK lỗi hoặc phản hồi sai dạng. Socket hiện tại bị đóng; không retry mù. Tạo phiên đã xác thực lại rồi hỏi inventory/reconcile trước thao tác tiếp. |

Kết quả `ok`/`rejected` gắn `socket_epoch` và `peer_epoch` đã xử lý ACK. Trạng thái lỗi trước khi queue không phát ID. `get-keys` chỉ mô tả key đang được VICI daemon giữ trong epoch hiện tại; nó không chứng minh generation nào trong store đã được activate hoặc certificate/trust đã được nạp đúng.

## Bộ nhớ request của davici

Dependency lab khóa ở `davici` 1.7, commit `c8f55cc8df7d2333422dc9233b30bd0eb9917883`. `platform/linux/CMakeLists.txt` tạo bản source bounded từ archive đã pin và kiểm tra anchor trước khi sinh file build. Không sửa cây FetchContent/vendor. Ngoài frame cap 512 KiB và `MSG_NOSIGNAL` đã có, bản build lab:

- xóa toàn bộ allocation request trước khi free ở ACK completion, cancel và disconnect;
- khi tăng capacity, cấp allocation mới, chép phần đã dùng, xóa allocation cũ rồi mới free; không dùng `realloc` giữ một bản cũ không thể xóa;
- dùng vòng ghi `volatile` để compiler không loại bỏ thao tác xóa;
- xóa cả khoảng capacity, còn test hook chỉ rà phần `used` đã khởi tạo để xác nhận byte sentinel đã nằm trong vùng trước free.

Hook theo dõi sentinel chỉ được biên dịch trong cấu hình `SBK_EDGE_ENABLE_IPSEC_LAB` cùng unit test. Target này bị chặn khi `BUILD_TESTING=OFF`; production target không được nối davici lab hay hook này. Buffer caller vẫn thuộc caller; transport xóa bản sao serialized của request, không thay quyền sở hữu/lifetime của buffer gốc.

## Kiểm chứng CP1

Fake VICI peer chạy trên `socketpair` qua seam riêng của test, không thay admission socket/peer của `connect()` và không mở cổng ngoài. Bảy test bao phủ binary có NUL, certificate kind, ID/inventory đã sắp thứ tự, reject daemon, lệnh credential bị chặn ở JSON path, input quá cỡ/sai ID, hủy trước queue, malformed ACK/inventory, mất ACK, đóng socket sau partial send và xác nhận sentinel bị xóa khi request hoàn tất/hủy/cleanup.

Kết quả ngày 28/11/2026 trên WSL2 Ubuntu 24.04:

- Debug opt-in: build `sbk-edge-vici-credential-tests` và `sbk-edge-vp03-vici-credential-probe`; CTest **7/7 pass**.
- ASan/UBSan opt-in: build `sbk-edge-vici-credential-tests`; CTest **7/7 pass**.
- Log: [`debug-ctest.log`](../../build/evidence/vp03.3b1/debug-ctest.log), [`asan-ctest.log`](../../build/evidence/vp03.3b1/asan-ctest.log). `inputs.sha256`, `logs.sha256` và `environment.txt` lưu dấu vết input, log, compiler/preset và commit nền. CMake sinh `davici-bounded.c` dưới build tree; không chạy lại QEMU ở bước này. Chứng minh tích hợp key lớn hơn fixture 1 KiB, nhập từ store và composition net-agent thuộc VP03.3B.2.

Giới hạn: fake peer kiểm tra framing và lifecycle client, không thay thế kiểm tra daemon strongSwan thật. Bằng chứng daemon/CRL/socket từ VP03.3A vẫn là checkpoint trước đó, không được tính là kiểm thử binary typed API vừa thêm. Chưa có net-agent composition, production endpoint, OTA/rollback hay board/HIL.

## Tích hợp với credential store — VP03.3B.2

Ở bước tiếp theo, probe dùng `CredentialStore::read_staged()` để lấy generation đã stage và xác minh digest, sau đó mượn private-key view cùng leaf certificate cho các lời gọi typed VICI đồng bộ. Object `StoredCredentialMaterial` phải còn sống đến khi mỗi request hoàn tất; destructor xóa vùng key cố định. Contract typed VICI, cap payload, mã lỗi và quy tắc reconcile không đổi.

QEMU x86_64 với strongSwan đã nạp RSA-2048 PKCS#8 DER 1.217 byte từ store, kiểm inventory `1 → 2 → 2 → 1`, rồi chạy lại strict CRL **4/4**. Full Debug **748/748**, Release store/VICI **21/21**, ASan/UBSan **21/21**. Evidence và giới hạn issuer trust/production được ghi tại [VP03.3B.2](vp03-ipsec-credential-plan.md#8-kết-quả-vp033b2-ngày-28112026) và [tài liệu store](vp03-credential-store.md).

Đây vẫn là probe lab chạy trong fixture root được giới hạn. Nó chưa làm net-agent thành owner/consumer của store, chưa cài certificate chain vào production daemon, và không kích hoạt profile/IPsec hoặc đổi firewall.
