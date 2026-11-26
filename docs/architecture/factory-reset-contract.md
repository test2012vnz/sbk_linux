# Factory reset — PL06.4

Ngày 25/11/2026. Người dùng đã duyệt source **C1–C3 mục 2–6** của [plan](../development/pl06.4-factory-reset-plan.md); **hoàn thành CP2 native** theo [technical](../development/factory-reset.md)/[report](../releases/pl06.4-factory-reset-native.md). Store3/reset protocol1 và owner coordinator đã có; real service purge/signed admission/boot A/B/GPIO/production vẫn là gate sau. Đọc cùng [file config](file-config-contract.md) và [service evolution/OTA](service-evolution-ota.md).

## 1 Một điểm vào và phạm vi

Manager có một business API `factory_reset(context)`. Không thêm các kiểu reset mạng/site khác nhau. Cùng API được adapter nút cứng gọi sau này; baseline host không thêm Web/IPC endpoint, GPIO, reboot, flash hoặc thao tác block device.

Reset trả gateway về **uncommissioned**: association site null, desired config từ bộ factory đã validate theo hardware hiện hành, credential/session/dữ liệu site cũ bị vô hiệu hóa và xóa logic qua đúng owner. Completed mô tả reset persistent của inventory đã công bố. Control-ready, network applied, Cloud unlink, secure erase và boot A/B cần bằng chứng riêng.

Source dự kiến dùng root thử và file backend thật, participant test khai báo. Production cần đủ owner thật cho các dữ liệu trong mục 2 và runtime safety/OTA admission. Catalog thiếu owner thì chặn trước reset; owner đã admit nhưng lỗi giữa chừng thì giữ reset gate và recovery.

## 2 Classification giữ/xóa và ownership

| Dữ liệu | Hành động | Owner/gate |
| --- | --- | --- |
| Firmware, bootloader, slot/trial metadata, anti-rollback | Giữ; không flash hoặc đổi boot target | update-agent/boot owner |
| Board serial/device identity, hardware/update-platform profile, factory calibration | Giữ nguyên; không thay bằng profile board mẫu | Factory/provisioning owner |
| Factory trust anchors, device identity key/certificate, onboarding credential riêng gateway | Giữ khi catalog xác nhận là identity nhà máy | Identity/provisioning owner; chặn nếu chưa phân loại |
| Site/devices/network/VPN/schedules và policy time/storage/access của công trình | Thay bằng factory bundle; bỏ site association | Manager; schema nào chưa có không tự tạo |
| Private key/token/certificate/IPsec PSK hoặc enrollment thuộc công trình | Revoke local reference và purge bằng secret owner | Secret/identity owner; không suy từ đuôi tên file/certificate |
| Tài khoản và session công trình, API keys/refresh tokens | Xóa/vô hiệu hóa; quyền recovery dùng trust riêng | Account/session owner |
| History, event/audit vận hành, MQTT outbox, IEC104 replay, log persistent site | Purge logical toàn phạm vi site đã khai báo | Manager/Connector/log owners tương ứng |
| Runtime pending command, control lease, connection/auth/session cache cũ | Fence và bỏ, không replay hoặc gửi lệnh reset thiết bị | Runtime/Connector/net-agent owners |
| Confirmed, OTA pins, bindings, generation/staging/temp/journal và backup nội bộ có site cũ | Loại mọi đường khôi phục epoch cũ; chỉ giữ dữ liệu factory mới | Config store +update owner; không tự bỏ OTA pin đang có nghĩa |
| Reset receipt/epoch tối thiểu | Giữ record cuối, không payload/secret/free text | Manager Config owner |
| Backup đã export ra ngoài gateway hoặc Cloud | Ngoài phạm vi xóa local | Không báo đã unlink/xóa server khi reset offline |

Credential có cùng loại file vẫn có thể khác vòng đời. Inventory trusted phải gán mỗi store/namespace cho một owner và class `factory_preserve` hoặc `site_reset`; class chưa biết, trùng owner, thiếu owner hoặc namespace giao nhau đều chặn admission. Caller không truyền đường dẫn purge tùy ý. Không đặt toàn bộ secret vào một directory rồi xóa để tiện.

Lab PL06.4 chỉ có Config store thật, safety guard và purge participants mô phỏng, sentinel factory/site thử. Chỉ công bố kết quả trong catalog lab. Future production catalog phải chứa đủ account/secret/network/history/outbox/update owners đã triển khai; không thay owner thiếu bằng adapter tự báo success.

