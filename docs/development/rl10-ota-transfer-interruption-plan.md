# RL10 — lỗi truyền gói HTTPS và Web local

## Chính sách đã duyệt

- Gateway tải toàn bộ gói qua HTTPS hoặc nhận upload từ Web local. Web local
  dùng được qua LAN khi Internet mất. Cả hai đường đưa gói đầy đủ vào cùng
  quy trình kiểm hash, chữ ký, tương thích, quota và maintenance trước cài.
- Khi đứt kết nối, hết timeout hoặc reboot giữa lúc nhận gói, ghi kết quả lỗi
  truyền để client đọc lại, đóng writer và dọn đúng gói dở thuộc lần thử.
  Nếu chưa dọn xong, phục hồi staging trước khi nhận lần thử tiếp. Lần thử mới
  bắt đầu từ byte 0. Gói dở chưa được chuyển sang `ready` hay dùng để cài.
- Sau khi bắt đầu cài hoặc boot thử, tiến độ dựa vào job bền vững và kiểm tra
  health tại chỗ. Mất kết nối nguồn tải hoặc phiên Web không đổi quyết định
  xác nhận/rollback. Web local đọc lại kết quả theo job sau reconnect. Việc
  gửi kết quả từ xa thuộc OTA-T15 và dùng contract của backend đã xác định.

## Kế hoạch kiểm thử

1. Baseline native Ubuntu VMware dùng `sbk-edge-ota-staging-tests` cho hủy,
   hết hạn, lỗi I/O, recovery và lần import toàn gói mới. Dùng
   `ota-update-process` cho journal và kết quả khi updater lab restart.
2. Khi hai đường nhận gói đã có, ngắt kết nối giữa phần body của từng đường
   và thử cả reboot trong khi truyền. Xác minh mã lỗi, staging dọn đúng owner,
   slot/boot state giữ nguyên, lần thử mới bắt đầu từ byte 0 và gói đầy đủ qua
   cùng các bước kiểm chữ ký/compatibility. Đây là OTA-T04, T05 và T14.
3. Trong CP2, ngắt kết nối sau khi đã bắt đầu cài và khi đang boot trial.
   Xác minh cài đặt/health tiếp tục theo cùng job, Web đọc lại kết quả sau
   reconnect, và backend nhận lại báo cáo theo OTA-T15 khi có đầu nhận.
   Tận dụng ảnh và bằng chứng RL09 khi cùng source/policy và đúng điều kiện
   của ca. Ca cắt nguồn trên board chạy theo ma trận nghiệm thu riêng.

## Phạm vi hiện có và phần cần triển khai

Người dùng duyệt downloader HTTPS và route upload OTA qua Web local.
Hai đường cùng bàn giao bytes cho updater và dùng định danh cùng format
staging v1 hiện có. Journal, cài slot và kiểm tra health là các bước
downstream. OTA-T15 vẫn cần đầu nhận báo cáo từ xa theo contract triển khai.

## Baseline native trên Ubuntu VMware

Ubuntu VMware 22.04.5 x86_64 chạy build Debug với toolchain Noble cô lập.
Staging đạt 28/28, gồm ca hủy, hết hạn, dữ liệu sai, lỗi đọc/ghi và recovery
trước/sau publish. Updater lab đạt 9/9 ca process, gồm mở lại journal và
rollback pending sau restart. Ba tệp staging chính khớp SHA-256 giữa
workspace và mirror. Nhóm process dùng snapshot updater lab đã có trên
VM, có hash các tệp thực chạy trong bằng chứng. Kết quả baseline có trước
khi triển khai hai đường nhận gói.
[Log native và manifest](../../build/evidence/rl10-ota-transfer-20261209/rl10-native-baseline.tar).

## Đường nhận gói đã triển khai

Bật `SBK_EDGE_ENABLE_OTA_TRANSFER=ON` với libcurl từ 7.85. Bật thêm
`SBK_EDGE_ENABLE_MANAGER_WEB=ON` để build Manager HTTPS có route upload.
Chạy updater dưới UID đã provision, với thư mục staging tuyệt đối, mode
0700 thuộc UID updater. Hai lệnh phải dùng cùng staging root nếu phục vụ
cùng updater. Cấu hình build thử từ `tests/pl10`; tên bài CTest tích hợp
là `rl10-ota-ingress-process`.

```sh
sbk-edge-ota-transfer listen "$staging_root" "$socket_name" "$web_uid"
printf '%s\n' "$signed_url" |
  sbk-edge-ota-transfer fetch "$staging_root" "$job_id" "$sha256" "$bytes" "$ca_file"
```

Tham số CA cuối có thể bỏ để dùng trust store của hệ thống. URL được đọc
từ stdin. Downloader kiểm TLS/hostname, nhận HTTP 200, tắt redirect và
luôn yêu cầu toàn bộ body từ byte 0. Thời hạn truyền tối đa 5 phút, giới
hạn chờ dữ liệu 5 giây. Dung lượng gói tối đa 512 MiB và staging giữ kiểm
quyền, dung lượng trống, quota và lock của owner hiện có.

Manager config v1 có mục tùy chọn `ota_upload` gồm `socket` và `uid`
của updater. Listener giữ bind hiện tại của Manager. Route
`POST /api/v1/ota/upload` cần TLS, session admin, Origin đúng, body
`application/octet-stream`, `Content-Length` đã biết cùng header
`X-OTA-Job` (32 ký tự hex thường) và `X-OTA-Sha256` (64 ký tự hex thường).
Body được chuyển theo đoạn qua Unix socket, xác minh UID của cả hai peer.
Giới hạn 4 KiB vẫn áp dụng cho các route Manager thông thường. Owner
staging chỉ chấp nhận một lần truyền tại một thời điểm.

Updater ghi thẳng vào `incoming`. Sau khi transport hoàn tất và hash
khớp, updater sync và publish `ready`. Upload nhận HTTP 201 với trạng thái
`staged`. Khi transport mất giữa chừng, updater dọn `incoming` dưới cùng
owner lock và ghi mã lỗi. Nếu phiên Web đã đứt, client thấy lỗi kết nối
và updater ghi `transfer_interrupted`. Sau khi publish, nếu mất phản
hồi, kết quả có thể là `commit_indeterminate`; phải đối chiếu artifact đã
chọn trước khi thử lại. Lần truyền lại khi đã có `ready` trả `busy` và
giữ bytes đã publish.

`staged` là bằng chứng nhận đủ bytes. Job owner vẫn phải lấy pin,
xác minh chữ ký/compatibility, vào maintenance và gọi installer hiện có.
Hai transport không sở hữu phase cài/boot, nên phiên Web và kết nối tới
server không cấp deadline hoặc quyền hủy cho các phase đó. Format
`sbk.edge.staged-artifact.v1` và schema journal giữ tương thích.

## CP1 nhận gói trên Ubuntu VMware

- Đã build native Debug trong Ubuntu VMware 22.04.5 x86_64, toolchain
  Noble, libcurl 8.5.0. Staging 29/29 và CTest Web 3/3, gồm kiểm session,
  HTTPS hiện có và route OTA. Checksum 20 tệp đã chuyển khớp workspace.
- Ca TLS tích hợp dùng gói B5 đã ký 51.156.812 byte, cùng SHA-256 đã ghi
  ở RL09. Ngắt HTTPS giữa body và đóng kết nối Web khi artifact vẫn ở
  `incoming` đều làm updater dọn gói dở. Lần thử kế tiếp nhận đúng toàn
  gói, HTTPS không gửi Range. Cũng kiểm CA sai, role viewer, Origin sai,
  hash sai và lần gửi trùng khi đã có `ready`. Hai đường chỉ trả staged
  sau commit và không ghi đè artifact đang giữ.
- Updater lab chạy 9/9 trong namespace mạng cô lập, gồm khôi phục journal
  khi mất ACK và giữ rollback pending sau restart. Đây là bằng chứng cho
  vòng đời updater hiện có. Ca nối đầu vào mới qua signed admission tới
  cài/boot A/B rồi chủ động ngắt mạng vẫn cần CP2. Board/HIL và OTA-T15 là
  gate riêng.
- Các bước test đều thoát 0. Wrapper hồi quy ban đầu thoát 1 vì gọi đối
  chiếu checksum ở thư mục build. Giữ log đó và lưu kết quả đối chiếu
  riêng thành công từ thư mục source. Đã dọn tar chuyển, khóa và staging
  tạm của test, giữ build cache dùng cho lượt incremental.

[Log, kết quả và manifest CP1](../../build/evidence/rl10-ota-transfer-20261209/rl10-ingress-cp1-vmware.tar).

## CP2 cài A/B với sự cố WAN

Người dùng đã duyệt chạy CP2 trên QEMU ARM64 trong Ubuntu VMware. Hai
đường thật của CP1 nhận cùng gói B1 đã ký. Runner giữ lock của từng staging
root, kiểm identity v1, job, SHA-256, số byte và inode đến hết bản sao
handoff. Bản sao này là `job-1/valid.raucb` của installer LAB. Root LAB
vẫn thực hiện kiểm chữ ký, tương thích, quyền ghi slot, NOR và maintenance
qua đường signed install hiện có. Handoff và fault injector chỉ thuộc LAB.

Hai nhánh fork từ cùng mốc A0/B0 đã startup, một QEMU mỗi lúc. Bộ điều
khiển QMP hạ WAN sau khi bộ đếm ghi trên slot B bắt đầu tăng, rồi yêu cầu
bộ đếm vẫn tăng tới khi installer báo xong. Ở boot B thử, hạ WAN ở sự kiện
native xác định slot, trước outcome health. LAN giữ để chạy yêu cầu health
tại chỗ. Nhánh rollback dùng thêm lỗi startup tại chỗ và để bootloader
tự dùng hết ba lượt B trong khi WAN bị hạ. Xác nhận phải ràng đúng boot,
job, slot và receipt. Rollback phải về A và giữ dữ liệu, identity,
credential. Deadline xác nhận 1 giây và kiểm NOR giữ như cohort đã ký.

