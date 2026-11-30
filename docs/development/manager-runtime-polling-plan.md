# Manager cấp cấu hình polling và startup QEMU

Ngày 30/11/2026. Người dùng đã duyệt tự động lập kế hoạch, sửa code và kiểm thử cho phạm vi dưới đây. Target ARM64 QEMU 256 MiB, hai Ethernet WAN/LAN. Tunnel tiếp tục ở giai đoạn sau.

## Các checkpoint và điều kiện hoàn thành

1. **MRP1 cấu hình bền vững.** Thêm schema/validator polling logical v1 và profile catalog theo ID/revision. Manager là owner duy nhất của file polling qua FileConfigStore hiện có. Config có CAS revision, hardware digest, generation, confirmed version và recovery. Config lưu port ID, profile ID/version, endpoint, role, unit, point. Binding PTY nằm ở input lab được cấp lại mỗi boot. Mở lại store cũ site/network giữ contract hiện có.
2. **MRP2 IPC và apply.** Mở rộng Manager IPC bằng capability riêng và role Runtime. Runtime đọc desired/confirmed theo version, nhận apply attempt có deadline và gửi accepted/applied/failed gắn manager instance, config version, Runtime instance và attempt. Handler socket không thực hiện disk I/O. Runtime validate trước maintenance, clear snapshot, dừng owner cũ rồi mở mới. Apply lỗi phục hồi last-good qua confirmed config. Receipt cũ/sai phiên/revision phải bị từ chối. Giữ protobuf additive và golden của RPC cũ.
3. **MRP3 startup và packaging.** Thêm foreground bootstrap Runtime dùng file deployment config và Manager IPC, tự nhận config khi boot. Package/staging xác định binary, config mẫu và dependency. Supervisor QEMU khởi động Manager/Runtime/Connector và restart process có backoff. Backend PTY/TCP development được khai báo tường minh. Giữ production build guard khi driver/BSP thật chưa được nghiệm thu.
4. **MRP4 tích hợp và reboot.** Native kiểm config sai, CAS conflict, owner trùng, apply thành công/thất bại và rollback, Manager/Runtime crash/reconnect. QEMU dùng persistent config store qua hai boot, PTY được resolve lại, cùng schema/profile/flow và memory gate. Master LAN kiểm telemetry từ poll, WAN deny và WAN loss/recovery. Ghi riêng kết quả host, sanitizer, QEMU và phần board/HIL còn mở.

## Component dự kiến thay đổi

`libs/config/` cho logical polling và catalog, `apps/manager/` cho polling owner dựa FileConfigStore, `libs/ipc/manager_config/` và protobuf cho capability polling, `apps/runtime/` cho materialize/apply/bootstrap, CMake, test host/QEMU và packaging service. Technical docs và SESSION được cập nhật cùng từng checkpoint.

## Tương thích và ngân sách

Giữ FileConfigStore format, config site/network và schema archive. Polling là nhóm cấu hình riêng trong cùng Manager service, có root/lock và version riêng. Giữ một owner cho từng nhóm và một bản config authoritative. Logical JSON polling giới hạn 16 KiB, tối đa 32 device và 16 TCP endpoint theo checkpoint hiện có. Reply polling nằm trong cap 32 KiB của profile 256 MiB. Profile catalog và binding deployment không nằm trong site config.

Apply có deadline monotonic và receipt chỉ chứng minh trạng thái đã kiểm của applier. Confirmed config lưu last-good, còn applied live phải gắn process Runtime đang hoạt động. Manager/Runtime restart cần đối chiếu lại instance/version. Thiếu Manager hoặc lỗi config không tạo topology mặc định. Đổi topology cần đóng owner cũ trước khi mở owner mới và phải có recovery.

## Kiểm thử

CP0 incremental build và regression trực tiếp. CP1 validator/store/codec/apply component. CP2 full Debug một lần khi source ổn định, Release ARM64 và QEMU. ASan/UBSan cho parser/ownership, TSan cho worker/mailbox/stop. Dùng lại evidence khi input liên quan không đổi. Không ghi pass cho checkpoint chưa chạy.

## Triển khai và evidence ngày 30/11/2026

MRP1–MRP3 đã triển khai. [Technical contract](manager-runtime-polling.md) mô tả file `devices.json`, giới hạn schema/canonicalization, worker queue, receipt/confirmed, process epoch, foreground và package development. Backend FileConfigStore giữ format cũ; polling có version riêng trong cùng Manager service. Chưa công bố Manager lab/authority hoặc supervisor Python là composition production.

Evidence native ở `build/evidence/manager-runtime-polling-native/`. Full Debug baseline `full-debug.log` đăng ký 912 ca, 911 đạt và một VPN credential process skip do chưa bật lab. CP1 `owner-tests.log` đạt 3/3, `codec-tests.log` đạt 54/54. Hai flow subprocess kiểm invalid input, CAS conflict, apply revision 2, Manager restart, desired revision 3 không tương thích Runtime/rollback confirmed 2, rồi apply revision 4. Supervisor tự restart cả Manager và Runtime khi SIGKILL.