## 3 Context, defaults và admission

Context chứa opaque AuthContext, operation ID/trace ID, full expected ConfigVersion và deadline của attempt. Actor/source do OwnerAuthority trả; dùng grammar ID/ChangeContext của B. Không nhận `is_factory`, GPIO number, `healthy=true`, đường dẫn file hoặc defaults JSON từ caller để cấp quyền/reset.

Composition cung cấp trusted ResetEnvironment gồm factory bundle, classification/participant catalog, binding inventory và maintenance/readers admission. Factory bundle đủ site/network theo schema A, site_id null, đúng hardware digest và đầy đủ logical Ethernet IDs. Vai trò WAN/LAN/IP factory nằm trong bundle có version; hàm reset không hard-code số cổng hoặc địa chỉ IP. Bộ defaults hợp lệ phải được chuẩn bị trước mọi xóa.

Authority cho factory reset khác save/provision. Maintenance lease loại trừ OTA install/trial/migration/config apply và writer xung đột; policy xác nhận active/rollback/recovery readers đều hỗ trợ reset protocol 1/store 3. Metadata-v2-compatible của B không cấp quyền này. Lab chỉ cung cấp lease test tường minh; chưa có signed release admission backend.

Source baseline chỉ nhận reset mới khi store 2/3 ready, full CAS và inventory bindings khớp disk. Store 1 cần explicit upgrade B trước; unknown/corrupt control, broken binding hoặc payload khiến store recovery-required không bị coi là first boot để xóa. Valid pending reset có đường resume riêng ở bootstrap. Khôi phục blind từ metadata hỏng thuộc recovery/reprovision scope sau; không thêm một chế độ reset thứ hai để né kiểm tra.

Before intent: worker kiểm lại authority/lease, schema/hardware/defaults, headroom để stage factory generation và journal, catalog/retention/bindings, không còn normal commit/apply. Phải nhận fresh quiesce/safety acknowledgements từ mọi required participant. Nếu thiếu thì chưa xóa hoặc đổi epoch; timeout nhả maintenance khi xác định chưa có durable intent và khôi phục admission theo safety owner.

## 4 Một writer, queue và lifetime

Factory reset chạy trên worker ConfigOwner hiện có, giữ cùng FileConfigStore/owner.lock. Một reservation reset dùng credit mutation/completion của B; không tạo thread hoặc writer thứ hai. Sau khi nhận reservation hợp lệ, đóng admission cho mutation mới, đợi in-flight commit có kết quả, complete queued mutation chưa chạy bằng maintenance/cancelled. Recheck CAS sau commit trước đó; conflict không được reset nhầm bản mới.

Thao tác participant là mailbox/step local nonblocking, có deadline, identity và budget. Durable I/O chỉ worker thực hiện; không I/O/callback bên ngoài dưới queue/view lock. Poll/progress dùng timer hữu hạn, không busy-spin. Trong reset, query/reset status được phục vụ; save/provision/upgrade/start-apply/confirm/GC bình thường bị chặn. Session/authority mới không thể vượt reset gate.

View publish maintenance/reset identity trước quiesce; từ durable intent tới completion chỉ export reset status, không cấp view chứa payload epoch cũ. View/envelope lease cũ vẫn có lifetime an toàn và chiếm pool; không thu hồi pointer đang được dùng. Participant phải fence epoch/session và xác nhận đã ngừng dùng bản cũ. Read-only caller có thể còn bản sao lịch sử trong memory; reset không cam kết xóa mọi byte RAM hoặc copy do caller giữ.

Stop trước durable intent có thể cancel. Stop sau intent hoàn thành bước I/O đang chạy, giữ record và dừng ở boundary an toàn; restart tiếp tục cùng operation/epoch. Không detach/kill fsync để giả hard timeout. Deadline attempt không hủy ý định reset đã bền hoặc cho mở epoch cũ.

## 5 Persistent protocol và compatibility

### 5.1 Control floor 3

Store format3 cho root đã bắt đầu epoch fence: giữ field store2 và format_context, thêm reset_protocol=1/last_reset_id; đổi config_epoch sang new_epoch, giữ store_id. Binding format1 và generation manifest2 giữ representation; factory generation có ChangeContext reset, new_epoch/revision1. Normal commit sau reset giữ floor3/reset linkage và tăng revision trong epoch mới.