### Kết quả hai nhánh đầu

| Nhánh | Cài khi WAN ngắt | Boot và đọc lại sau khi QEMU dừng |
| --- | --- | --- |
| HTTPS, lần đầu | Hạ WAN khi slot B đã ghi 4.161.536 byte; tiếp tục đến 268.435.456 byte rồi activate | Effect xác nhận đã đọc lại NOR sau 893,261 ms. Phiên record sau đó bị từ chối, journal còn plan/intent và thiếu receipt/last-good. Giữ ca indeterminate và ảnh A0/B1 đúng hash. |
| Web local | Hạ WAN khi slot B đã ghi 5.201.920 byte; tiếp tục đến 268.435.456 byte rồi activate | Boot B vẫn xác nhận và nhả source. Sau cold reopen, ba lỗi startup cục bộ dùng hết lượt B. Fallback về A khi WAN ngắt và xác nhận source. Đọc lại receipt và last-good của B lẫn A khớp toàn sector NOR; hai raw slot, vùng NOR bảo vệ và credential giữ nguyên. |

[HTTPS lần đầu](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-https-first-attempt.tar),
[Web confirm và rollback](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-web-confirm-rollback.tar).
Hồi quy runner native đạt 55/55 với các UID của fixture được hỗ trợ;
kiểm riêng handoff và fault proof đạt 3/3.
[Log runner native](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-runner-regression.log).

### HTTPS chạy lại và đối chứng

Lần HTTPS thứ hai dùng fork mới, cài và activate B1 đạt với WAN bị hạ
trong lúc ghi slot. Từ snapshot đã activate, tạo hai fork cùng hash.
Fork bị hạ WAN khi boot B đọc lại NOR sau 895,486 ms, sau đó Root báo mất
hiệu lực phiên record. Đọc ngoại tuyến thấy cả plan và intent đã bền,
toàn sector NOR khớp effect, chưa có receipt hay last-good. Hai raw slot
khớp A0/B1. Dừng riêng guest đang lặp cùng lỗi và giữ ảnh để chẩn đoán.

Fork đối chứng giữ WAN kết nối. Boot B đạt, nhả source và có receipt cùng
last-good khớp toàn sector NOR. Mốc NOR readback của đối chứng là
893,077 ms. Kết quả xác nhận lỗi HTTPS khi hạ WAN lặp lại trong hai lần
chạy. Lần mất hiệu lực đầu tiên của phiên Root chưa được truy ra;
`protected_session` ghi nhận trạng thái phiên sau hiệu ứng.

CP2 đã có bằng chứng cài A/B qua cả hai đường khi hạ WAN và xác nhận B,
rollback A qua Web trong các ca đã chạy. Gate xác nhận B qua HTTPS khi
WAN bị hạ còn mở. Đã kiểm SHA của các archive, dọn bản chuyển, socket
QMP và bản sao đọc ngoại tuyến. Giữ các snapshot đã activate và hai ảnh
HTTPS indeterminate. [HTTPS chạy lại và đối chứng](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-https-retry-control.tar).

### Chẩn đoán và sửa Root receipt

Hai lần lỗi đều vào bước ghi receipt sau khi đã đọc lại NOR. Mốc
`receipt_readers_ready` cách lúc Root vào 935,864 ms và 938,093 ms. Root
rời confirm sau hơn 1.007 ms, trước khi receipt durable. Đường rolling
vẫn thử ghi receipt dưới scope confirm gốc. Nếu kiểm source hết hạn trong
scope này, phiên record mất hiệu lực và lần inspect sau trả
`protected_session`.

Root rolling giữ kết quả đọc lại toàn sector sau khi writer đã được reap.
Confirm trả `indeterminate` và kết thúc scope gốc. Inspect xác thực đối
chiếu lại plan và NOR bằng quyền storage hiện hành rồi ghi receipt và
last-good. Deadline confirm 1 giây, guard trước NOR và đường legacy giữ
nguyên. Native Ubuntu VMware đạt 592 ca, bỏ qua một ca cần loop device.
Regression thử hết hạn confirm sau effect, đối chiếu NOR và cấm dispatch
lại. ARM64 build khớp closure đã pin trừ đúng ba file vá của helper.

Replay từ đúng snapshot trước boot thử đã boot B và QMP hạ WAN. Helper
ARM64 mới được nạp từ payload chỉ đọc cho ca LAB. Root so identity file
đang chạy với file từ slot đã ký và từ chối trước confirm. Đọc ngoại tuyến
xác minh head health, hai ảnh slot và vùng NOR bảo vệ giữ nguyên. Biến NOR
duy nhất đổi là `BOOT_B_LEFT` từ 1 về 0 do tiêu thụ lượt boot thử. Lần
chạy này kết thúc trước gate xác nhận HTTPS.

Archive native, ARM64, serial, QMP và audit nằm trên Ubuntu VMware tại
`/var/tmp/rl10-checkpoint-evidence-20261209/rl10-cp2-root-receipt.tar`.
SHA-256 `c79586caae52c67acabf6bd645d7c1b5ad45c9a969547c859c62bbefba95033e`.
Lần chuyển đầu bị chặn vì workspace hết credits. Đã chuyển thành công
và đối chiếu SHA ở checkpoint ký LAB sau đó. Đã dọn bản sao của ca bị từ
chối sau khi xác minh archive. Giữ snapshot trước boot thử và helper
ARM64 đã kiểm SHA. [Archive chẩn đoán](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-root-receipt.tar).

### CP2 đạt trên bộ ảnh LAB đã ký

Người dùng đã duyệt bước ký LAB và chạy lại HTTPS. Bộ ảnh A0/B0/B1/A2 đã
qua kiểm chữ ký RAUC với CA LAB, đọc lại ảnh, manifest và reader note.
B1 dùng bundle 51.160.908 byte, SHA-256
`6677de696cf2d67d6c593b5357e4bbe6c9dda41a68a4195a3acf5a5620d66bd2`.
Rootfs B1 chứa đúng helper ARM64 đã vá và Root chạy helper đó từ slot B.
[Bằng chứng ký và đọc lại](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-signed-b1-provenance.tar).

Downloader nhận toàn gói qua TLS. SHA trong staging, bundle mà installer
nhận và gói B1 đã ký khớp nhau. QMP hạ WAN khi slot B đã ghi 6.774.784 byte.
Installer ghi đủ 268.435.456 byte và activate B1. Boot thử chạy từ fork của
snapshot đã activate. QMP hạ WAN khi guest báo slot B và giữ WAN tắt đến
khi Main xác nhận `receipt_verified` và Root nhả source.

Deadline confirm gốc là 1.000 ms. Trace ghi một grant, với đọc lại toàn
sector NOR ở 900,153 ms tính từ lúc Root vào confirm. Hai lần inspect ghi
receipt và last-good, mỗi lần ghi journal với số dispatch NOR bằng 0.
Audit sau khi QEMU dừng đối chiếu đúng operation, intent, plan, receipt,
last-good và SHA toàn sector NOR. Hai raw slot, vùng NOR được bảo vệ, dữ
liệu dịch vụ và credential vượt qua kiểm tra. Snapshot trước boot thử
giữ nguyên hash. [HTTPS WAN-off và audit ngoại tuyến](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-https-wan-off-signed.tar).

CP2 LAB đạt ngày 09/12/2026. Ca HTTPS dùng bộ ảnh LAB mới. Ca Web local,
cold reopen và rollback A dùng bằng chứng đã đạt ở bộ ảnh trước. Đã kiểm
SHA archive trên VM và Windows, dọn khoảng 1,30 GiB ảnh trung gian và giữ
bundle ký cùng snapshot đã activate. OTA-T15 với backend phát hành và đối
chiếu những ca còn thiếu trong OTA-T01–T16 vẫn thuộc nghiệm thu RL10.

## OTA-T15 — kiểm tra trạng thái cục bộ và đầu nhận phát hành

Ngày 09/12/2026, người dùng duyệt kiểm tra `installed`, `confirmed` và
`rolled_back` sau mất mạng, reboot và gửi lại. Khảo sát code, build
targets, cấu hình và tài liệu trong workspace. `sbk-edge-ota-transfer`
hiện nhận gói qua HTTPS hoặc socket upload. `sbk-edge-update-lab` trả trạng
thái trên kênh cục bộ. Chưa tìm thấy reporter OTA, endpoint/broker thử
nghiệm hoặc contract ghi nhận và đọc lại kết quả từ backend phát hành.

- Ubuntu VMware chạy `ota_update_test.py` với binary updater LAB hiện có
  trong network namespace riêng, không có route. Đạt 9/9. Gồm mất ACK
  cục bộ rồi restart và đọc lại receipt mà không lặp hiệu ứng, cùng
  rollback pending tồn tại qua restart. SHA của binary và hai file
  fixture khớp trước/sau. [Log native 9/9](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-t15-local-recovery.tar).
- Đọc lại archive CP2 đã kiểm SHA. Ca HTTPS xác minh receipt
  `installed` đúng job/hash slot B và Main xác nhận B khi WAN vẫn tắt.
  Ca Web của cohort trước xác minh cold reopen bằng boot ID mới và
  fallback A sau ba lần boot B lỗi. Archive host audit đối chiếu receipt
  và last-good của rollback với toàn sector NOR. [Đối chiếu bằng chứng cục bộ](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-t15-existing-boot-evidence.json).

OTA-T15 còn mở. Đầu vào cần có là backend staging, giao thức và contract
publish/ACK, cùng quyền truy vấn trạng thái đã commit bằng danh tính
test. Sau khi có contract, xác định reporter sẵn có hoặc trình riêng
phạm vi nối kết quả bền vững của updater vào kênh đó. Giữ format journal
và guard OTA hiện hành trong phạm vi kiểm tra này.

