# Startup theo mạng và factory reset polling

Ngày 30/11/2026. Người dùng yêu cầu tiếp tục tự động triển khai, sửa code và test phạm vi này. RAM 256 MiB, hai Ethernet WAN/LAN. Tunnel tiếp tục hoãn.

## Mục tiêu và phạm vi

1. Supervisor development có dependency startup khai báo theo ID service và gate chỉ đọc kiểm đúng interface/IPv4 LAN. Không spawn Connector, không tiêu restart budget khi LAN chưa sẵn sàng. Không buộc Runtime đang chạy dừng chỉ vì Manager restart hoặc WAN mất. Validate dependency thiếu/cycle trước spawn. Mất gate LAN đóng service phụ thuộc; chỉ mở lại khi gate đúng.
2. Thêm maintenance fence bền vững cho các service được reset bảo vệ. Supervisor lưu intent pause trước khi dừng child, chờ child đã thoát rồi công bố proof có token/boot/supervisor instance. Bootstrap lại giữ pause. Chỉ giải phóng sau Manager báo completed/aborted cho đúng token, không tự resume khi reset pending.
3. Polling owner tham gia ResetCatalog hiện có bằng participant async quiesce/purge/verify. Fencing chặn save/Get/receipt mới, drain disk worker trước purge. Dùng reset journal của FileConfigStore để đổi epoch, xóa generation/confirmed cũ và bind factory document. Không unlink root rồi tạo lại, không commit đè factory như một save thông thường. Secondary reset idempotent theo operation/parent epoch, phục hồi khi process chết giữa hai store.
4. Manager development composition gọi cùng `ConfigOwner::factory_reset`, cấp catalog có config_store/runtime_safety/polling_store. Runtime safety chỉ chấp nhận proof maintenance của supervisor cha hiện tại, đúng boot/token và các service yêu cầu đã pause. Recovery giữ fence tới transaction completed. Factory identity, keys, hardware/catalog/binding và archive giữ nguyên trong scope config này. Archive purge/reset toàn sản phẩm và GPIO giữ 10 giây vẫn là scope sau.
5. Native kiểm dependency/gate/maintenance, CAS/reset fence, confirmed purge, stale receipt, retry/reopen và fault injection. QEMU hai boot kiểm LAN gate không restart Connector, WAN down/up, reset cả site/network và polling, reboot vẫn epoch/default mới và không phục hồi confirmed cũ. Thêm Manager kill giữa reset và restart/recovery nếu khả thi trong cùng harness.

## File/component dự kiến

`packaging/service/sbk-edge-supervisor.py` và config mẫu; `apps/manager/polling_owner.cpp`, public header, adapter reset development mới và `config_ipc_lab.cpp`; test manager/process, QEMU scenario/master và runner nếu cần marker/evidence. CMake bổ sung test/link đúng tầng. Đồng bộ technical Manager/reset/startup và SESSION.

## Tương thích

Giữ hardware/polling schema v1, protobuf/golden và FileConfigStore format hiện có. Reset sử dụng reader-floor/reset v3 đã có, chỉ bật trong composition development có catalog/defaults/maintenance tường minh. Deployment thêm optional startup dependencies/network gate; cấu hình cũ vẫn chạy như trước. Maintenance input là trusted local composition, không công bố phân quyền/Web API production. Không thêm dependency thư viện hoặc flash board thật.

## Checkpoint

CP0 incremental build và test trực tiếp. CP1 owner reset/fault và supervisor lifecycle. CP2 full Debug một lần khi source ổn định, ARM64 Release/package/QEMU hai boot. ASan cho parser/lifetime, TSan cho reset fence/queue. Chỉ chạy lại phần bị ảnh hưởng khi sửa tiếp. Ghi riêng baseline và regression cuối nếu có.

Trong tích hợp phát hiện root polling đủ bốn generation không còn chỗ stage factory target. Bổ sung GC qua FileConfigStore trước prepare reset và một lần retry save sau capacity; chỉ dọn generation không được active/confirmed/pin giữ, giữ CAS và operation ID. Regression dùng đúng low-memory limits và nhiều revision, không tăng trần storage để né lỗi.