Reader mới hỗ trợ store 1/2 như B và store 3/reset record. B cũ chỉ đọc store 1/2 và hiện chặn khi thấy reset-state.json; không được dùng B cũ như rollback reader sau reset. Format 3 cung cấp thêm floor tường minh, không chỉ dựa vào một filename. Không auto-upgrade root chỉ vì boot firmware mới; chuyển 2→3 là phần explicit factory reset đã admit. Không downgrade hoặc biến epoch mới thành root rỗng để initialize lại.

Version từng record độc lập: store3 không cho phép parser tự nhận manifest3 hoặc binding3. Baseline vẫn chỉ manifest1/2, binding1 và journal1/2 theo matrix đã hỗ trợ; generation factory dùng manifest2. Pending reset đối chiếu exact old/new control và target refs, không nâng trần version mọi record cùng lúc.

### 5.2 Reset-state envelope

`reset-state.json`, format `sbk.config.reset`, version 1, max 16 KiB, exact keys, strict bounded UTF-8/duplicate/version parser. Envelope gồm `completed` nullable và `pending` nullable; ít nhất một có giá trị. Mỗi record có checksum theo normalized canonical metadata; checksum là integrity check, không cấp quyền.

Pending chứa operation/request fingerprint, ChangeContext, store ID/old epoch/new epoch, expected ConfigVersion, staged factory reference/digests, hardware/defaults/catalog/binding-plan digests, fixed participant/binding inventory, phase và durable per-participant progress. IDs opaque, revision dạng decimal string như B; không lưu absolute path, opaque AuthContext, lease pointer, monotonic timestamp/deadline qua reboot, secret hoặc raw document payload.

Completed giữ summary tối thiểu: cùng request identity/digests, old/new epoch, factory target, inventory digest và completion proof. Giữ summary completed trước đó khi thêm pending mới; store 3 có last_reset_id cũ vẫn đối chiếu được nếu chết trước fence kế tiếp. Khi reset mới hoàn tất, atomic replace envelope thành completed mới +pending null. Chỉ giữ reset cuối; retry quá cũ trả unknown/conflict theo full epoch, không hứa dedup vô hạn.

Record completed được giữ qua normal commits và không bị GC. Thiếu/hỏng record mà store 3 yêu cầu thì recovery-required, không bỏ qua guard. Gặp pending hoặc `.tmp` reset chưa reconcile thì gate trước ordinary open. `.tmp` không chứng minh intent đã commit và không được chọn theo mtime/ID lớn nhất; inspect đúng target reset-state.json, xác định old/new, sync/cleanup temp rồi mới quyết có thể tiếp tục cấu hình cũ.

### 5.3 Phases và điểm không quay lại

| Phase | Công việc/điều kiện bền | Nếu restart |
| --- | --- | --- |
| Preflight, chưa có intent | Validate/admit/quiesce; stage/sync factory generation new_epoch revision 1 với tên/ref đã định | Không có target intent: ordinary old config chỉ được mở sau reconcile/reset-temp cleanup; staged factory là orphan |
| `prepared` | Atomic publish+sync pending giữ exact target/plan/epoch mới; chưa xóa site | Giữ maintenance, verify target/plan, xin fresh recovery/safety admission; tiếp tục, không cancel về site cũ |
| `epoch_fenced` | Atomic replace+sync store 3/new_epoch/last_reset_id | Old bindings không được ordinary open; chỉ reset recovery đọc theo recorded old/new anchors |
| `purging` | Required owners purge idempotent theo reset ID/old+new epoch; sync receipt sau completion của owner | Requery/reauthorize owner session mới; không tái dùng quiesce ACK của process cũ như live safety proof |
| `factory_bound` | Các binding trong plan trỏ factory generation; confirmed null, pins rỗng; journal desired cũ bị thay; sync đúng directory | Kiểm từng binding theo ref được record, không activate orphan/latest; tiếp tục cleanup |
| `cleaning` | Xóa old generations/staging/temp/backup nội bộ qua whitelist/owner; verify không còn ref/file site cũ | Lặp cleanup an toàn; không báo completed khi còn lỗi hoặc participant chưa verify |
| `completed` | Atomic replace+sync reset summary, no pending; reopen/validate factory snapshot và prepared result/view | Publish uncommissioned; apply unknown, confirmed null; consumers cần fresh apply/safety sessions |

