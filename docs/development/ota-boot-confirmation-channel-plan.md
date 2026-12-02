# C2B — health updater nối xác nhận boot thực

Ngày02/12/2026. Tự duyệt theo ủy quyền tự động P0; kế hoạch này được ghi trước
khi sửa source. C2A đã chạy bốn service nhưng main updater còn file backend và
cold/fallback boot chưa được xác nhận mới. Không đổi tiêu chí hoàn thành C2B/C3.

## Mục tiêu và các nhóm triển khai

1. C2B1: một UpdateBackend Linux qua inherited AF_UNIX SOCK_SEQPACKET tới owner
   Root. Gắn vào executable updater hiện có bằng mode development riêng, dùng
   đúng ConfirmationOwner/TrialJournal/ServiceHealthAdapter, không file effect.
   Root peer được kernel xác thực/pin bằng credentials, pidfd và namespace;
   từng message có session/sequence/boot/window/binding. Codec closed/versioned,
   frame4KiB, không descriptor injection, không reconnect/retry vô hạn. Timeout,
   cancel hoặc peer sai đóng channel; ACK confirm không trở thành receipt.
2. C2B2: Root broker của image LAB kiểm actual kernel/rootfs/installed receipt,
   config-data pair và protected Supervisor publication; chỉ khi fresh health
   cùng binding mới gọi RAUC với original operation/window và owner lease còn
   sống ngay trước ghi. Root journal phải gắn full job/binding/boot/operation;
   inspect trả kết quả từ durable receipt + native readback, không từ caller JSON.
   Hỗ trợ xác nhận cả slot A/B; mỗi healthy boot là job mới, không dùng historical
   confirmation như grant hiện hành hoặc để fallback A hết counter.
3. C2B3: composition dùng main backend mới thay mô hình để quyết định actual
   confirmation. Test service unhealthy không confirm, mất caller/lease/deadline,
   reply loss/reconcile và nhiều cold boots hơn counter, independent raw audit.
   QEMU256MiB/hai NIC; ghi rõ instruction/wall clock và phần chưa đạt timing.

Nhóm1 có native protocol/process evidence, chưa thể công bố actual RAUC health
grant. Nhóm2/3 vẫn bắt buộc; không nhận fake broker hoặc file backend là boot A/B.
Nhóm1 đã đạt [checkpoint](ota-boot-confirmation-channel-checkpoint.md) native,
affected ASan/UBSan và ARM compile. Nhóm2/3 chưa triển khai ở checkpoint này.
Protected main InstalledCatalog/install admission, reciprocal updates/data reader
rollback, first image-write gate và các fault/powercut còn thuộc C2/C3 như trước.

## Phạm vi và tương thích

Files/components dự kiến: development channel codec trong libs/update; adapter
Linux trong platform/linux; mode main mới trong apps/update-agent; Root LAB
RAUC/boot-effect record và image coordinator/package/runner khi nối nhóm2/3;
unit/process/QEMU fixtures, CMake, technical/checkpoint docs và SESSION.
Public include theo include/sbk_edge; domain/core không gọi Linux API.

Không dependency mới. Mode file backend/catalog hiện có giữ nguyên. Kênh mới
không là API mạng hoặc install endpoint, không nhận arbitrary command/path,
không phát hành production authority. Wire mới v1 không thay file-backend format
hoặc intent v2/v3; khi Root record cần thêm scope phải có version mới và reader
tương thích riêng. Journal mỗi boot phải có retention giới hạn tại Root owner.
Root broker và installer không được giữ hai owner leases cạnh tranh: dùng một
effect owner hoặc handoff được xác minh. Prewarm RAUC trước health grant; không
đổi original updater500ms thành helper5s để bù startup/hash I/O. Native image
proof chậm cần pin/revalidate đúng provenance, không renew bằng timestamp mới.
Không thay persistent config/IEC104 schema, không tunnel/board/host block writes.

## Kiểm thử và điều kiện checkpoint

Gom code/test/docs theo nhóm rồi incremental native build. C2B1 kiểm codec strict,
đúng/sai credentials, frame/FD injection, sequence/replay, timeout/cancel/exit,
confirmed ACK không có receipt, main health probation và journal thực trong host
process fixture. Những process fixture là synthetic remote source, không native
boot admission. Chạy subset sanitizer khi boundary mới đã ổn; không full matrix
sau mỗi sửa. Nhóm2/3 mới cross-build/package/QEMU + independent receipt/NOR/data
audit; reuse cache, giữ latest passing/r6 diagnostic và dọn intermediate theo
retention. Cập nhật technical docs/SESSION đúng kết quả đã chạy; không tự push.