Review trong cùng scope sửa JSON parse exception để invalid input giữ authoritative view. Review sau baseline tái hiện Runtime retry DeliveryKey hết hạn vô hạn tại `expiry-before.log`. Sửa clear telemetry/owner, yêu cầu process restart và kiểm deadline cả sau RPC để ACK đến muộn không mở transport. `expiry-after.log` đạt 4/4, gồm hai nhánh trước call và ACK muộn. Dùng baseline full Debug cộng regression trực tiếp sau sửa; không ghi full-suite source cuối nếu chưa chạy lại.

Fixture native foreground dùng ephemeral IEC104 port trên loopback để các build variant không tranh cổng 2404 khi kiểm đồng thời. Cổng 2404 chỉ giữ cho QEMU LAN có master bên ngoài. Một lượt ASan foreground thất bại vì tranh cổng với TSan; đây là lỗi cách ly test, không phải sanitizer finding. Sau sửa chỉ chạy lại process case bị ảnh hưởng. Source applier không đổi bởi sửa fixture này.

MRP4 lượt QEMU trước sửa deadline ở `build/evidence/qemu-arm64-managed-polling-256mib-final/` đạt 2/2 boot và 13 pha từ master ngoài guest. Cùng data disk giữ revision 4, boot ID đổi, PTY binding cấp lại. Các lượt ban đầu đã sửa test đợi failed receipt trước assert, tăng watchdog host cho nhiều restart TCG. Một lượt runner bị lỗi EOF do chỉnh script đang chạy; đã dừng việc chỉnh runner trong khi test và chạy lại từ bản ổn định. Không coi các lượt lỗi đó là pass. Kết quả binary có sửa deadline ghi ở mục chốt dưới đây.

### Kết quả chốt MRP1–MRP4

- Native cuối sau sửa deadline `expiry-after.log` **4/4**, `final-related.log` **3/3**. Full Debug baseline 912 ca ở trên được tái sử dụng cho phần không đổi.
- ASan/UBSan halt-on-error `asan-final.log` có bảy ca đạt, foreground lỗi tranh cổng; `asan-port-isolation.log` sau sửa fixture **1/1**. TSan halt-on-error `tsan-final.log` **8/8**, fixture isolation chạy lại đồng thời ASan/TSan **1/1** tại `tsan-port-isolation.log`. Không có sanitizer finding trong các lượt đạt.
- ARM64 Release build/install đạt. Package `gateway-development-arm64.tar.gz` SHA-256 `0d31fd2b03d599a3816b5c33063d47b2b633c3b41e8b7d6f72933f5c53b23b4f`, Connector `416c6617b6e0901eb50acb3cd8307736f523784470e64867914a5a83ea9f012c`.
- QEMU sau sửa deadline ở `build/evidence/qemu-arm64-managed-polling-256mib-expiry/` đạt **2/2 boot**, đúng 256 MiB/hai NIC WAN/LAN, không swap/OOM. Boot đầu revision 1→2, desired 3 failed/confirmed 2, rồi 4; boot sau mở 4 từ cùng data image. Master ngoài guest kiểm **8 + 5 pha**, đọc **2,5 kW**, WAN deny/down/up. Manager/Runtime SIGKILL được supervisor tự restart; Connector giữ process sau khi LAN ready. Ba restart Connector đầu boot là retry lúc net-agent chưa apply địa chỉ LAN.
- Tại 13 điểm đo, MemAvailable thấp nhất **100.596 KiB**. Max sampled PSS Manager **7.744 KiB**, Runtime **7.197 KiB**, Connector **5.798 KiB**, supervisor Python development **12.220 KiB**. Đây là số đo composition lab, không phải reservation production hoặc tải tối đa.

Sửa ephemeral port sau cùng chỉ tác động nhánh loopback native của shared fixture; QEMU tiếp tục cổng LAN 2404, không đổi kịch bản/binary đã nghiệm thu. Evidence QEMU pin input fixture tại lúc staging. Chưa commit/push/CI mới. Chốt MRP trong phạm vi development composition, chưa chốt production gateway.

### Mốc tiếp theo trong roadmap

Ưu tiên hoàn thiện composition trước khi đưa thêm protocol/control. Cần startup dependency cho mạng/zone để Connector không tiêu restart budget trước khi LAN có địa chỉ; reset participant đưa polling store vào factory reset transaction; provisioning và quyền riêng từng service; health của apply gắn trạng thái Runtime và quality. Sau đó mới nghiệm thu config migration/rollback qua OTA và capacity lớn hơn. Board thật/HIL chờ target được chọn. Tunnel tiếp tục hoãn theo yêu cầu.