Ca tích hợp cần cắt mạng trước khi gửi, cắt phản hồi sau khi backend
commit, restart reporter và reboot gateway khi kết quả còn chờ ACK.
Khôi phục mạng, gửi lại cùng định danh sự kiện, rồi đọc lại backend.
Đối chiếu gateway/job, release, trạng thái và thứ tự chuyển phase. Cùng
một sự kiện được gửi nhiều lần vẫn có một kết quả được ghi nhận. Gửi lại
`installed` cũ phải giữ nguyên kết quả mới hơn. Kiểm riêng ACK cấp ứng
dụng sau commit, cùng transport retry và việc khôi phục từ journal.

### Phương án dựng staging OTA-T15 trên Ubuntu VMware

Đề xuất triển khai một lượt sau khi duyệt phạm vi mã mới. Đầu nhận staging
LAB dùng HTTPS và SQLite trên VM. Reporter LAB trong guest ARM64 gửi kết
quả từ các bước OTA đang chạy bằng bundle đã ký. VMware đã có Python,
TLS và SQLite. Đã kiểm VM có thể mở cổng loopback, rootfs B1 có các module
TLS và SQLite. Kiểm import và handshake thực tế trong checkpoint đầu.

| File hoặc component dự kiến | Thay đổi |
| --- | --- |
| `tools/qemu/rl10_ota_reporting_lab.py` | Đầu nhận HTTPS, SQLite cho lịch sử và trạng thái theo job, ACK sau commit, truy vấn readback và điều khiển fault trong process runner. |
| `tests/integration/gateway_ota_reporting_lab.py` | Reporter dùng kho pending bền qua reboot, retry có giới hạn, xác thực endpoint TLS và chỉ bỏ pending sau ACK đúng event. |
| `tests/integration/gateway_cow_rl09.py`, `tests/integration/gateway_cow_health.py` | Hook LAB opt-in sau khi quy trình hiện có xác minh receipt install, confirm hoặc fallback. Khôi phục pending khi boot từ state hiện có. |
| `tools/qemu/run-rl09-cow-lab.py`, `tools/qemu/run-ota-signed-install-lab.py`, `tools/qemu/rl10_ota_fault.py` | Truyền cấu hình fixture đã kiểm hash, nối riêng NIC WAN tới receiver trong lab, hạ và bật WAN theo mốc báo cáo, boot lại từ đĩa đã dừng. Mode cũ giữ nguyên mặc định. |
| `tests/unit/update/rl10_ota_reporting_test.py`, tài liệu RL10 và `SESSION.md` | Kiểm xử lý commit, replay, lỗi, receipt binding và lưu kết quả mỗi checkpoint. |

Reporter lấy `installed` từ receipt cài đặt bền vững đã khớp job và hash
slot đích. Nó lấy `confirmed` từ receipt và last-good đã xác minh trên slot
mới, lấy `rolled_back` từ fallback đã xác minh trên boot của slot nguồn.
Mỗi event ghép định danh thiết bị LAB, job, generation, release, phase và
định danh receipt. Retry/reboot dùng lại cùng event ID và payload. Phạm
vi thử reboot là sau khi event đã commit vào outbox và còn chờ ACK. Chỉ
process có quyền đọc proof hiện có mới được phát sinh event. Receipt không
đầy đủ hoặc sai binding giữ pending hoặc trả lỗi.

Server dùng một transaction để ghi event và cập nhật trạng thái job.
Cùng ID/cùng nội dung trả lại ACK của event đã commit. Cùng ID/khác nội
dung bị từ chối. Sự kiện cũ gửi lại giữ nguyên trạng thái mới hơn của job.
Kênh báo cáo chạy sau commit, dùng dữ liệu tối thiểu và không tham gia
deadline 1 giây của confirm hoặc các kiểm tra NOR. Kết quả mạng không
thay đổi quyết định cài, xác nhận hay rollback. Giữ schema journal, API
OTA đang dùng và signed helper. Hồ sơ báo cáo LAB có version riêng và
dữ liệu mới trong namespace riêng, không cần migration dữ liệu hiện tại.
Ghi provenance ảnh và payload. Kiểm điều kiện tái dùng bundle trước boot.

1. **CP1 native trên Ubuntu VMware.** Chứng minh TLS/identity, ACK sau
   commit, reporter restart, receiver restart, replay cùng nội dung, trùng
   ID khác nội dung, event cũ đến muộn và phục hồi khi commit xong nhưng
   báo cáo chưa được ACK. Dữ liệu/queue/retry có giới hạn trong fixture.
2. **CP2 QEMU dùng receipt thật.** Với từng trạng thái, hạ WAN trước gửi,
   kiểm server chưa có event, reboot guest trong khi pending rồi nối lại.
   Gây mất ACK sau lần server đã commit, để reporter gửi lại cùng ID.
   Truy vấn DB hoặc API readback xác minh lịch sử có một bản ghi cho mỗi
   event và trạng thái cuối đúng. Chạy một nhánh boot B được xác nhận và
   một nhánh boot lỗi dẫn tới fallback A. Cùng job ID giữa hai fork dùng
   hai danh tính LAB riêng. Kiểm NOR, slot, dữ liệu và số effect như
   các ca OTA đã chạy.
3. **Bằng chứng.** Lưu hash source/artifact, QMP WAN, boot ID, lượt gửi,
   thứ tự commit/ACK/retry và readback theo job. Dọn DB, chứng thư/key LAB,
   socket và ảnh phụ sau khi xác minh archive. Giữ artifact có tham chiếu.

Khi đủ bằng chứng, ghi OTA-T15 đạt trên staging LAB. Đối chiếu backend
phát hành và những hàng còn thiếu của ma trận trước khi gạch RL10.

#### Checkpoint native OTA-T15 LAB

Người dùng đã duyệt triển khai LAB ngày 09/12/2026. Đầu nhận HTTPS lưu
event và trạng thái job trong một transaction SQLite trên VMware.
Reporter ghi hàng đợi SQLite trên disk state của guest và chỉ đánh dấu
đã gửi sau khi nhận ACK ứng dụng khớp event. Cấu hình chỉ dùng khi host
runner opt-in. Sau hook health hiện có, reporter đọc record cài đặt và
rolling head đã commit, đối chiếu binding và digest, rồi gửi theo WAN
qua forwarding giới hạn của QEMU. Default của runner và helpers Root
đã ký giữ nguyên. Thư mục báo cáo LAB tách khỏi journal OTA.

Native đạt 7/7 trên Ubuntu VMware, gồm TLS thật, từ chối CA/token sai,
ACK bị mất sau commit, mở lại kho pending, xử lý gửi trùng và event cũ.
Đọc offline từ ảnh state đã ký xác nhận reporter chọn đúng receipt
install và health đã commit. Đã lưu hai lỗi chuẩn bị thử nghiệm và sửa
theo ảnh thật, gồm manifest payload chỉ đọc và giới hạn file bank cần
tính cả 80 byte header. [Bằng chứng CP1](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-t15-lab-cp1.tar).

#### OTA-T15 LAB đạt trên QEMU ARM64

Ca chạy dùng snapshot B1 đã ký và activate từ CP2 HTTPS. `installed` được
lấy từ receipt đã commit của lần cài gốc, khớp job và hash slot B. Từ fork
đã kiểm hash, boot B và qua Root confirmation/signed-pair hiện hành để
tạo `confirmed`. QMP hạ đúng link WAN trước khi reporter gửi. Cả hai event
ở trạng thái pending và DB server rỗng. Boot lại guest với boot ID mới,
mở WAN theo QMP và gửi lại cùng hai event ID. Với từng event, server
commit SQLite, đóng kết nối trước ACK, nhận lần gửi tiếp theo và ACK
bản ghi sẵn có. DB có hai event và một job ở `confirmed`.

Tiếp tục trên cùng lineage và thiết bị thử nghiệm. Ba lần lỗi startup B
làm bootloader quay về A. Root xác minh fallback rồi reporter đưa
`rolled_back` vào outbox khi WAN tắt. DB vẫn ở `confirmed`. Reboot A mở
lại pending, gửi sau khi WAN lên, nhận mất ACK sau commit và gửi lại
cùng ID. QEMU kết thúc 0. Đọc SQLite và đối chiếu QMP/boot ID thấy đủ
ba event duy nhất, sáu lượt tới server và trạng thái cuối `rolled_back`.

Deadline gốc giữ 1.000 ms. Đọc lại NOR tại 895,412 ms ở trial B,
968,841 ms ở cold B và 959,717 ms ở fallback A, tính từ lúc Root vào
confirm. Mỗi pha xác nhận có một hiệu ứng xác nhận. Audit độc lập từ
disk sau khi guest dừng khớp receipt, last-good, SHA toàn sector, vùng NOR
bảo vệ và hai raw slot. Ở reboot chỉ để gửi báo cáo, NOR chỉ tiêu thụ
một lượt boot A. Pending được gửi từ journal LAB tách riêng, ngoài đường
Root/NOR. [Bằng chứng QEMU, QMP và readback SQLite](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-t15-lab-cp2.tar).

Đã xác minh SHA archive ở VMware và Windows, xóa DB, chứng thư/key staging
và các ảnh LAB tạm. Giữ snapshot B1 gốc và cache đang dùng. OTA-T15 đạt
phạm vi LAB. Việc nối backend phát hành thực và các ca còn thiếu trong ma
trận vẫn là phần nghiệm thu RL10.

## Đối chiếu ma trận đóng RL10

Rà theo tiêu chí roadmap, môi trường và bằng chứng hiện có. Các ca LAB
đóng được phần đã ghi rõ. Cột còn thiếu quyết định nội dung chạy lại.

