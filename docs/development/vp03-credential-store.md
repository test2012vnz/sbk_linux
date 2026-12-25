# VP03.2 — Kho credential IPsec và import local

Ngày 28/11/2026. Module `sbk::edge::vpn` bổ sung `CredentialStore` và công cụ test `sbk-edge-vpn-credential-lab`. Store giữ tối đa một bộ credential đã kiểm và đang chờ thử nghiệm. Import trả trạng thái `staged`. Hạn đi kèm mô tả kết quả kiểm của lần import. [API store](../../libs/vpn/include/sbk_edge/vpn/credential_store.hpp) · [Policy X.509](vp03-credential-validation.md) · [Phạm vi VP03.2](vp03-ipsec-credential-plan.md#5-phạm-vi-trình-duyệt-cho-vp032).

## Ownership và định dạng file

- Owner giữ `DurableFiles` và khóa độc quyền `owner.lock` đến khi đóng. Root tuyệt đối do người vận hành lab cấp, mode 0700 và cùng effective UID. Adapter xác minh ancestor, kiểm inode, từ chối symlink, hardlink, FIFO và mode sai. Store chạy nối tiếp. Snapshot `inspect()` được mượn đến lần mutate tiếp theo hoặc khi owner đóng.
- Root mới chỉ chứa `owner.lock`. `init` ghi và sync `store.marker` trước khi publish `manifest.json` lần đầu. Marker giúp phân biệt root mới với root từng init nhưng manifest đã mất. Hiện diện một trong hai file, nội dung marker sai, manifest hỏng hoặc cây file lạ yêu cầu phục hồi tại chỗ. Owner giữ nguyên dữ liệu để chẩn đoán.
- `manifest.json` là JSON v1 tối đa 8 KiB, có `format`, `revision` và `staged`. Revision 0 biểu thị root chưa init. Sau init, revision là 1. Khi có staged, generation bằng revision của commit stage. Mục staged có ID credential/trust, DNS identity, SHA-256 của leaf, hạn UTC và digest nội bộ của từng blob. Parser từ chối key trùng, trường lạ, kiểu sai, số tràn và byte thừa.
- Generation nằm trong `g-<revision>` bất biến dưới quyền owner. `leaf`, `key`, và tối đa bốn `intermediate-N` là tệp 0600. `staging` và `manifest.tmp` là tên tạm cố định. Có tối đa bốn thư mục con. Kho chỉ chấp nhận các tên tệp đã định nghĩa và giới hạn VP03.1. `trust_ref` giữ ID cho remote trust. Issuer CA của gateway lấy từ thư mục riêng đã được người vận hành tin cậy.
- Đường đọc key dùng `DurableFiles::read_into`, ghi thẳng vào buffer có giới hạn. Khi lỗi, kết quả báo zero byte. Buffer có thể đã chứa dữ liệu đọc dở và được RAII xóa cả vùng khi rời scope. File private key trong lab vẫn ở dạng PKCS#8 không mã hóa. Quyền file và eUID là lớp bảo vệ của checkpoint này. Cơ chế bảo vệ vật liệu trên storage sản phẩm thuộc checkpoint target.

## CAS, đồng bộ và phục hồi

1. Stage kiểm expected revision, inventory, marker và nội dung manifest vẫn khớp revision đã mở. Sau khi xác minh key/chứng thư theo VP03.1, owner kiểm vùng trống và dự trù thêm 64 KiB cho metadata và overhead filesystem. Owner ghi tệp dưới `staging`, sync rồi đọc lại với digest. Rename vào generation mới và sync root trước khi ghi manifest.
2. Manifest mới được ghi và sync dưới tên tạm rồi thay atomically. Sau khi sync root thành công mới publish staged/revision cho caller. Ghi lỗi trước thay manifest fence owner và yêu cầu reopen. Từ lúc thử thay manifest, lỗi trả `indeterminate` và giữ fence.
3. Reopen kiểm manifest, inventory và digest của cả generation được tham chiếu. Owner sync root trước khi dọn temp hoặc generation bỏ dở để ổn định quyết định có thể vừa được rename. Chỉ dọn `staging` và generation liền trước hoặc liền sau revision hiện hành khi không có staged. Manifest hợp lệ quyết định retention. Chứng thư hết hạn sau lần import vẫn hiện staged đã lưu, và lần apply sau này sẽ xác minh lại dưới UTC của lần đó.
4. Discard dùng CAS và ghi bền manifest bỏ tham chiếu trước khi xóa generation. Cleanup lỗi trả `cleanup_pending`. Reopen tiếp tục dọn bằng whitelist trong khi giữ revision mới. Xóa tệp là dọn logic trên filesystem.

Bước này dùng kho site lab, giữ `network.json` v2, IPC và VP02. Net-agent chưa gọi store để nạp khóa. Credential active, remote trust/CRL, revoke, OTA reader admission và phối hợp factory reset nằm ở các bước tích hợp.

## Dùng công cụ lab

Build bằng target opt-in. Mỗi root bên dưới phải là thư mục tuyệt đối đã tạo, mode 0700 và thuộc cùng người chạy CLI.

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug --target sbk-edge-vpn-credential-lab
LAB=./build/linux-debug/tests/sbk-edge-vpn-credential-lab

"$LAB" init "$STORE"
"$LAB" stage "$STORE" 1 gateway plant-ca edge.example "$VERIFY_UTC" "$MATERIAL" "$ISSUERS"
"$LAB" inspect "$STORE"
"$LAB" discard "$STORE" 2
```

`$MATERIAL` chứa `leaf`, `key` và nếu có thì `intermediate-1` đến `intermediate-N` liên tục. `$ISSUERS` chứa `anchor-1` đến `anchor-N` đã tin cậy. Tất cả tệp dùng mode 0600. `$VERIFY_UTC` là thời điểm xác minh theo giây Unix của fixture. CLI kiểm inventory và trần byte tổng trước khi đọc material. CLI ghi một JSON đã lọc ra stdout. Không echo path, key, blob X.509 hoặc chuỗi lỗi OpenSSL. Exit 0 biểu thị thao tác thành công và exit 1 biểu thị trạng thái lỗi trong JSON. CLI từ chối thực thi setuid/setgid và tắt process dump khi xử lý vật liệu.

## Checkpoint CP1

Tái chạy từ repository trên Linux/WSL. Executable lab được build tường minh để CTest chạy ca process thay vì skip 77.

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug --target sbk-edge-vpn-credential-store-tests sbk-edge-vpn-credential-lab \
  sbk-edge-vpn-credential-tests sbk-edge-durable-files-tests sbk-edge-file-store-probe
ctest --preset linux-debug -R '^(CredentialStoreTest[.]|CredentialValidationTest[.]|DurableFiles[.]|file-config-store-process$|vpn-credential-store-process$)' --no-tests=error

cmake --preset linux-asan
cmake --build --preset linux-asan --target sbk-edge-vpn-credential-store-tests sbk-edge-durable-files-tests
ctest --preset linux-asan -R '^(CredentialStoreTest[.]|DurableFiles[.]ReadInto)' --no-tests=error
```

Ngày 28/11/2026 trên Ubuntu 24.04 WSL2, **Debug đạt 44/44** gồm 12 unit store, một process CLI, 17 validator, 13 DurableFiles và một process file config hiện có. **ASan/UBSan đạt 14/14**, gồm unit store và hai ca `read_into`. Hai nhóm CTest mất khoảng 11 giây sau build. Log, JUnit và checksum đầu vào nằm tại `build/evidence/vp03.2/`.

Ca process CLI dùng certificate tự sinh và root thử. Ca crash của unit dùng child process và điểm dừng trước sync ở hai ranh giới stage và sau replace của discard. Lượt kiểm xác minh generation mồ côi bị dọn khi manifest cũ còn hiệu lực, generation tham chiếu được giữ sau replace và discard phục hồi về revision mới. Mất điện, eMMC, QEMU và board/HIL cần checkpoint riêng.

## VP03.3B.2 — Đọc lại generation cho VICI lab

`CredentialStore::read_staged(generation, credential_ref, trust_ref)` chỉ đọc generation hiện hành nếu cả ba giá trị khớp staged snapshot và generation cũng bằng revision đang publish. Trước khi trả vật liệu, store kiểm inventory, giới hạn dung lượng và SHA-256 của leaf, key cùng từng intermediate so với manifest. Sai inventory, lỗi đọc hoặc digest mismatch fence owner và trả `recovery_required`; tham chiếu lệch trả lỗi mà không đọc blob.

Kết quả `StoredCredentialMaterial` là move-only. Private key đọc thẳng vào `CredentialKeyBuffer` có giới hạn và được xóa khi buffer bị hủy; certificate công khai dùng chuỗi sở hữu riêng. Caller giữ object trong toàn bộ lời gọi VICI đồng bộ. API không đổi manifest v1 hoặc format file.

Probe QEMU khởi tạo store lab riêng dưới fixture root, validate vật liệu bằng VP03.1, stage generation rồi gọi `read_staged()` và chuyển key/certificate được đọc lại sang VICI typed API. Fixture dùng RSA-2048 PKCS#8 DER 1.217 byte. QEMU đã chứng minh inventory key chuyển `1 → 2 → 2 → 1` khi load lặp rồi unload, đồng thời certificate vẫn được daemon giữ sau khi key bị unload.

Giới hạn: issuer trust anchor được truyền vào validator lúc stage nhưng không lưu trong manifest/store v1. `trust_ref` hiện là metadata; QEMU vẫn cấu hình CA/CRL phía strongSwan fixture riêng. Đây chưa phải service composition trong net-agent, activation, revoke, credential rotation, hay rollback sản phẩm. Các chính sách này cần VP03.4.

### Checkpoint CP2 — 28/11/2026

- Full Debug CTest: **748/748**, log `build/evidence/vp03.3b2/debug-full-ctest.log`.
- Release build ba target store/VICI/probe; unit store **14/14** và VICI typed **7/7**, log `release-build.log` và `release-unit.log`.
- ASan/UBSan: store **14/14**, VICI typed **7/7**, log `asan-build.log` và `asan-unit.log`.
- QEMU x86_64: guest exit 0, RSA DER 1.217 byte đọc từ generation trong store rồi nạp bằng VICI; strict CRL **4/4**, 0 protected plaintext, 0 kernel drop và network supervisor không đổi. Evidence `build/evidence/vp03.3b2/guest-20261128T083538Z-398/`.
- Toolchain/input và log checksum được ghi tại `environment.txt`, `checkpoint-inputs.sha256` và `checkpoint-logs.sha256`.

QEMU là proof lab x86_64, không phải board/HIL hoặc production readiness. Chưa có hosted CI cho worktree này.

## Mở rộng format v2, CredentialOwner và chốt VP03.4 (25/12/2026)

`CredentialStore` bổ sung manifest **format v2** (tương thích đọc v1, nâng cấp tường minh qua `migrate_to_v2(expected)` với CAS) để quản lý đầy đủ vòng đời credential và remote trust:
- **Các slot bền:** `staged_v2`, `active`, `previous` (tối đa 3 generation + kiểm quota dung lượng và trần bundle 128 KiB), `trial` intent journal và danh sách `revocations` (tối đa 16 tombstone bền có độ ưu tiên cao hơn rollback).
- **File layout mỗi generation `g-<rev>`:** tối đa 14 tệp (`leaf`, `key`, `intermediate-1..4`, `remote-ca-1..4`, `remote-crl-1..4`), kiểm SHA-256 1-1 từng tệp trên `reopen()` và `read_material()`.
- **Binding digest độc lập:** mỗi slot có `binding_digest` (SHA-256 toàn bộ metadata + digest từng file); đổi riêng credential luôn sinh digest mới dù `network.json` giữ nguyên.
- **Validation remote trust & DER normalization:** `validate_remote_trust` trong `libs/vpn/credential_validation.{hpp,cpp}` kiểm CA remote + strict CRL (`X509_CRL_verify` và `lastUpdate <= trusted_utc < nextUpdate`).
- **`CredentialOwner` (`apps/manager/credential_owner.{hpp,cpp}`):** owner tuần tự duy nhất trong Manager, nhận `IssuerPolicyProvider` và `UtcTimeProvider` read-only, cung cấp:
  - `ipc::manager_config::CredentialBundleSource` đóng gói binary bundle `SBKC` v1 (entries theo type `1..5`, CA/CRL sắp xếp tăng dần theo SHA-256 DER) với backing `shared_ptr` tự `OPENSSL_cleanse` khi nhả `pin`.
  - `ResetParticipant` (`credential_owner` / namespace `vpn.credentials`) thực thi `quiesce → purge → verify` mà không chạm issuer fixture bên ngoài store.
  - `check_ota_reader_admission(candidate_format, rollback_format)` chặn slot cũ chỉ đọc v1 khi store đã ở v2.
- **`IpsecCredentialCoordinator` (`apps/net-agent/ipsec_credential_coordinator.{hpp,cpp}`):** gắn `credential_binding_digest` vào `NetworkV2Plan` và `IpsecObservationStamp`, điều phối `run_trial`, `handle_revocation` và `reconcile_after_restart` dưới guard đóng.

### Bằng chứng CP2 chốt VP03 (Ubuntu VMware, 25/12/2026)

- **Debug:** `6/6` `vp03` (`0,22 s`), `31/31` hồi quy `VP03.1 + VP03.2` (`0,40 s`), `46/46` hồi quy `net_agent` (`45 passed`, `1 live-PCI skipped`, `4,77 s`).
- **ASan/UBSan:** `6/6` `vp03` (`0,99 s`), `31/31` `VP03.1 + VP03.2` (`1,39 s`), `46/46` `net_agent` (`7,30 s`).
- **TSan (`setarch x86_64 -R`):** `6/6` `vp03` (`0,70 s`, 0 data race).
- **Release:** `6/6` `vp03` (`0,16 s`), `31/31` `VP03.1 + VP03.2` (`0,34 s`), `46/46` `net_agent` (`4,56 s`).
- Chi tiết SHA-256 17/17 tệp và giới hạn xem tại [bằng chứng chốt VP03](../../build/evidence/vp03-closeout-vmware/report.md).