Từ lúc atomic replace intent **đã được thử**, lỗi không được báo chắc chắn reset chưa bắt đầu: trả indeterminate và giữ gate tới reconcile. Điểm durable intent thành công là quyết định reset không hủy; epoch fence chỉ chạy sau khi đã xác nhận/sync intent. Mọi cleanup phá hủy dữ liệu chỉ sau epoch fence bền. Lỗi phase receipt/marker sau action giữ kết quả thật và pending, không rollback site cũ.

Factory generation phải stage trước intent bằng low-level storage reset API kiểm new epoch/ref riêng; không tạm đổi mutable epoch rồi gọi normal commit. Reset không dùng initialize hoặc ordinary GC để vượt pins. Capacity/headroom không đủ thì từ chối trước intent; không xóa bản rollback để giải phóng chỗ khi chưa admit. Sau fence có thể có nhiều rename chưa đồng bộ; reset journal điều phối, không gọi toàn chuỗi là atomic.

Phase checkpoint có thể đi sau action đã bền khi chết giữa action và cập nhật journal. Recovery đối chiếu đúng anchors/hashes trong plan: ví dụ phase prepared nhưng store đã new_epoch thì xác nhận/sync fence đó rồi tiến tiếp, không sinh epoch khác. Factory bindings/snapshot/cleanup proof và result/view allocation phải sẵn trước publish completed; sau đó chỉ publish kết quả đã chuẩn bị. Admission lease mất hiệu lực sau intent thì giữ maintenance và chờ trusted recovery admission mới, không quay về site cũ.

## 6 Bindings, purge và participants

Binding inventory trusted liệt kê toàn bộ file binding hiện có (tối đa 8), xác nhận cùng factory schema/payload được mọi reader trong plan hiểu. Stage một factory generation dùng chung được khi compatibility admission xác nhận; publication từng binding có journal gate. Binding lạ, quá trần hoặc snapshot pin không thuộc maintenance plan chặn trước intent. Không chỉ reset binding đang boot và để slot rollback mở lại site cũ.

Sau fence, old refs chỉ được dùng như cleanup anchors; không cho export/import, apply, replay hoặc normal rollback. Config owner cập nhật tất cả admitted binding active sang factory ref, confirmed null/pins rỗng, thay operations journal bằng empty format 2 để không giữ desired dedup metadata site cũ. Completed reset summary nằm ngoài normal operation journal. Quét/xóa chỉ trong descriptor-pinned config root và tên/structure whitelist; thấy symlink/unknown file/type/ownership thì pending/recovery, không recursive delete tùy ý. owner.lock inode được giữ nguyên.

Participant catalog tối đa 8 logical IDs, do composition cấp, không có callback/path từ request. Lab có `config_store` thật +`runtime_safety` guard +`site_state` purge adapter mô phỏng; production thay catalog bằng owners thực, không để catalog lab được nhận production.

Mỗi participant có preflight, quiesce/fence, purge/verify và recovery probe; transport ngoài scope. Envelope/receipt bind reset ID, store ID, old/new epoch, participant ID, current session epoch, phase và sequence nonzero. Wrong/late/duplicate altered receipt không tăng phase; session mới phải reverify durable purge state. Marker receipt trên disk là checkpoint, không tự chứng minh process hiện tại đang quiesced. One outstanding bounded step/participant, không tự retry vô hạn trong một attempt.

Runtime safety giữ no-control gate tới fresh owner/config session sau reset; Connector dừng replay/outbox cũ; net-agent giữ network policy đã chốt, không mở WAN management hoặc bỏ IPsec kill policy để hoàn tất reset. Các policy thật chỉ được công bố khi appliers có evidence. Nếu thiếu safety owner thật thì chỉ chạy model test.

## 7 Kết quả, idempotency và recovery

Business API nhận request async, trả bounded handle; status query đọc immutable reset progress. Accepted chỉ là enqueue. Kết quả phân biệt denied/busy/conflict/invalid/unsupported/capacity, cancelled-before-intent, reset_pending, indeterminate, recovery_required và completed. Completed có full new ConfigVersion, scope/catalog digest và phase; không có field tự nhận production-safe.

Request fingerprint gồm reset operation ID, actor/source/trace, full expected token và fixed action; trusted plan/defaults digest lưu riêng. Known pending/completed retry được kiểm fingerprint **trước fresh CAS/default generation**; cùng request trả cùng operation/epoch/target, giữ current config nếu sau completed đã có commit mới. Khác context/expected cùng ID conflict. Retry không đổi defaults theo firmware vừa OTA, không sinh epoch/generation mới, không chạy lại purge completed bằng request cũ.