| Mã | Bằng chứng hiện có | Còn thiếu để chốt |
| --- | --- | --- |
| OTA-T01 | Chuỗi ký B1 → A2 → B3 → A4 → B5 đi hai chiều, xác nhận đúng generation trên QEMU. [RL09](rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware) | LAB đã có. Đối chiếu target layout, bootloader và A/B khi nghiệm thu board. |
| OTA-T02 | Native RAUC kiểm chữ ký, unsigned, tamper, sai hash, sai CA, sai EKU và cert hết hạn. Slot fixture giữ nguyên. [Checkpoint native](#kiểm-bổ-sung-trên-ubuntu-vmware) | Chạy với keyring phát hành và gói ký bằng dev key thật để chứng minh từ chối trước boot thử. |
| OTA-T03 | Gói đúng chữ ký nhưng sai platform bị preflight từ chối. Native thêm 5 ca ABI/layout/capability/schema và policy liên quan. [Checkpoint native](#kiểm-bổ-sung-trên-ubuntu-vmware) | Chạy negative tích hợp với profile phát hành rồi đọc lại active slot và boot state. |
| OTA-T04 | LAB đạt HTTPS và Web local trên QEMU ARM64. Reset sau khi ghi 65.536 byte, boot lại cùng slot A, dọn `incoming` rồi truyền lại 51.160.908 byte từ byte 0. SHA gói, raw slot và NOR đã đọc lại. [CP2 HTTPS](#cp2-t04-reboot-khi-đang-truyền-trên-qemu-arm64), [CP2 Web](#sửa-thời-hạn-đăng-nhập-web-t04) | Hoàn tất phạm vi LAB. |
| OTA-T05 | HTTPS từ chối URL thử nghiệm hết hạn bằng HTTP 403 và body cùng kích thước nhưng sai hash. URL mới tải toàn gói với đúng hash và không gửi Range. [Checkpoint native](#kiểm-bổ-sung-trên-ubuntu-vmware) | Đối chiếu URL/token do backend phát hành thật cấp và chính sách cấp lại URL. |
| OTA-T06 | Native có fault cut ở staging/journal, gồm lỗi I/O và mất ACK. QEMU ngắt khi B đã ghi 12 MiB, cold boot vào A và B vẫn còn 0 lượt boot. Hai raw slot và vùng NOR bảo vệ được đọc lại. Có thêm checkpoint phục hồi trước/sau confirm. [Checkpoint native](#kiểm-bổ-sung-trên-ubuntu-vmware), [Recovery QEMU](ota-pre-confirm-source-qemu-checkpoint.md), [Checkpoint kết thúc LAB](#nghiệm-thu-rl10-lab-trên-ubuntu-vmware) | Power-cut vật lý trên board qua download, verify, install, đổi boot state, trial và confirm. |
| OTA-T07 | QEMU tự fallback A cả khi B lỗi trước startup và khi Runtime treo đủ ba lượt boot. Ca treo kiểm Root receipt ở A, deadline 1 giây và NOR offline. [Web rollback](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-web-confirm-rollback.tar), [Runtime treo](../../build/evidence/rl10-ota-transfer-20261209/rl10-t07-runtime-stall.tar) | Kiểm lỗi kernel và driver theo board, cùng báo lý do rollback qua backend phát hành. |
| OTA-T08 | Đạt LAB trên QEMU cho bốn phụ thuộc riêng. B xác nhận sau mất WAN, tắt receiver Cloud LAB, gỡ SA IPsec ở peer hoặc dừng peer Modbus PCS tùy chọn. [WAN](../../build/evidence/rl10-ota-transfer-20261209/rl10-cp2-https-wan-off-signed.tar), [Cloud](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-cloud-r2.tar), [IPsec](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-vpn-r4-cp2.tar), [Modbus](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-pcs-cp2.tar) | Xác minh theo profile phát hành với IKE/strongSwan, Cloud phát hành và thiết bị thực. |
| OTA-T09 | Native từ chối gói ký khi filesystem staging chỉ còn 8 MiB và từ chối gói vượt 512 MiB. Cả hai chỉ còn khóa owner, không có gói dở. Đối chứng đủ chỗ import đúng SHA-256. QEMU job5 chặn reserve khi đầy quota. [Native VMware](../../build/evidence/rl10-ota-transfer-20261209/rl10-lab-matrix-final-native-20261210.tar), [RL09](rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware) | Đối chiếu budget, full-disk và lỗi I/O trên storage board, đọc lại active slot và dữ liệu. |
| OTA-T10 | LAB đạt CLI Root dùng chung. HTTPS cài và activate đúng một lần. Gói Web vào cùng owner, hủy trong lúc ghi B, chờ installer kết thúc và chặn activate. Gửi lại trả trạng thái bền, NOR và slot được đối chiếu. Native kiểm thêm hủy trước ghi. [Kết quả T10](#checkpoint-t10-job-cài-từ-staging) | Hoàn tất phạm vi LAB của supervisor. |
| OTA-T11 | QEMU Runtime LAB đạt hai nhánh. Còn claim thì `deferred` trước launch installer. Completion đúng cho phép ACK `held`, cài và activate B1. Kiểm offline raw slots và NOR. [CP2 Runtime](#ack-maintenance-từ-runtime-trong-lab) | Hoàn tất phạm vi LAB của adapter `seqpacket-lab-v1`. |
| OTA-T12 | QEMU rollback đúng cặp software/profile/data, đọc lại config, polling, time, IEC104 và bảo toàn credential. [RL09](rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware) | LAB đã có cho các owner trong fixture. Đối chiếu dữ liệu/profile thực khi nghiệm thu board. |
| OTA-T13 | RAUC native đạt 6 phép kiểm ký và xác minh qua ba keyring LAB cũ, chuyển tiếp, mới. LAB đã có security floor và bảo toàn identity khi rollback. [Checkpoint native](#kiểm-bổ-sung-trên-ubuntu-vmware), [Admission](ota-release-admission-plan.md), [RL09](rl09-remaining-integrated-gates-plan.md#nghiệm-thu-rl09-trên-ubuntu-vmware) | Kiểm quy trình đổi trust và downgrade theo trust chain phát hành, cùng vòng đời credential Cloud/VPN và last-good theo profile target. |
| OTA-T14 | Web admin đọc đúng `transfer_interrupted`, `staged`, `installed`, `confirmed` và `rolled_back` trong các ca QEMU. Ba kết quả sau cài khớp receipt Root của cùng job B1 qua hai boot khác nhau. [Web transfer r13](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-web-transfer-r13.tar), [Đọc lại receipt](#web-đọc-receipt-cài-đặt-và-xác-nhận-t14) | Hoàn tất phạm vi LAB. |
| OTA-T15 | LAB đạt 3/3 phase qua mất WAN, reboot, mất ACK và gửi lại. DB staging có đúng ba event, trạng thái cuối `rolled_back`. [QEMU và SQLite](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-t15-lab-cp2.tar) | Nối và đối chiếu cùng kịch bản với backend phát hành thực. |
| OTA-T16 | QEMU kiểm bootloader dừng khi cả hai slot lỗi. Đã sửa và kiểm lại `bootargs` khi thiếu kernel, `booti` lỗi và A còn boot được. [Checkpoint kết thúc LAB](#nghiệm-thu-rl10-lab-trên-ubuntu-vmware), [Legacy recovery](ota-legacy-recovery-bootstrap.md) | Chạy factory recovery trên board khi cả hai slot lỗi hoặc hardware config bất khả dụng, với WAN/VPN/Cloud tắt. |

### Kiểm bổ sung trên Ubuntu VMware

Checkpoint native ngày 09/12/2026 dùng Ubuntu 22.04.5 LTS x86_64. Bộ test
component được chọn theo ma trận và dùng lại build cache đã pin. Phép
thử truyền dùng đúng bundle B1 đã ký, 51.160.908 byte, với downloader và
Manager Web native. Checkpoint chạy process trong môi trường LAB cách ly.
Kết quả QEMU trong bảng lấy từ các checkpoint đã lưu trước đó.

- RAUC 1.15.2 đạt **10/10** ca với gói ký và ảnh file thử nghiệm. Sáu
  trường hợp kiểm CA xác nhận keyring cũ chỉ nhận signer cũ, keyring
  chuyển tiếp nhận cả hai và keyring mới chỉ nhận signer mới. Hai file
  slot kiểm đối chứng giữ nguyên SHA. Test host xác minh 20 lượt gọi hai
  executable cài/trial bị từ chối khi thiếu hoặc sai context.
- Đã dừng đột ngột process ghi sau khi HTTPS nhận 49.152 byte và khi
  Web local nhận 65.536 byte. Cả hai chưa có `ready`. Lần chạy kế tiếp
  phục hồi staging, nhận nguyên gói với kích thước và SHA khớp. HTTPS
  ghi nhận `transfer_interrupted` với URL thử nghiệm cũ và
  `hash_mismatch` với body sai. Ba lượt HTTPS của ca kiểm URL/hash đều
  bắt đầu từ byte 0.
- Staging **7/7**, confirmation **9/9**, release compatibility **5/5**,
  trial health **4/4**, service health **4/4**, control arbitration
  **4/4**. Supervisor process test đạt cả năm điều kiện trong log
  `t11-maintenance.log`. Bước xác minh RAUC đạt sau khi bổ sung đường
  dẫn đến `mksquashfs` LAB đã pin vào `PATH`; archive giữ cả log lỗi ban đầu.

Archive chứa 59 tệp bằng chứng và manifest SHA-256. SHA-256 archive là
`a941712a840eeb3eac66f1a2fa8bf5e49a32f5e3de165676c967ece9a7082f4a`.
Đã đối chiếu archive ở VMware và Windows, kiểm từng digest trong manifest
và dọn khoảng 50 MiB scratch VM gồm fixtures, key LAB và output build tạm.
Snapshot B1, bằng chứng và cache incremental được giữ lại.
[Archive checkpoint native](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-matrix-vmware-native.tar).

Ngày 10/12/2026, Ubuntu VMware chạy lại staging **28/28**, Root job record
**43/43**, Root confirmation **38/38** và supervisor **34/34**. Bộ test
boot theo generation đạt **50/50** với script `bootargs` mới. Ca đối chứng
T09 dùng cùng bundle ký B1 51.672.908 byte trên staging đủ chỗ, đọc lại gói
với đúng SHA-256. Nhánh thiếu chỗ dùng tmpfs 8 MiB riêng. Nhánh quá giới hạn
dùng file 512 MiB + 1 byte. Hai nhánh từ chối chỉ tạo `owner.lock`.
Đọc lại sáu checksum ảnh của checkpoint trước và sau native cho cùng kết
quả. Archive 41 tệp đã được xác minh trên Ubuntu và Windows, gồm SHA-256
của 40 tệp theo manifest. Đã thu hồi 100.968 KiB output phụ của T09 sau khi
lưu bằng chứng. [Archive native](../../build/evidence/rl10-ota-transfer-20261209/rl10-lab-matrix-final-native-20261210.tar).

### Nghiệm thu RL10 LAB trên Ubuntu VMware

Ngày 10/12/2026 đã đối chiếu đủ OTA-T01–T16 và chốt phần RL10 LAB có thể
nghiệm thu bằng native Linux, QEMU ARM64 và staging nội bộ. Deadline Root
1.000 ms và kiểm NOR giữ nguyên. OTA-T16 đạt phần kiểm bootloader trong
LAB. Đường factory recovery nằm trong tiêu chí board bên dưới.

- **T06.** QMP đo slot B đã ghi 12.582.912 trong 268.435.456 byte khi
  ngắt tiến trình QEMU. A giữ SHA của ảnh ký. B khác cả ảnh cũ và ảnh ký
  hoàn chỉnh. Chưa có kết quả cài hay activate. Boot lạnh chọn A với
  `A_LEFT=1`, `B_LEFT=0`. ID boot mới khớp ở Root, startup và thiết bị
  gốc `SBKLAB-A`. Hai slot không đổi thêm và vùng NOR bảo vệ khớp SHA sau
  boot lạnh. Oracle ban đầu so hai cách viết UUID. Đã kiểm lại từ serial
  và raw image của chính lượt chạy, dùng UUID đã parse, không boot lại.
- **T16.** Bản trước sửa lưu `bootargs` tạm của B khi tiếp tục sang A.
  Bản sửa chỉ đổi script boot LAB, dùng các ảnh đầu vào đã ký và fork
  riêng theo từng ca. Sau sửa, hai nhánh lỗi đọc kernel và lỗi định dạng
  kernel đều thử B rồi A ở lần đầu, chỉ A ở lần sau, rồi dừng khi hết
  lượt. Đối chứng B lỗi và A tốt chuyển tiếp tới kernel A. Tổng cộng bảy
  lượt QEMU, có cả `bootargs` vốn vắng và `bootargs` đặt sẵn. Mọi giá trị
  `bootargs` ban đầu và vùng NOR bảo vệ đều giữ nguyên. Oracle kiểm
  `fileaddr` và `filesize` theo đúng lần U-Boot load thành công gần nhất.
  [Hành vi script boot LAB](ota-qemu-uboot.md#boot-theo-cặp-slot-khi-kernel-lỗi).

Đã kiểm 60 tệp và 59 digest SHA-256 trong archive QEMU trên Ubuntu và
Windows. Đã dọn 6.093.512 KiB scratch còn lại khi QEMU và worker đã dừng.
Giữ cả hai snapshot cha, cache incremental và archive bằng chứng.
[Archive QEMU T06/T16](../../build/evidence/rl10-ota-transfer-20261209/rl10-lab-matrix-final-qemu-20261210.tar).

### Điều kiện nghiệm thu RL10 toàn phần còn mở

- **Backend và đầu vào phát hành** phục vụ URL/token thật của T05, Cloud
  của T08, nhận idempotent `installed`, `confirmed` và `rolled_back` của
  T15 cùng lý do rollback online của T07. T02/T03/T13 cần bundle, keyring,
  trust chain và profile phát hành tương ứng.
- **Board/HIL** xác nhận power-cut T06, storage T09 và factory recovery
  T16. Khi nghiệm thu target, chạy lại A/B và rollback dữ liệu của
  T01/T12, cùng các lỗi kernel/driver phụ thuộc board của T07.
- **T08 LAB** đã kiểm bốn phụ thuộc độc lập. Cấu hình phát hành của VPN,
  Cloud và thiết bị hiện trường nằm trong các mốc backend và board.

RL10 toàn phần còn mở đến khi các yêu cầu trên có kết quả theo đúng môi trường.

### Checkpoint chuẩn bị T04, T10, T11 và T14

- **T04:** Kiểm chỉ đọc hai raw slot A0 và B1 đã ký trên VMware. Hai
  executable nhận gói chưa có ở các thư mục chương trình của guest. Runner
  CP2 hiện nhận gói trên host trước khi bàn giao cho guest. Gate reboot
  giữa lúc truyền trong QEMU vẫn mở.
- **T10/T11:** Chạy supervisor native **5/5** trong namespace riêng với
  actor fixture có kiểm credential socket thật. T10 chặn invocation thứ
  hai khi installer đang chạy, chờ installer đang ghi kết thúc khi có
  yêu cầu dừng, không activate sau khi dừng và không chạy lại effect khi
  kết quả trước mơ hồ. T11 chặn vòng đời ngay tại hold khi hold lỗi,
  phản hồi lặp hoặc sai Manager. Đã kiểm thêm policy sai reservation và
  hold/prepare không khớp operation. Hai tệp test/supervisor chạy đúng SHA
  của workspace. T10 còn thiếu ca từ hai transport đến cùng install
  owner và hủy theo job. T11 còn thiếu ca maintenance với Runtime thực.
- **T14:** Đối chiếu mã đăng ký route Manager HTTPS của build VMware
  hiện tại. `POST /api/v1/ota/upload` có trong build. Route đọc kết quả
  job chưa có. SHA của `https_main.cpp` khớp workspace.

Archive và sáu digest đã đối chiếu trên Ubuntu VMware và Windows, SHA-256
`25e486a7120e21bca76e35fa05c8c4ea33054f38682e6e885d4f4c40574dc0e2`.
Đã xóa scratch của lượt này sau khi tiến trình test dừng và giữ ảnh LAB
đã ký. Lượt này chưa boot QEMU mới và chưa sửa mã nguồn.
[Archive preflight và supervisor](../../build/evidence/rl10-ota-transfer-20261209/rl10-ota-remaining-vmware-preflight.tar).

### Kế hoạch kiểm tiếp T04, T10, T11 và T14 trên VMware

Người dùng đã duyệt triển khai LAB theo thứ tự CP2 T04 → T10 → T11 → T14.
Các ca release và board để riêng theo yêu cầu hiện tại.

| Pha | Phạm vi dự kiến và cách xác minh |
| --- | --- |
| **T04 — reboot giữa lúc truyền** | Tạo bộ ảnh LAB ARM64 có đúng `sbk-edge-ota-transfer`, `sbk-edge-manager-web` và thư viện cần thiết, với closure và hash riêng. Dùng `tools/qemu/prepare-rl10-cp2.py`, phần điều khiển `tools/qemu/rl10_ota_fault.py` và guest fixture mới `tests/integration/gateway_ota_ingress_lab.py`. Dùng staging bền trên đĩa riêng của fork. Từng nhánh HTTPS/Web có chứng cứ guest đã ghi một phần gói và chưa có `ready` trước QMP reset, boot ID mới sau reset, lần thử cũ trả lỗi và được dọn, lần mới bắt đầu byte 0 và có đủ chữ ký/hash. Đối chiếu hai raw slot, lựa chọn A/B và NOR trước/sau. |
| **T10 — một install owner và hủy** | Bổ sung ca chạy từ hai entry point thật trong `tests/integration/gateway_ota_ingress_lab.py`, trao quyền install qua đường Root LAB hiện có. Lặp cùng job ở các pha trước install, lúc ghi slot và khi đã activate. Xác minh một lần cài, request khác nhận bận, hủy sớm không ghi slot, yêu cầu hủy lúc ghi chỉ có hiệu lực ở cut an toàn và không phát activation ngoài quy tắc. Nếu đường điều phối hiện có thiếu contract hủy theo job, ghi blocker trước khi mở phạm vi mã điều phối. |
| **T11 — Runtime maintenance** | Dùng Runtime ARM64 của LAB và phần điều phối trong `tests/integration/gateway_ota_ingress_lab.py`. Kiểm Runtime không xác nhận hoặc còn lệnh vận chuyển chưa quiescent, sau đó thử đối chứng xác nhận hợp lệ. Bằng chứng negative cần trạng thái deferred, boot ID và slot/NOR giữ nguyên, zero dispatch install và zero replay lệnh quá hạn. Nếu thiếu nguồn ACK Runtime có thẩm quyền cho install, ghi interface thiếu và trình phạm vi riêng. |
| **T14 — đọc kết quả sau reconnect** | `apps/manager/web/https_main.cpp`, `apps/manager/web/ota_upload.*` và `apps/update-agent/ota_ingress.*`, `ota_transfer_main.cpp` dự kiến bổ sung đọc trạng thái theo job qua IPC xác thực hai đầu như upload. Updater cung cấp trạng thái bền đã đối chiếu với job/receipt; Web chỉ đọc với quyền admin và chỉ trả dữ liệu giới hạn. Test `tests/pl10` và fixture QEMU ở trên kiểm mất phiên, đăng nhập lại, sai job, từ chối role viewer và kết quả `confirmed`/`rolled_back` khớp journal. |

T04 và T14 chia sẻ phần trạng thái transfer. Hiện `identity.json` được
ghi ở cuối staging và `recover()` dọn `incoming` trước lần thử mới. Để
client đọc được kết quả của lần thử bị reboot, đề xuất ghi durable marker
cho đúng job/attempt trước khi nhận body trong `apps/update-agent`, dưới
cùng ownership quản lý staging. Khi mở lại, đối chiếu artifact `ready`
trước khi kết luận lần thử thất bại, ghi lỗi đúng job nếu lần thử chưa
publish. CP1 kiểm mất hiệu lực trước ghi, mất ACK sau publish, restart lặp
lại và caller sai job. Giữ các format staging/journal đã phát hành và
hành vi caller cũ, bổ sung contract đọc tùy chọn. Dữ liệu cũ thiếu marker
được báo không có kết quả cho lần thử đó.

Chạy CP0/CP1 native trước, sau đó CP2 một QEMU mỗi lượt theo fork có hash
đã xác minh. Giữ deadline xác nhận 1 giây, phạm vi ghi NOR và thứ tự kiểm
quyền hiện hành. Chỉ archive báo cáo, serial, QMP, hash và readback cần
thiết. Kiểm archive trước khi dọn ảnh, khóa và output tạm; giữ baseline.

### CP1 trạng thái lần truyền và runner T04

`sbk-edge-ota-transfer --track` bật lưu trạng thái tùy chọn trên `listen`
và `fetch`. Provision thư mục anh em `<staging>.transfer`, mode 0700,
cùng UID updater. `status <staging> <job>` đọc kết quả với cùng tùy chọn.
Updater giữ staging owner lock qua duyệt attempt, ghi marker và publish.
Marker `transfer.state` giữ một job/lần thử gần nhất trên mỗi staging
root. File tạm `transfer.next` chỉ phục vụ ghi đồng bộ và đổi tên nguyên
tử. Staging v1 và các tùy chọn CLI cũ giữ tương thích.

Marker pending được đồng bộ trước khi chuyển byte đầu vào staging. Nếu
tiến trình bị dừng, khi tra cứu hoặc nhận lần thử mới updater đối chiếu
`ready` theo đúng identity và hash. Khi chưa có `ready`, recovery dọn
`incoming` và ghi `transfer_interrupted` dưới lock. Job khác không được
đọc trạng thái hoặc sửa marker sẵn có. Nếu đã publish đúng gói thì trạng
thái được mở lại là `staged`. Lỗi I/O, hash không khớp lúc đối chiếu hoặc
quá deadline trả lỗi để giữ nguyên bằng chứng.

Manager Web có `GET /api/v1/ota/status` với header `X-OTA-Job` và session
admin. Hai đầu Unix socket kiểm UID theo cùng cấu hình của đường upload.
Request không có body hoặc query, response dùng `Cache-Control: no-store`.
Hiện route đã đọc được kết quả pha truyền. Kết quả cài, xác nhận và
rollback vẫn cần nối vào trạng thái bền của install owner cho T14 đầy đủ.

Native trên Ubuntu VMware đạt bộ process HTTPS/Web gồm ca dừng trước
publish, từ chối job sai, phục hồi, và đối chiếu cut pending/ready bằng
bytes thực của giao dịch đã publish. Web đạt kiểm role viewer, kết thúc
phiên, đăng nhập lại và đọc cùng job. Hồi quy runner QMP/handoff **4/4**.
SHA-256 archive `1f74b803b7764cb7c0e5d95e0ce255e10e5421423f712af8fb36e935d934b53c`.
[Bằng chứng CP1](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-t14-cp1-native.tar).

### CP2 T04 reboot khi đang truyền trên QEMU ARM64

Bộ ảnh LAB ghép A0/B0 và kernel đã ký với payload chỉ đọc chứa executable
ARM64 của updater, Manager Web, Runtime IPC fixture, OpenSSL và thư viện
được đo. libcurl Noble có 35 thư viện phụ thuộc. Phạm vi đóng gói updater
LAB cho phép tối đa 40, mặc định của các helper khác vẫn là 32. Code và
bytes của signed slot không đổi. Dùng NOR mới khi baseline đã kiểm chỉ còn
một lượt boot A. QEMU chạy tuần tự cho từng transport.

HTTPS đã đạt. Guest ghi 65.536 byte đầu của B1 rồi QMP phát `system_reset`.
Boot ID thay đổi, cùng chọn A. Updater đọc được `transfer_interrupted`,
dọn `incoming` và tải lại 51.160.908 byte không dùng Range. SHA-256 của
artifact đã staging khớp B1 đã ký. Đọc ngoại tuyến kiểm marker, metadata
và bytes thực của artifact, đồng thời xác minh hai raw slot và vùng NOR
bảo vệ giữ nguyên. Chỉ có hai lượt boot A bị tiêu thụ.
[QMP, serial và đọc ngoại tuyến HTTPS](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-https-qemu.tar).

Ở các lượt chẩn đoán, cấu hình OpenSSL và loopback IP được provision riêng
cho guest tối giản. Fixture đồng bộ dữ liệu khởi tạo trước khi tạo OTA
writer để reset chỉ cắt quá trình truyền. Web local trên instruction clock
trả HTTP 504 ở đăng nhập sau 2.152 ms, trước khi upload. Runner Web dùng
wall clock với TCG đa luồng để thử lại. Lượt r8 trả HTTP 504 sau 2.350 ms.
R9 dùng fixture chỉ chạy các service cần cho upload, giữ thời hạn đăng
nhập, KDF và TLS hiện hành. Lần đăng nhập đầu đạt. Guest ghi 65.536 byte
B1, QMP reset đúng tại mốc đó, và boot lại A với boot ID mới. Lần đăng
nhập sau reboot trả HTTP 504 `request_deadline` sau 2.320 ms, trước
upload lại. Runner kết thúc exit 1. Đọc ngoại tuyến sau khi replay journal
trên bản sao xác nhận cùng job có `transfer_interrupted`, `incoming` và
`ready` đều vắng, hai raw slot và phần NOR bảo vệ giữ nguyên SHA hoặc
bytes. SHA ảnh state gốc trước và sau audit khớp.

Tại checkpoint r9, T04 Web còn thiếu upload lại từ byte 0. Đã kiểm archive SHA-256
`bcce774a28a4ee6a6e053ef15325470fa495ac050cb6d5fd17e99083769bc6b0`
và 10 digest thành viên trước khi dọn xấp xỉ 1 GiB ảnh tạm r9. Giữ bộ ảnh
ký và build incremental cho lần tiếp theo.
[Build ARM64 và boot chẩn đoán đầu](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-arm64-first-boot.tar).
[Chẩn đoán Web r5–r8](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-web-diagnostics.tar).
[QMP, serial và đọc ngoại tuyến Web r9](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-web-r9-qemu.tar).

### Sửa thời hạn đăng nhập Web T04

Người dùng duyệt xử lý HTTP 504 khi đăng nhập lại. `POST /api/v1/auth/session`
dùng ngân sách monotonic 3 giây, đủ dư so với mốc 2,32 giây đã đo ở r9.
Giới hạn này bao gồm chờ worker và xác minh mật khẩu. Khi vượt giới hạn,
backend tiếp tục trả 504 và không cấp phiên. PBKDF2 giữ 600.000 vòng, TLS,
role, rate limit và thời hạn các route còn lại giữ nguyên. Fixture TLS
chỉ cấp SAN tương ứng với hostname hoặc IP được dùng, để test hostname
sai tiếp tục kiểm đúng. Deadline xác nhận OTA 1 giây và kiểm NOR ở Root
không đổi.

Native dùng fixture làm chậm lời gọi KDF thật. Bản cũ trả 504 sau 2.301 ms.
Bản sửa trả 200 và cấp cookie sau 2.315 ms, vẫn trả 504 và không cấp cookie
sau 3.201 ms. Kiểm HTTPS qua bốn cấu hình, role, expiry, TLS và OTA với
gói B1 đầy đủ đạt. Build ARM64 incremental đạt từ cùng source Manager Web.
[Native và ARM64](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-web-504-native-arm64.tar).

QEMU r10 và r11 đã đăng nhập lại thành công, nhưng upload toàn gói trả
`transfer_interrupted` khi client nạp dữ liệu theo tốc độ cố định của
fixture. Đọc lại slot và NOR ở cả hai lượt đạt. QEMU r12 dùng client LAB
giới hạn dữ liệu đang gửi bằng tiến độ đọc từ staging. Mỗi lần gửi tối đa
64 KiB rồi đợi updater ghi xong qua đường HTTPS/Web thật. Các giới hạn
transport và updater không đổi. R12 đăng nhập trước/sau reset đạt 2.025
và 2.036 ms. Sau QMP reset, lần thử cũ trả `transfer_interrupted`, lần
upload mới bắt đầu byte 0 và trả HTTP 201. Đọc ngoại tuyến xác nhận
`staged`, SHA toàn gói khớp B1 đã ký, `incoming` vắng, hai raw slot, boot,
payload và vùng NOR bảo vệ giữ nguyên. Chỉ bộ đếm hai lượt boot A đổi.
T04 hoàn tất phạm vi LAB.
[Web r10](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-web-504-r10.tar),
[Web r11](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-web-504-r11.tar),
[Web r12 đạt](../../build/evidence/rl10-ota-transfer-20261209/rl10-t04-web-504-r12.tar).

### Phần tích hợp còn thiếu của T10, T11 và T14

- **T10.** HTTPS và Web local hiện dùng chung staging lock. Lệnh COW
  của supervisor dùng lock cài độc lập; caller cung cấp deployment đã
  chuẩn bị sẵn. Hai đường nhận gói chưa gửi yêu cầu install/cancel theo
  cùng job vào owner này. Checkpoint native với B1 xác nhận HTTPS trả
  `busy` lúc Web đang ghi và lúc gửi lại cùng job đã `staged`. SHA
  artifact giữ nguyên. Ca native supervisor đã chứng minh lock trong
  lúc installer hoạt động và việc dừng trước activation. Để thử qua cả
  hai entry point, cần nối ingress với một job owner có identity bền,
  idempotency và quy tắc hủy theo cut. Giữ nguyên hợp đồng COW và
  thứ tự Root verify, maintenance, write, activate.
  [Cạnh tranh staging](../../build/evidence/rl10-ota-transfer-20261209/rl10-t10-native-staging-504.tar).
- **T11.** `hold` của COW hiện đối chiếu reservation và phản hồi Manager.
  Chưa có ACK Runtime ràng với job/boot và lệnh còn pending được đưa vào
  guard chuẩn bị cài. Cần Runtime xuất trạng thái quiescent có deadline
  từ arbitration và installer xác minh ACK trước bước có thể ghi slot.
  Ca negative cần deferred và zero write/zero reboot. Supervisor fixture
  hiện xác minh hold fail dừng luồng, còn thiếu ACK từ Runtime thật.
- **T14.** Native đã kiểm sai job, quyền viewer, phiên cũ sau đăng nhập
  lại và hai trạng thái transfer. QEMU r13 đăng nhập sau reset mất 2.210 ms.
  `GET /api/v1/ota/status` trả HTTP 200 với `Cache-Control: no-store` và
  trạng thái `transfer_interrupted` trước upload lại, `staged` sau upload.
  Cả hai được đọc bằng phiên admin ở boot mới và cùng job. NOR, raw slot
  A/B, boot, payload và SHA gói được kiểm độc lập sau khi guest dừng.
  Để đọc `installed`,
  `confirmed` và `rolled_back`, cần Updater đối chiếu receipt bền của cùng
  job qua một giao diện read-only của install owner. Snapshot và journal
  từ các lượt OTA-T15 LAB có thể làm oracle cho hồi quy sau khi nối.
  [Status, QMP, serial và đọc ngoại tuyến r13](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-web-transfer-r13.tar).

### Phạm vi triển khai tiếp cho T10, T11 và T14

Người dùng đã duyệt gom ba ca vào cùng một luồng job và chạy native rồi
QEMU theo thứ tự T10 → T11 → T14.

1. Trong `apps/update-agent/ota_ingress.cpp`, `ota_transfer_main.cpp`,
   header `ota_ingress.hpp` và `packaging/service/sbk-edge-supervisor.py`,
   nối staging đã xác minh của hai nguồn vào một install owner. Owner
   ràng buộc job với artifact đã staging và journal hiện hành. Yêu cầu
   lặp trả trạng thái hiện có. Yêu cầu hủy đi qua owner và chỉ dừng tại
   điểm an toàn do installer xác nhận. Giữ giao diện COW hiện có và thứ
   tự verify, maintenance, write, activate.
2. Trong `apps/runtime/managed_main.cpp`, `apps/runtime/runtime_core.cpp`
   và IPC Runtime liên quan, lấy xác nhận maintenance từ trạng thái
   arbitration. Supervisor kiểm job, boot, deadline và transport đã
   quiescent trước bước ghi. ACK thiếu, hết hạn hoặc còn lệnh pending cho
   kết quả deferred trước ghi slot hay yêu cầu reboot.
3. Updater đọc receipt bền qua giao diện chỉ đọc của install owner và
   đối chiếu với job trước khi chuyển trạng thái qua route hiện có của
   `apps/manager/web/https_main.cpp`. Giữ quyền admin, response
   `no-store` và hai giá trị trạng thái transfer hiện có. Giữ format
   journal/receipt và ưu tiên API bổ sung để caller cũ tiếp tục hoạt động.
   Không có migration dữ liệu theo phương án này. Deadline Root 1 giây,
   thứ tự xác minh và kiểm NOR giữ nguyên.

Chạy CP1 native với `supervisor_cow_job_test.py`, `supervisor_process_test.py`,
`command_arbitration_test.cpp`, `ota_ingress_test.py` và hồi quy thêm cho
cùng job, job sai, hủy tại các pha cài, thiếu ACK và receipt sai/stale.
CP2 trên QEMU dùng cùng bộ ảnh ký và runner theo thứ tự T10 → T11 → T14.
Kiểm số lần cài thực, raw slot/NOR ở nhánh từ chối, reboot/reconnect và
đối chiếu `installed`, `confirmed`, `rolled_back` với receipt Root.

### Checkpoint T10 job cài từ staging

Luồng LAB opt-in `--config-cow-staged-job` dùng chính staging mà HTTPS
hoặc Web local đã commit. `sbk-edge-ota-transfer --track require-ready`
đối chiếu record lần truyền, job, kích thước và SHA của gói dưới lock
staging. Root sử dụng cùng staging trong policy và tiếp tục kiểm chữ ký,
tiền điều kiện cài và NOR trên đường COW hiện có. Thời hạn đọc staging
riêng với deadline xác nhận Root 1 giây.

Supervisor giữ lock cài hiện có và lưu marker theo staging trong thư mục
Root sở hữu. Marker ràng job, bundle và digest của plan. Invocation lặp
trả pha đã ghi. Mất tiến trình sau khi nhận job giữ marker để tránh tự
chạy lại effect. CLI hủy đặc quyền cùng deployment đi qua lock trạng thái.
Hủy trước cut cài chặn installer. Hủy trong lúc installer đang chạy để
installer kết thúc và chặn activation sau receipt. Từ cut activation,
CLI trả trạng thái hiện hành. Các lệnh COW cũ và định dạng journal Root
giữ nguyên. Việc nhận qua HTTPS hoặc Web trả kết quả staging như trước,
còn lệnh cài là một bước riêng do owner đặc quyền thực hiện.

Native trên Ubuntu VMware đạt 37 kiểm thử supervisor. Đường ingress
HTTPS/Web chạy với B1 đã ký. Kiểm tra gói đã staged đúng identity đạt,
các ca đang truyền, sai job, sai hash, marker pending và bytes bị thay
đều bị từ chối. Build ARM64 incremental của updater đạt.
[CP1 native và ARM64](../../build/evidence/rl10-ota-transfer-20261209/rl10-t10-staged-job-native.tar).

QEMU HTTPS r3 nhận B1 vào staging của guest và chạy đúng một lần
`reserve`, `hold`, `prepare`, `install`, `activate`. Invocation lặp trả
`activated`. Đọc offline xác nhận raw A giữ nguyên, raw B khớp ảnh B1,
boot/payload và vùng NOR bảo vệ giữ nguyên. NOR có đúng trial B gắn
với boot ID và generation của job. Guest dừng trước boot thử.
[CP2 cài HTTPS và gửi lại job](../../build/evidence/rl10-ota-transfer-20261209/rl10-t10-https-r3.tar).

QEMU Web r4 nhận đủ B1 và chuyển từ staging vào cùng owner. Khi slot
B đã ghi 6.096 sector 512 byte, lệnh hủy trả `cancel_pending_install`.
Installer hoàn tất receipt và owner bỏ qua activation. Gửi lại chỉ trả
`cancelled_after_install`. Offline xác nhận raw B khớp B1, raw A và vùng
NOR bảo vệ giữ nguyên. Các biến boot NOR giữ nguyên sau cut hủy.
Web r3 chạy wall clock dừng ở startup Manager. R4 dùng clock của bộ ảnh
COW đã ký. Deadline Root và kiểm NOR được giữ trong cả hai lượt.
[CP2 hủy Web tại điểm ghi slot](../../build/evidence/rl10-ota-transfer-20261209/rl10-t10-web-cancel-r4.tar).

### Điều kiện để phát ACK Runtime cho T11

Target `sbk-edge-runtime-service` hiện ghép `LabRuntime`, `PollingApply`
và IPC đọc. Target này chưa sở hữu một `CommandArbiter` hay transport
thực thi lệnh điều khiển. `CommandArbiter::complete` xác nhận adapter
đã kết thúc hoặc hủy dứt điểm dispatch. Trạng thái polling và mốc
process đã dừng không cung cấp xác nhận đó. Phần tích hợp đang thiếu
là composition giữa owner lệnh, arbitration và transport. T11 cần
owner có thật để tạo một lệnh đang chờ, xác nhận drain và kiểm expiry.
Native Ubuntu VMware chạy toàn bộ 7 ca `CommandArbitration`, đạt 7/7.
Kết quả này kiểm hết hạn, owner loss và quiescence ở thư viện điều
khiển. Gate QEMU T11 và readback receipt qua Web của T14 còn mở.
[Native T11](../../build/evidence/rl10-ota-transfer-20261209/rl10-t11-native-runtime-gate-preflight.tar).

Phạm vi bổ sung đề xuất cho LAB là nối owner lệnh và adapter được
khai báo trong profile LAB vào `sbk-edge-runtime-service`, gồm target
trong `CMakeLists.txt`, `apps/runtime/managed_main.cpp`, các file quyền
sở hữu execution/transport và hồi quy Runtime tương ứng. Owner chặn
nhận và claim lệnh mới trong maintenance, chờ transport báo kết thúc
lệnh đã claim, hủy lệnh chờ hết hạn, rồi cung cấp ACK qua IPC xác thực.
Supervisor đối chiếu job, boot, thời hạn và trạng thái giữ maintenance
trước ghi. Lượt thử cần đối chứng có lệnh chờ, thiếu ACK, ACK sai job,
hết hạn và drain thành công, đọc raw slot/NOR ở nhánh từ chối. Giữ
policy điều khiển sản phẩm và các route hiện có. Hợp đồng ưu tiên hiện
dùng cho LAB theo tài liệu CT02.
[Runtime target](../../CMakeLists.txt),
[Hợp đồng arbitration](../architecture/command-arbitration.md).

### ACK maintenance từ Runtime trong LAB

`sbk-edge-runtime-service` bật composition này khi startup LAB có
`ota_control` và supervisor cấp hai descriptor Unix `SOCK_SEQPACKET`
riêng cho Root và adapter. Profile `seqpacket-lab-v1` dùng lệnh no-op
có binding theo Runtime epoch và ID thiết bị LAB. Adapter nhận dispatch
qua socket và xác nhận kết thúc đúng command ID. `CommandArbiter` giữ
claim tới khi adapter hoàn thành. Hết TTL, ACK sai lệnh và mất adapter
không giải phóng claim. Khi Root yêu cầu giữ maintenance, Runtime chặn
submit mới, hủy quyền dispatch của lệnh đang giữ và chờ adapter drain.

Supervisor bật gate qua `runtime_maintenance: true` trong deployment
LAB. Trước khởi chạy installer, supervisor kiểm `SCM_CREDENTIALS`,
`pidfd`, boot ID, job, operation và deadline monotonic của ACK. Capture
có một hạn gốc 1 giây. Khi hold đã được xác nhận, Runtime duy trì hold
đến khi đóng phiên. Mất Runtime sau ACK chặn chuyển pha và cho Root
actor đang chạy thoát về điểm an toàn. ACK bị thiếu, bị từ chối hoặc
còn pending tới hạn trả `deferred`, exit 75, trước khi launch installer.
Caller COW hiện có vẫn dùng cấu hình cũ nếu chưa bật gate. Thời hạn xác
nhận Root 1 giây và các guard NOR giữ nguyên.

Native trên Ubuntu VMware đã kiểm qua tiến trình Runtime và socket
thật. Ca kiểm đóng quyền nhận lệnh khi pending, giữ claim khi nhận
completion sai, xác nhận khi completion đúng, từ chối boot/job/operation
sai và ngăn replay hết hạn. Binary ARM64 được build từ cùng source.
[Bằng chứng native và ARM64](../../build/evidence/rl10-ota-transfer-20261209/rl10-t11-maintenance-native-arm64.tar).

QEMU pending r3 đạt. Runtime phát yêu cầu drain, supervisor ghi
`deferred` và không launch installer. Đọc offline xác nhận hai raw
slot, boot, payload và phần NOR bảo vệ giữ nguyên. QEMU drained r3
nhận completion đúng command, ACK `held`, thực hiện install/activate.
Raw B khớp signed B1, raw A giữ nguyên, NOR chứa trial B gắn đúng
boot/generation. Vùng NOR bảo vệ giữ cùng SHA ở cả hai nhánh.
[Nhánh pending](../../build/evidence/rl10-ota-transfer-20261209/rl10-t11-pending-r3.tar),
[nhánh drained](../../build/evidence/rl10-ota-transfer-20261209/rl10-t11-drained-r3.tar).

### Web đọc receipt cài đặt và xác nhận T14

Updater LAB có thể đọc kết quả Root qua đường dẫn provisioning
riêng trong lệnh `--track listen`. Store Root có lock đã tạo, thư mục
owner-only và một record kết quả giới hạn kích thước. Gateway vẫn gọi
`GET /api/v1/ota/status` qua IPC hiện có. Client Web xác thực admin,
nhận `no-store` và chỉ nhận tên trạng thái. Updater so cùng job, SHA và
kích thước của transfer trước khi trả `installed`, `confirmed` hoặc
`rolled_back`. Sai binding hay record hỏng trả `recovery_required`.
Các status transfer và mã byte IPC cũ giữ tương thích. Root projection
LAB chỉ tạo kết quả sau khi đọc receipt cài đã reserve và chain
intent, receipt, plan và last-good của health. Publisher kiểm trạng thái
trước đó dưới lock. Web chỉ đọc và không cấp quyền boot effect.

Native đã chạy Web HTTPS với bộ B1 thật trên Ubuntu VMware. Reader đã
kiểm `staged`, `installed`, `confirmed`, `rolled_back` qua lần khởi động
lại của updater/Web, job sai, release sai và record hỏng. Build ARM64
incremental đạt. QEMU target r2 fork đúng snapshot T11, vào B và đọc
`installed` trước health effect. Sau receipt và source release, Web
đăng nhập mới và đọc `confirmed`. Cold reopen giữ B. Nhánh fallback
tiêu thụ ba lần B rồi tự boot A, đọc `rolled_back` từ receipt do Root
xác minh. Cả ba receipt cùng job B1. Đọc disk offline kiểm SHA raw A/B,
vùng NOR bảo vệ và giá trị receipt tại target/fallback. Đường health
confirm và fallback giữ deadline Root 1 giây.
[Native và ARM64](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-receipt-native-arm64.tar),
[QEMU target](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-target-r2.tar),
[QEMU cold reopen](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-cold-r2.tar),
[QEMU fallback](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-fallback-r2.tar),
[Đọc offline](../../build/evidence/rl10-ota-transfer-20261209/rl10-t14-final-readback.tar).

### Runtime treo và các phụ thuộc ngoài trong T07–T08

Native Ubuntu VMware chạy ca treo Manager và Runtime thật, xác nhận proof cũ
bị thu hồi và health trở lại sau phục hồi. Hồi quy runner đạt 57/57 và fixture
T07 đạt 2/2. QEMU T07 fork snapshot B1 đã xác nhận/cold reopen. Runtime bị
`SIGSTOP` ở cả ba lượt B khi đã có health hợp lệ. Sau mỗi lần, PID vẫn còn,
health chuyển `unavailable`, không mở Root health và không phát grant. U-Boot
tiêu thụ lượt B theo 2 → 1 → 0 rồi tự chọn A. A phát đúng một effect hợp lệ
trong deadline Root 1.000 ms và có receipt cùng last-good đọc lại từ đĩa.
Hai raw slot, vùng NOR bảo vệ và snapshot gốc giữ nguyên SHA-256.
[Fixture](rl10-t07-t08-lab-plan.md) ·
[Bằng chứng T07](../../build/evidence/rl10-ota-transfer-20261209/rl10-t07-runtime-stall.tar).

Native T08 dừng đúng peer TCP Modbus PCS của fixture. IEC104 trả quality
`0x80` cho production, giữ PCC 2,5 kW với quality `0x00`. Supervisor vẫn
báo `trial_candidate=true`. Bộ ảnh B1 ở checkpoint native này chỉ có nguồn
PCC trong polling factory và thiếu fixture tunnel IPsec. Dữ liệu checkpoint
đó dùng làm đối chứng khi chuẩn bị bộ ảnh IPsec và Modbus bên dưới.
[Native Modbus và preflight VPN](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-native-cloud-r1.tar).

Cloud r1 nhận `installed` và dừng trước health vì receiver T15 đã cố ý
bỏ ACK đầu sau khi commit. Cloud r2 dùng lại snapshot B1 trước boot thử,
thêm đúng một lần gửi lại event đối chứng và đạt native 4/4 fixture cùng
7/7 reporting. Guest nhận ACK hợp lệ rồi đầu nhận Cloud dừng. Lần gửi kế
tiếp thất bại trong khi TLS tới endpoint đối chứng vẫn hoạt động. B xác
nhận health trên cùng boot. Đọc offline xác nhận deadline Root 1.000 ms,
một effect, receipt và last-good đúng với toàn sector NOR sau ghi, vùng
NOR bảo vệ và hai slot đều khớp SHA. [Bằng chứng Cloud r2](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-cloud-r2.tar).

#### IPsec và Modbus trên cùng bộ ảnh ký B1

Native chạy ESP hai chiều trước khi gỡ SA phía peer và kiểm đường đối chứng
vẫn truy cập được. Native Modbus kiểm peer PCS tắt, production quality
`0x80`, PCC 2,5 kW GOOD và `trial_candidate=true`. Fixture đạt 5/5, runner đạt
57/57. Bộ ảnh A0/B0/B1/A2 chứa profile PCS, `iproute2` ARM64 và các module
kernel IPsec đã pin. Đọc raw kiểm 17 file trong mỗi ảnh và SHA của profile.
[Bằng chứng native và ký ảnh](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-ipsec-pcs-native-sign.tar).

QEMU cài và activate B1 một lần rồi tạo hai fork độc lập từ cùng parent. Ca
IPsec gỡ SA phía peer sau khi đếm được gói ESP ở cả hai chiều. Đường ESP mất
kết nối, WAN và đường đối chứng còn hoạt động, IEC104 trên LAN trả PCC GOOD.
Đây là ca data plane XFRM với SA tĩnh, theo [fixture LAB](rl10-t07-t08-lab-plan.md#bộ-ảnh-ký-cho-vpn-và-modbus).
Ca Modbus chạy lại composition với peer PCS đã tắt. IEC104 đọc lại production
`0x80` và PCC 2,5 kW GOOD ở thời điểm inspect. Hai nhánh đều xác nhận B và
nhả source. Đọc ngoại tuyến đối chiếu deadline Root 1.000 ms, một effect,
receipt và last-good với đúng sector NOR. Raw A/B, vùng NOR bảo vệ và
SHA parent khớp. Hai báo cáo dùng cùng SHA của fixture cuối.
[CP2 IPsec](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-vpn-r4-cp2.tar),
[CP2 Modbus](../../build/evidence/rl10-ota-transfer-20261209/rl10-t08-pcs-cp2.tar).

## Lệnh discard, reserve dung lượng, sync định kỳ và ngân sách tải (12/12/2026)

`sbk-edge-ota-transfer --track discard <root> <job>` xoá artifact đã `ready`
của đúng job rồi ghi outcome `missing`. Gói còn giữ slot `ready` làm
upload tiếp theo trả `busy`. Lệnh dùng khóa staging và bị từ chối khi
tiến trình khác đang giữ artifact. Nếu dừng sau khi đổi tên vùng `ready`
và trước khi cập nhật outcome, `status` kiểm metadata và sự có mặt của gói
dưới cùng khóa để trả `missing`. Khi có receipt Root khớp chính xác job,
hash và kích thước, truy vấn vẫn trả phase đã ghi bền vững. Bước kiểm sẵn
sàng cài tiếp tục xác minh toàn bộ nội dung. Staging giữ lại 5% dung lượng
filesystem (1 đến 32 MiB) sau artifact, ghi `fsync` mỗi 8 MiB khi nhận stream, và
`fetch` có tổng thời gian theo kích thước (tối thiểu 5 phút, tốc độ tối thiểu
128 KiB/s, tối đa 1 giờ). Lần truyền sau khi bị ngắt bắt đầu lại từ byte 0.