## Checkpoint CP1 và review tích hợp

Đã triển khai startup dependency/LAN gate, marker maintenance durable, polling participant async và Manager development environment. Native owner đầu **6/6**, supervisor lifecycle **1/1**. Process sau sửa capacity đạt **1/1**, cả hai store epoch mới, polling revision 1, Connector restart count 0. Evidence `build/evidence/startup-polling-reset-native/` giữ cả các lượt lỗi participant capacity và lượt đạt.

Review thêm kiểm cửa sổ Manager chết sau reset completed nhưng trước release. Polling bootstrap phải giữ fence khi marker tồn tại dù secondary journal đã completed; primary recovery/publication mới mở view. Process kill Manager ở cửa sổ này đã đạt trong `recovery-tests.log` **7/7**. Bổ sung loại live apply slot cũ khi reset fence/version đổi, tránh CLI báo applied của epoch trước. Deadline secondary dùng chung ba giây cho mọi phase trong một job.

Full Debug baseline `full-debug.log` có **916 ca đạt, một VPN credential process skip trên 917 ca**. Đây là baseline trước review bootstrap/slot cuối; kết quả regression cuối ở dưới. QEMU lượt đầu `build/evidence/qemu-arm64-startup-polling-reset-256mib-r1/` kiểm flow startup/reset. Không gắn baseline/lượt đầu với source cuối khi inputs đã thay đổi.

Review source C++ cuối đạt `final-related.log` **10/10**, `asan-final.log` **9/9**, `tsan-final.log` **9/9** với halt-on-error. Review Python tiếp theo bổ sung identity PID/start-time và adoption trước launch Manager để không tin child table rỗng của supervisor mới khi owner cũ còn shutdown. `supervisor-adoption-r2.log` và `adoption-process.log` đạt. Fixture adoption lượt đầu đã sửa để giữ marker/token của từng scenario độc lập; đây là lỗi fixture, không là component pass. C++ không đổi, tái dùng subset không liên quan; hai case lifecycle ảnh hưởng chạy lại riêng đạt **2/2** mỗi variant ở `asan-adoption.log` và `tsan-adoption.log`, vẫn halt-on-error.

## QEMU CP2 trên gói cuối

`build/evidence/qemu-arm64-startup-polling-reset-256mib-adoption/` đạt **2/2 boot**, ARM64 Release, 256 MiB, đúng hai Ethernet WAN/LAN, không swap/OOM. Master ngoài guest qua TAP đạt **15 pha** (9+6), đọc **2,5 kW**; WAN deny và WAN down/up đạt. Connector restart count **0** mỗi boot, không spawn trước khi LAN có địa chỉ.

Boot đầu đổi config 1→2, desired 3 lỗi/confirmed 2, rồi 4; reset qua maintenance chuyển **site/network và polling** sang cùng epoch mới, polling revision **1**. Kill Manager sau completed trước release vẫn giữ Runtime/Connector pause và phục hồi đúng epoch. Boot sau mở revision 1 cùng epoch từ data image, boot ID khác và không gửi reset mới. Factory keys được so byte trước/sau reset trong harness.

Tại 15 điểm đo, MemAvailable thấp nhất **101.024 KiB**. Max sampled PSS Manager **7.703 KiB**, Runtime **7.197 KiB**, Connector **5.789 KiB**, supervisor development **13.025 KiB**. Đây là composition lab và điểm lấy mẫu, không phải reservation hoặc tải tối đa của board.

Gói gateway development SHA-256 `ad3677183593d75ff6f2526379ffec428f97d2234557d360259c26b57e64fd41`; Connector `af21c897b51831c444821fe67e5c459a948cf349f9e5910ea316d8c0f2936a76`. Đã kiểm checksum hai gói và input source hiện hữu trong manifest QEMU. Full source snapshot/checks ở native evidence. Chưa commit/push/CI mới. Không flash board thật; tunnel vẫn hoãn.

Checkpoint chốt cho startup/config reset development. Archive, credential/account purge, GPIO giữ 10 giây, mất nguồn eMMC, recovery A/B và production init/permission còn ngoài phạm vi nghiệm thu này.