Reset tiếp theo là operation mới với full current CAS và new epoch khác. Evicted old reset ID không được hứa historical result; expected epoch cũ vẫn conflict. Getter/status phải kiểm authority riêng, không echo account/token/secret hoặc đường dẫn từ participant error; reason dùng closed enum.

Bootstrap mở descriptor/owner lock → inspect store/reset envelope/temp → nếu pending thì publish maintenance/reset status, xin trusted recovery admission và xác nhận defaults/catalog/hardware/reader matrix recorded → resume đúng phase → ordinary config open sau complete. Không reuse admission lease/monotonic deadline của lần boot trước. Mỗi recovery attempt có deadline mới; tiến độ persistent giữ nguyên. Changed/missing catalog/default ref/hardware digest, corrupt marker hoặc unknown format giữ recovery-required, không tự chọn defaults khác/xóa intent.

Completed summary là chứng cứ đã purge ở thời điểm hoàn tất, không chạy purge lại mỗi boot: dữ liệu của commissioning mới trong epoch hiện tại phải được giữ. Ongoing normal writes không sửa reset fingerprint/target history. Factory snapshot là initial revision 1 của epoch; old expected/control/apply receipts không hợp lệ dù revision số học trùng.

Sau các commit/confirm/GC bình thường, factory generation lịch sử có thể không còn retained. Completed summary chỉ cần linkage reset ID/new epoch/store ID và checksum hợp lệ; ordinary open validate active/confirmed/pins hiện tại, không yêu cầu factory target lịch sử còn trên disk. Trong pending reset, staged factory target bắt buộc còn đủ bytes/hash. Known completed retry trả historical reset target cùng trạng thái current, không restore generation đã GC.

## 8 Ngân sách và wear

Giữ mutation 1+4, control 8, completion 16 và external view lease 8 của B; reset tối đa một, tham gia cùng ledger 512 KiB. Factory documents dùng trần A 4/64/68 KiB; record max 16 KiB, participant max 8, binding max 8, một outstanding step/participant. Defaults/catalog/plan phải có bound trước copy. View holder cũ không làm reset allocate payload vô hạn.

Attempt tối đa 30 s monotonic cho participant wait/progress; hardware/kernel I/O không hứa hard deadline. Pending retry theo caller/bootstrap schedule có backoff khởi đầu 1 s, nhân 2 tới trần 30 s; không ghi backoff/heartbeat/poll xuống flash. Chỉ sync journal khi phase hoặc durable receipt thay đổi; mỗi phase action idempotent. Không batch bỏ sync qua epoch/intent/complete boundaries vì giảm wear. Quota/headroom dùng store limits; không nới lên theo reset request.

## 9 Nút cứng và nghiệm thu

Adapter board sau này dùng hardware capability/profile, debounce, yêu cầu giữ liên tục **10 giây** theo monotonic; nhả sớm không gọi, giữ lâu chỉ gọi một lần, rearm sau nhả, boot khi nút đang giữ phải chờ nhả. Adapter tạo cùng context qua trusted physical-presence authority; không thêm nguồn button vào JSON để tự cấp quyền. GPIO/thermal/RF/power-cut/secure erase không thuộc host source PL06.4.

Traceability F12/F13 theo contract tổng: reset authority/keep-delete/defaults/multi-board, queued save/stop/OTA race, metadata 1/2/3 and legacy fail-closed, reset twice/history retry, every intent/fence/binding/purge/complete crash boundary, missing/replaced participant, stale receipt/epoch, ENOSPC/EIO/indeterminate, all bindings/pins/journal/backup cleanup và uncommissioned/applied unknown. Source plan cụ thể ở [PL06.4 C1–C3](../development/pl06.4-factory-reset-plan.md). F13 native binding model không là boot A/B; F14 nút/power-cut phải QEMU/board/HIL riêng.

Bằng chứng source C1–C3 theo [report native](../releases/pl06.4-factory-reset-native.md). Receipt thực tế thêm manager-instance và nonce attempt mới vào identity trên wire nội bộ local để recovery cùng process không tái dùng proof cũ; metadata persistent không lưu nonce/deadline monotonic. API/budget/lifecycle thực theo [technical](../development/factory-reset.md). F12/F13 kiểm file backend thật +lab safety/purge adapters; không nhận F14 hoặc real service purge/boot A/B đã đạt.
