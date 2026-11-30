# VP03 — Vòng đời credential IPsec và phân quyền VICI

Ngày 28/11/2026. Kế hoạch để duyệt theo từng bước. Baseline là VP02 đã chốt trên `main`, commit triển khai `76178a9`. VP03 hướng tới một tunnel IKEv2/X.509 cho một gateway, WAN/LAN theo hardware profile. Hành vi đã triển khai và bằng chứng của VP02 nằm ở checkpoint riêng. [VP02 đã xuất bản](vp02-ipsec-integration-plan.md#19-xuất-bản-vp02-lab) · [Roadmap](../../KE_HOACH_PHAT_TRIEN_SBK_EDGE_LINUX.md#5-tích-hợp-vpn-ipsec).

## 1 Điểm xuất phát và phạm vi

- `network.json` v2 và Manager IPC chứa `credential_ref`, `trust_ref` và identity. Backend VP02 lab đối chiếu chúng với một cặp ID cấu hình tại lúc khởi tạo, đọc leaf certificate và CA công khai để đưa vào cấu hình kết nối. Fixture nạp private key cho `charon`. VP02 đã kiểm sai CA, hết hạn và hub offline. Store, import/rotate bền và ACL cho nhiều UID thuộc VP03. [Schema v2](../../schemas/network-v2.schema.json) · [Backend hiện tại](../../apps/net-agent/linux_ipsec_backend.cpp#L540) · [Technical VP02](net-agent-lab.md#vp023b2-backend-ipsec-linux-lab).
- Giữ strongSwan, C++20, OpenSSL Crypto và `davici` đã khóa. VP03 dùng X.509 với IKE identity DNS theo schema v2. Sinh key/CSR trên gateway là hướng provision ưu tiên. Import local có quyền sẽ dùng một đường nạp có giới hạn cho lab. PSK, enrollment từ xa, package BSP, TPM/PKCS#11 và tích hợp Web/Cloud cần phạm vi riêng. Kiểm trước trên Linux host và QEMU. [strongSwan cấu hình xác thực](https://docs.strongswan.org/docs/5.9/swanctl/swanctlConf.html) · [OpenSSL chain validation](https://docs.openssl.org/3.0/man3/X509_verify_cert/).
- R5/R7 của cấu hình mạng và điều kiện `confirm` production của Manager vẫn thuộc mốc quản trị production. Trial credential có bằng chứng riêng của net-agent. Chiến lược xác nhận và rollback từ xa cần xử lý điều kiện R13 trước khi nối vào Web/Cloud.

## 2 Quyền sở hữu và dữ liệu

| Thành phần | Quyền sở hữu và đầu ra |
| --- | --- |
| Manager | Giữ network config bằng file và phát revision chứa ID tham chiếu. Đọc metadata được phép để báo khả năng áp dụng. |
| Credential owner | Ghi duy nhất credential store. Xác minh quyền của provisioner, import/stage/rotate/revoke và retention. Cấp handle cho generation được pin và metadata đã lọc. |
| Net-agent | Sở hữu firewall, route và lifecycle mạng. Gắn delivery revision với cặp generation credential/trust, epoch daemon và hạn hiệu lực. Chỉ mở gate sau proof tương ứng. |
| Backend VICI | Sở hữu duy nhất quyền truy cập raw VICI của daemon chuyên dụng. Nhận yêu cầu typed theo đúng tunnel/generation. Credential owner cấp material cho backend qua ranh giới liên kết với generation. |
| Time service và updater | Time service cung cấp trạng thái UTC đáng tin. Updater quản lý slot và kiểm tương thích generation. Cả hai dùng contract của owner tương ứng khi phối hợp. |

VICI không có xác thực ở lớp giao thức. Đề xuất socket Unix riêng trong thư mục do supervisor quản lý, chỉ backend VICI được mở. IPC Manager ↔ net-agent hiện tại giữ ZeroMQ/CURVE. Biên typed của backend cần kiểm quyền theo peer và từng operation, scope namespace, giới hạn frame/queue, timeout và epoch. Bắt đầu với một `charon` dành riêng cho VPN lab để thao tác nạp/dọn credential không ảnh hưởng dịch vụ khác. Các thao tác nạp và thu hồi key được chốt sau thử nghiệm trên phiên bản đã pin. Khi không chứng minh dọn sạch inventory, supervisor restart daemon dưới guard và xác minh epoch mới. [Quyền socket được strongSwan khuyến nghị](https://docs.strongswan.org/docs/5.9/plugins/vici.html) · [VICI 5.9.13](https://raw.githubusercontent.com/strongswan/strongswan/5.9.13/src/libcharon/plugins/vici/README.md).

### Store trên file

- `credential_ref` và `trust_ref` là ID logic ổn định. Owner phân giải sang cặp generation immutable. Manifest của credential store có version riêng và các con trỏ active, staged, pinned cùng revision/CAS. Stage hoàn tất và đồng bộ bền trước khi commit metadata. Mỗi lần apply/rotate pin đúng cặp generation tới khi hoàn tất hoặc reconcile. Unknown version, manifest lệch hoặc ACK ghi bất định đưa owner về reconcile. Tìm cơ chế tái sử dụng ở `DurableFiles`, với đường đọc private material riêng có lifetime ngắn và tránh sao chép vào kết quả tiện ích chung. [Primitive lưu file hiện tại](../../platform/linux/include/sbk_edge/platform/linux/durable_files.hpp).
- Dự kiến persistent root `/data/sbk-edge/credentials/` nằm ngoài rootfs A/B. Tách kênh vendor/factory và site theo catalog, owner và thư mục riêng. Lab dùng thư mục disposable. Store backend file phải ràng buộc owner/mode/type, chống symlink và từ chối material thừa. Khóa private chỉ cấp cho backend có quyền. Log, IPC, GET/export/backup thường chỉ cho metadata đã lọc. Quyền file bảo vệ trong mô hình phân quyền OS. Bảo vệ trước truy cập trực tiếp vào eMMC cần cơ chế key binding của BSP và nghiệm thu riêng.
- OTA chỉ thay code hoặc binding generation khi admission đã kiểm reader của release/slot đang chạy và slot quay lui. State revoke có thứ tự bền riêng và tiếp tục có hiệu lực sau đổi slot. Bản cũ thiếu khả năng đọc format mới hoặc thiếu kết nối tới owner bị chặn admission cho VPN đã bật. Khi rollout từ VP02, provision generation trước, xác minh cặp reader/backend, rồi chuyển composition trong maintenance. Lab VP02 tiếp tục dùng fixture độc lập. [Contract OTA](../architecture/service-evolution-ota.md#9-migration-và-rollback-dữ-liệu).

## 3 Luồng vận hành và lỗi

1. **Validate và import.** Provisioner được cấp quyền local. Owner kiểm ID, profile, thời gian, leaf/issuer chain, local DNS SAN, key khớp public key, thuật toán/strength, constraints và key usage theo profile. Local issuer anchors lấy từ trusted provisioning policy. Trust remote có generation riêng và áp đúng remote identity của tunnel. Candidate chỉ trở thành staged sau khi ghi bền và xác minh đọc lại. Input bị từ chối dùng mã lỗi cố định và giữ active hiện tại.
2. **Rotate.** Nếu cần đổi CA, stage bộ trust có giai đoạn chồng lấn đã duyệt và kiểm cả peer. Pin baseline và candidate, đặt deadline monotonic cho một trial. Đóng gate VPN, giữ ACL LAN còn xác minh, nạp candidate rồi kiểm mới IKE/CHILD, XFRM, route và đối chứng data plane lab. Chỉ commit active pointer khi proof gắn đúng generation và còn hiệu lực. Trial timeout hoặc daemon đổi epoch đi qua reconcile. Khi baseline còn valid và chưa revoke, reapply baseline bằng proof mới. Nếu baseline không còn đủ điều kiện, giữ guard và báo cần provision.
3. **Expiry, time và revoke.** UTC đáng tin dùng để kiểm X.509. Deadline job vẫn dùng monotonic. Time chưa tin cậy hoặc trust không đủ làm chặn nạp mới và ngừng gia hạn quyền VPN khi mất proof. Revoke thu hồi quyền sử dụng generation, đóng gate rồi dọn SA/connection và key trong daemon. Bổ sung kiểm tra CRL được ký, có hạn rõ, với policy `strict` trong lab dự kiến. Spike cần chứng minh `charon` thực thi đúng với CRL local và cửa sổ offline. Ca dữ liệu thiếu/hết hạn và ca bị revoke phải giữ guard. Đồng bộ OCSP/CRL từ mạng và bootstrap đầu cuối xem theo peer, time service và board. [Chính sách revocation của strongSwan](https://docs.strongswan.org/docs/5.9/swanctl/swanctlConf.html).
4. **Crash và factory reset.** Sau reboot, resume bằng metadata bền và thực tế runtime mới. Không tái dùng trial proof hay lease monotonic của boot cũ. Reset phải nhận quiesce, xác minh guard và ngừng dùng generation site trước purge. Site credential bị thu hồi/purge theo catalog, device identity và factory trust được giữ đúng classification. Purge xác minh trạng thái logic theo owner và filesystem. Khả năng xóa vật lý trên eMMC là kiểm thử target riêng. [Contract factory reset](../architecture/factory-reset-contract.md).

## 4 Các bước triển khai cần duyệt

| Bước | Phạm vi và tệp dự kiến | Bàn giao và checkpoint |
| --- | --- | --- |
| **VP03.1 — Validator thuần** | Tạo `libs/vpn/CMakeLists.txt`, `libs/vpn/include/sbk_edge/vpn/credential_validation.hpp`, `libs/vpn/src/credential_validation.cpp`. Nối target vào `CMakeLists.txt`, `tests/CMakeLists.txt`. Test tại `tests/unit/vpn/credential_validation_test.cpp`. Tài liệu `docs/development/vp03-credential-validation.md` và `SESSION.md`. | Đã triển khai và đạt CP1 WSL2. Debug validator 17/17, network v2 10/10, ASan/UBSan validator 17/17. [Technical và evidence](vp03-credential-validation.md#checkpoint-cp1). |
| **VP03.2 — Store và import local** | Credential owner trong `libs/vpn/`, primitive I/O trong `platform/`, CLI và test lab. [Phạm vi cụ thể](#5-phạm-vi-trình-duyệt-cho-vp032). | Đã đạt CP1 WSL2. Debug 44/44 và ASan/UBSan 14/14. [Technical và evidence](vp03-credential-store.md#checkpoint-cp1). |
| **VP03.3 — VICI boundary và spike** | `apps/net-agent/`, adapter VICI/credential trong `platform/linux/`, fixture lab riêng, technical VICI. | VP03.3A đã qua Debug/QEMU cho socket, key lifecycle, epoch và 4 ca CRL. VP03.3B.1 typed transport đạt CP1 Debug và ASan/UBSan, 7/7 mỗi biến thể. VP03.3B.2 đạt CP2 cho readback store → VICI trong probe lab; chưa nối owner/activation sản phẩm vào net-agent. [Evidence VP03.3A](vp03-vici-credential-spike.md#checkpoint) · [Technical VP03.3B.1](vp03-vici-credential-transport.md#kiểm-chứng-cp1) · [Kết quả VP03.3B.2](#8-kết-quả-vp033b2-ngày-28112026). |
| **VP03.4 — Rotate, reset và chốt lab** | Nối CredentialOwner trong Manager với lifecycle net-agent, typed VICI, trust/CRL và reset participant. [Kế hoạch chi tiết](vp03-credential-activation-plan.md). | Dự thảo chi tiết đã lập, chờ duyệt. Sau khi duyệt: CP2 gom rotate/rollback, revoke active, time-invalid, reboot giữa trial, reset, old-reader admission và capture WAN. Test full Debug một lần, Release smoke, subset ASan/TSan theo phạm vi. |

### Phạm vi trình duyệt trước cho VP03.1

- Tạo module `sbk::edge::vpn` và validator nhận dữ liệu có giới hạn cùng policy do caller tin cậy cung cấp. Giới hạn đề xuất cho lượt đầu là leaf 16 KiB, private key 32 KiB, tối đa 4 intermediate/anchor mỗi nhóm, tối đa 16 KiB mỗi chứng thư và 128 KiB tổng đầu vào. Profile đề xuất dùng RSA từ 2048 bit hoặc ECDSA P-256/P-384, hash chữ ký trong tập SHA-256, SHA-384, SHA-512 và thuật toán chữ ký tương thích IKE P0. DNS SAN phải khớp chính xác `local_identity` hiện có. Decoder hỗ trợ PEM và DER cho X.509 và PKCS#8 không mã hóa. Dữ liệu thừa và PKCS#8 mã hóa trả mã lỗi riêng. Trả metadata tối thiểu và lý do ổn định, giữ key buffer thuộc caller, giải phóng object OpenSSL theo RAII.
- OpenSSL dùng target và minimum hiện hành. Giữ `hardware.json`, `network.json`, Manager IPC v1/v2 và production targets đang dùng. VP03.1 chỉ thêm thư viện và unit test, chưa gọi từ đường runtime. Duy trì source và golden hiện có. Thay đổi `tests/CMakeLists.txt` phải giữ các hunk thử nghiệm AF_UNIX đang có trong worktree.
- CP0/CP1 dự kiến configure Debug Linux theo preset repo, build target mới `sbk-edge-vpn-credential-tests` rồi chạy `ctest --preset linux-debug -L vpn_credentials --no-tests=error`. Fixture sinh riêng trong test hoặc tạo trong tmp với thời gian xác minh xác định. Case yêu cầu gồm material hợp lệ, sai/mất SAN, key khác, cert hết hạn/chưa hiệu lực, time-invalid, CA sai/malformed, key không được phép và các biên size. Kiểm kết quả lỗi đã lọc và cả tương thích `SiteConfig` network v2 bằng smoke chọn lọc. ASan/UBSan chỉ chạy nhóm parser mới khi cần ở CP1. Bàn giao cập nhật tài liệu component và evidence thực tế. [Checkpoint](testing-checkpoints.md).

## 5 Phạm vi trình duyệt cho VP03.2

### Mục tiêu và giới hạn

VP03.2 cho phép provisioner local tạo kho lab, nhập một bộ credential đã qua VP03.1, quan sát trạng thái đã lọc và bỏ bản staged. Sau restart owner mở lại đúng revision bền và phân loại được lỗi metadata, orphan hay thao tác có commit bất định. Checkpoint dùng thư mục thử trên Linux. Kết quả staged sẽ là đầu vào của trial VP03.4.

- Dữ liệu site credential nằm trong root riêng 0700, tệp 0600, cùng effective UID với owner và duy nhất một owner lock. Root local do người vận hành cấp. Đường dẫn mặc định production chưa được tạo. Thư mục material nhập và thư mục issuer anchors do provisioner chuẩn bị riêng. Candidate chứa leaf, PKCS#8 và intermediate. Issuer anchors lấy từ nguồn được cấp quyền riêng. `trust_ref` trong manifest chỉ giữ ID, gắn với remote trust do composition chọn. Nạp remote trust/CRL vào daemon thuộc VP03.3.
- Dùng manifest nội bộ strict JSON v1 tối đa 8 KiB. Trạng thái gồm format version, revision và tối đa một staged ref với generation, `credential_ref`, `trust_ref`, DNS identity, leaf SHA-256 và hạn chuỗi đã kiểm lúc import. File material bất biến theo generation, tên cố định, có digest từng blob trong metadata nội bộ để xác minh sau ghi và reopen. Danh tính generation lấy từ revision của commit stage. Sau crash, generation chưa được publish chỉ được dọn dưới owner lock sau khi xác nhận không có ref. Output của CLI chỉ trả trạng thái, revision, ID và hạn công khai. Cảnh báo lỗi dùng enum.
- Mỗi mutate nhận expected revision và tăng revision đúng một lần khi manifest mới được publish. Một candidate có quyền stage tại một thời điểm. Khi đã có staged, dùng discard có CAS trước khi stage mẫu khác. Reopen phân biệt root chưa init với root đã có trạng thái nhưng thiếu/hỏng manifest. Chỉ lệnh init tường minh trong root rỗng theo whitelist mới tạo manifest. Unknown version, số overflow, cây lạ, permission sai hoặc file tham chiếu bị lệch digest chặn mutate và đưa về recovery-required. Metadata sau reopen được hiểu là trạng thái lưu. Trước khi dùng credential ở VP03.4 phải xác minh lại với policy và UTC mới.
- `network.json` v2, wire IPC, VP02 và PL06 giữ contract hiện tại. Bước này chưa lưu binding active, OTA pin hay reset epoch. Các trường mới cho activation/revoke đi qua nâng format có admission cho những reader đã hỗ trợ. Resolver của bước này chỉ biết một kho site lab. Kho factory, catalog purge thực và tích hợp factory reset thuộc VP03.4.

### Triển khai và tệp dự kiến

| Tệp hoặc thành phần | Thay đổi |
| --- | --- |
| `libs/vpn/include/sbk_edge/vpn/credential_store.hpp`, `libs/vpn/src/credential_store.cpp`, `libs/vpn/src/credential_manifest.hpp/.cpp`, `libs/vpn/CMakeLists.txt` | Tạo owner tuần tự dùng `DurableFiles`, codec manifest giới hạn, thao tác init/inspect/stage/discard và bộ nhớ secret RAII cho readback. Giữ lock trọn vòng đời owner. |
| `platform/include/sbk_edge/platform/durable_files.hpp`, `platform/linux/src/durable_files.cpp` | Bổ sung đường đọc thẳng vào buffer do caller sở hữu. Tái sử dụng kiểm descriptor, owner, mode, type và inode. Đường đọc hiện tại giữ API. Caller dùng buffer move-only giới hạn dung lượng và xóa cả vùng chứa secret khi thoát, kể cả short read hoặc lỗi close. |
| `tests/lab/vpn_credential_lab.cpp`, `tests/CMakeLists.txt` | Tạo executable lab `sbk-edge-vpn-credential-lab` với init/inspect/stage/discard. Chỉ owner của các root 0700 được dùng. Nhận đường dẫn thư mục và ID, không nhận byte khóa qua tham số, biến môi trường hay output. UTC truyền tường minh cho fixture lab. Build target theo yêu cầu. |
| `tests/unit/vpn/credential_store_test.cpp`, `tests/unit/platform/durable_files_test.cpp`, `tests/integration/vpn_credential_store_test.py` | Unit test codec, CAS, lỗi I/O và read-into. Process test owner lock, reopen và recover ở các ranh giới durable publish. |
| `docs/development/vp03-credential-store.md`, `SESSION.md` | Ghi format, quyền file, lệnh lab, phục hồi, tiêu chí và bằng chứng CP1. |

### Thứ tự ghi và phục hồi

1. Validate input, pin issuer policy của attempt và kiểm CAS. Kiểm quota và inventory trước khi tạo temp. Giới hạn tối đa 4 directory dưới root gồm generation được tham chiếu, staging và orphan có tên biết trước. Phát hiện vượt cap chuyển recovery. Không tự xóa file lạ.
2. Ghi file trong temp private. Sync file và thư mục. Đọc lại qua descriptor, so digest, xóa buffer secret tạm. Rename temp thành generation rồi sync root. Chuẩn bị manifest mới, ghi và sync. Sau replace manifest, sync root lần cuối rồi mới trả staged và revision mới.
3. Từ lúc thử replace manifest, nếu lỗi thì báo `indeterminate`, fence writer và reopen dưới owner lock. Dùng manifest hợp lệ và đúng digest làm nguồn quyết định. Generation không có ref được dọn theo whitelist rồi sync. Khi discard, commit manifest bỏ ref bền trước khi xóa vật liệu. Lỗi cleanup trả trạng thái pending và recovery xử lý lại.
4. Giữ số write/fsync theo thao tác provision, không cập nhật disk theo vòng lặp health. Không replay request cũ dựa trên file temp. Lab fault injection mô phỏng crash hoặc sync lỗi. Khả năng bền khi mất điện trên eMMC thuộc checkpoint target.

### CP1 dự kiến

- Debug build chỉ target validator, credential store, DurableFiles và CLI lab. Chạy label mới `vpn_credential_store`, test đọc mới của DurableFiles và validator khi interface đổi. Chạy riêng nhóm process của kho file hiện có nếu đường I/O dùng chung thay đổi.
- Kiểm import hợp lệ và từ chối snapshot thiếu trust, key sai, wrong identity hoặc time-invalid. Kiểm CAS stale, owner thứ hai, root symlink, mode sai, hardlink, FIFO, khóa quá cỡ, rename lỗi, sync lỗi sau replace, crash trước/sau commit, manifest hỏng, digest lệch và cleanup lỗi. Reopen khi chứng thư đã hết hạn vẫn chỉ báo trạng thái staging đã lưu. Chứng minh không có key/PEM, lỗi OpenSSL hoặc đường dẫn bí mật trong output. ASan/UBSan giới hạn ở read-into và credential store.
- Điều kiện qua bước kế tiếp là staged và reopen cùng generation, thao tác thua CAS không làm thay đổi dữ liệu, lỗi ghi bất định được phân giải và quyền filesystem được kiểm trong process test. QEMU tích hợp chỉ cần khi nối backend ở VP03.3.

Phạm vi này đã được duyệt và triển khai trong VP03.2. [Technical và checkpoint](vp03-credential-store.md#checkpoint-cp1).

## 6 Phạm vi trình duyệt cho VP03.3A

### Mục tiêu

Chạy spike trong QEMU với `charon` trong fixture VP02 và `davici` đã pin. Đo vòng đời key và chứng thư của phiên bản cụ thể, kiểm quyền socket với UID bên ngoài và xác định bằng chứng cần có trước khi backend sở hữu credential. Dùng key tự sinh trong guest, một daemon riêng và namespace lab. [Fixture và baseline VP02](vp02-vici-spike.md).

### Triển khai dự kiến

| Phần | Phạm vi |
| --- | --- |
| `tests/lab/vp03_vici_credential_probe.cpp`, `tests/CMakeLists.txt` | Probe chỉ bật với `SBK_EDGE_ENABLE_IPSEC_LAB`. Dùng client đã pin để thử một request tại một thời điểm, operation theo danh sách cố định, deadline hữu hạn và không in payload. |
| `tests/integration/ipsec_vp03_credentials.sh`, `tools/qemu/run-vp01-smoke.sh` | Thêm mode guest riêng. Tái dùng fixture hai peer và socket Unix đã cô lập. Tự sinh khóa và CA thử, từ chối chạy ngoài guest fixture. Giữ nguyên các mode VP01/VP02. |
| `docs/development/vp03-vici-credential-spike.md`, `SESSION.md` | Ghi version package, quyền thư mục/socket, hành vi readback, kết quả khi daemon đổi revision/epoch và phần chưa thể dùng làm proof. Chỉ lưu metadata và checksum của đầu vào build công khai. |

1. Đối chiếu socket owner/mode và EUID nào được connect. Kiểm backend lab được phép và tiến trình thử dưới UID độc lập bị từ chối. Kiểm phiên mới và identity daemon bằng peer credentials. Giới hạn kết luận ở các UID đã thử. Khi thiết kế production, quyền root, namespace và policy của supervisor phải được xét cùng nhau.
2. Quan sát khả năng nạp một key thử, nhận identifier, dựng inventory, nạp cùng key lần hai, và thu hồi đúng identifier. Quan sát lifecycle của chứng thư và trường hợp daemon khác epoch. Sau lỗi ACK hoặc kết quả cleanup khó phân giải, thử chính sách giữ guard và tạo daemon epoch mới trong guest.
3. So sánh strict CRL local với ba mẫu do fixture ký, gồm CRL hợp lệ, CRL đã hết hạn và CRL thu hồi leaf của peer. Thử riêng trường hợp thiếu CRL. Đối chiếu kết quả xác thực bằng SA metadata của peer, guard và packet lab. Nếu inventory hoặc CRL không đủ để kết luận, giữ vấn đề mở trong thiết kế backend.
4. Xác minh log guest và artifacts không chứa private key, payload request hay dump. Báo bằng chứng cho từng ca kiểm, kết thúc bằng trạng thái fixture đã cô lập và thu dọn.

### Checkpoint và phần sau spike

CP1 build probe Debug. Một lượt QEMU x86_64 gom phép kiểm socket, key lifecycle, epoch và CRL. Gate chuyển tiếp cần xác định được semantics của load/unload, dữ liệu readback dùng được và tình huống buộc restart daemon. Spike giữ nguyên format kho VP03.2, các schema và IPC hiện tại. Phạm vi nối credential store, chuyển secret tới backend và bảo vệ buffer của transport thuộc VP03.3B, sẽ trình sau khi có kết quả spike.

VP03.3A đã thực hiện. Guest QEMU đạt và bước xác minh log trên host đã đạt khi chạy lại trên cùng evidence. [Technical và kết quả](vp03-vici-credential-spike.md).

## 7 Phạm vi trình duyệt cho VP03.3B.1

### Mục tiêu

Thêm đường VICI typed để backend có thể gửi key và chứng thư đã validate. Dùng lại socket/peer epoch của `ViciLab` và client đã pin. Giữ quyền điều khiển raw VICI tại backend. Bước này tập trung vào binary request, mã lỗi và bộ nhớ client trước khi cho net-agent đọc khóa từ kho. [Giới hạn đo ở VP03.3A](vp03-vici-credential-spike.md#ràng-buộc-cho-bước-nối-backend).

### File và cách làm

| Phần | Phạm vi |
| --- | --- |
| `platform/linux/include/sbk_edge/platform/linux/vici_lab.hpp`, `platform/linux/src/vici_lab.cpp` | Thêm API credential typed cho nạp key, nạp chứng thư, đọc danh sách ID key và gỡ đúng ID. Tái dùng deadline, một request đang chờ và kiểm peer epoch. Không nhận tên lệnh tùy ý ở API credential. |
| `platform/linux/CMakeLists.txt` | Bổ sung phần chỉnh build cho bản `davici` bounded đã pin. Xóa request buffer trước khi free ở completion, cancel và disconnect. Đường grow cấp buffer mới và xóa buffer cũ trước khi bỏ, hoặc chuẩn bị dung lượng trước khi chép key. Kiểm anchor theo source pin ngay khi configure. |
| `tests/lab/vp03_vici_credential_probe.cpp`, `tests/CMakeLists.txt`, `tests/unit/platform/vici_credential_test.cpp` | Đưa probe sang typed API và thêm test transport với fake peer local. Kiểm cap, phản hồi sai dạng, ID không hợp lệ, hủy/timeout, mất kết nối và vòng đời buffer bằng seam kiểm thử. |
| `docs/development/vp03-vici-credential-transport.md`, `SESSION.md` | Ghi kích thước, ownership, bảo vệ bộ nhớ, cách trả lỗi và evidence. |

- Key đi qua view binary mượn trong lời gọi đồng bộ, giới hạn 32 KiB. Chứng thư tối đa 16 KiB. Dùng mã operation cố định và trả kết quả đã lọc. ID VICI phải đúng hình thức và chỉ dùng để reconcile trong peer epoch đã quan sát. Chỉ dấu này không cấp quyền activate.
- Với command có kết quả không xác định, đóng phiên hiện tại và trả trạng thái cần reconcile. Retry phải đọc lại inventory trong phiên được xác thực. Giữ adapter cũ phục vụ cấu hình/SA và giữ VICI reply cap hiện có. Client không tự ra quyết định firewall.
- Giữ nguyên store v1, network schema, Manager IPC và ZeroMQ. VP03.3B.1 chưa cấp handle đọc key từ kho cho net-agent. VP03.3B.2 bổ sung API readback và proof composition trong guest fixture với key RSA vượt 1 KiB; nó chưa chốt owner/activation production hay nối net-agent sản phẩm.

### CP1 dự kiến

Build Debug opt-in và test trực tiếp đường credential. Thêm subset ASan/UBSan nếu thay vòng đời buffer. Fake peer phải kiểm byte binary có NUL và byte gửi chính xác, giới hạn đầu vào, lỗi gửi giữa chừng, ACK mất, cancel và disconnect; không giả định transport xác minh private key. Xác minh mã lỗi đã lọc và buffer chứa key được xóa trước giải phóng hoặc grow. Dùng validator VP03.1 để kiểm tính hợp lệ crypto; một lượt daemon với key từ store nằm ở VP03.3B.2. Có thể dùng lại bằng chứng QEMU VP03.3A cho hành vi daemon chưa đổi.

### CP1 hoàn tất — 28/11/2026

Đã triển khai API VICI typed cho key/certificate/inventory/unload, chặn các lệnh credential trên đường JSON tổng quát và vá bản davici lab để xóa request allocation khi hoàn tất/hủy/disconnect hoặc thay capacity. Không sửa source vendored. Probe VP03.3A dùng API typed.

Debug opt-in build hai target và đạt CTest **7/7**; ASan/UBSan opt-in đạt **7/7**. Coverage gồm byte NUL, limit, ID/inventory, reject, cancellation, malformed reply, mất ACK, partial send và quan sát byte sentinel bị xóa. Log tại `build/evidence/vp03.3b1/`. Chưa chạy lại QEMU, chưa nối store/net-agent và chưa kiểm production/board. [Technical/evidence](vp03-vici-credential-transport.md#kiểm-chứng-cp1).

Bước kế tiếp đã được duyệt và hoàn tất là VP03.3B.2: composition credential store → backend VICI và một lượt QEMU với key RSA vượt fixture 1 KiB. Kết quả CP2 ở mục 8.

## 8 Kết quả VP03.3B.2 ngày 28/11/2026

### Phần đã làm

- Thêm `CredentialStore::read_staged()` với kiểm tra generation/revision/reference, inventory và digest v1. Kết quả move-only giữ key trong buffer giới hạn có cleanup; không đổi manifest v1.
- Probe fixture tạo store riêng, validate/stage vật liệu, đọc lại từ store rồi dùng VICI typed API để load RSA private key và leaf certificate. QEMU fixture dùng RSA-2048 PKCS#8 DER **1.217 byte**.
- Cập nhật smoke runner để lưu evidence B2 riêng; chạy guard redaction để chặn guest log có private key.

### Kết quả CP2

- QEMU guest exit 0. Inventory key `1 → 2 → 2 → 1`, lặp load không tạo ID mới, unload key không unload leaf certificate.
- Strict CRL **4/4**: fresh cho phép; thiếu, expired và revoked đều từ chối. **0 protected plaintext**, **0 kernel drop**; supervisor network không đổi.
- Full Debug CTest **748/748**. Release build store/VICI/probe; Release unit smoke **21/21**. ASan/UBSan store + VICI **21/21**.
- Evidence: `build/evidence/vp03.3b2/`, guest `guest-20261128T083538Z-398/`, log `debug-full-ctest.log`, `release-build.log`, `release-unit.log`, `asan-build.log`, `asan-unit.log`; toolchain/input và log checksum tại `environment.txt`, `checkpoint-inputs.sha256`, `checkpoint-logs.sha256`.

### Giới hạn và bước kế tiếp

Đây là proof của composition trong lab x86_64, không phải integration production. Issuer trust anchor chỉ được validator dùng lúc stage, chưa lưu trong store v1; `trust_ref` chỉ là metadata. CA/CRL trong QEMU do fixture strongSwan quản lý riêng. Chưa có activation/revoke/rotation, reconcile sau restart, reader admission/OTA, net-agent integration hoặc board/HIL.

Đề xuất bước tiếp theo là VP03.4: triển khai activation/rotation/revoke, trust/CRL và reconcile sau restart theo [kế hoạch chi tiết](vp03-credential-activation-plan.md). Bản kế hoạch đang chờ duyệt; chưa có phần này được triển khai trong B2.
