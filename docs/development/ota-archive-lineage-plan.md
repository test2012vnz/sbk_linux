# OTA C2C3A: lineage kho lịch sử IEC104

Ngày01/12/2026, tự phê duyệt theo ủy quyền tự động active. Lượt trước là progress: executable catalog/config, native/sanitizer và QEMU hai boot đã có evidence;517 input hiện tại đối chiếu khớp snapshot cuối, không job build/test còn chạy. [Kế hoạch target/catalog](ota-target-catalog-plan.md), [manifest](ota-release-manifest.md). C2C3 cần actual target/current/fallback và required owner lineage; không được dùng station ID/cursor thay branch hoặc bỏ archive khỏi completeness.

## Khảo sát và quyết định

`EvnArchiveStore` dùng SQLite application_id SBIE/user_version1, station một row (identity,CA,cursor,last_seq,expired), sample và UTC index. `initialize()` v1 đọc các cột có tên, không SELECT*; append/ACK cập nhật cột cụ thể. ID trạm là cấu hình, có thể giữ nguyên khi DB được tạo lại, nên không là ID nhánh dữ liệu. Counter/cursor đổi theo từng mẫu, cũng không là schema lineage.

Thêm optional metadata format1 trong chính row station: branch16byte/origin(created hoặc adopted)/operation ID khi adopt. Dùng các cột namespace sbk_lineage_ riêng; không tạo table/index hoặc writer thứ hai. SQL user_version1/payload/replay/cursor/retention/quota không đổi, extension phải được kiểm bằng actual legacy binary chứ không suy chỉ từ SQL. Physical data schema thay đổi trong tương lai vẫn cần version/migration riêng.

New DB chỉ tạo branch khi owner cung cấp nguồn ID typed không-zero. API open ba tham số cũ vẫn tạo/đọc schema legacy; open mới không tự annotate DB cũ. DB cũ thiếu cột trả metadata absent/legacy-unverified, data plane vẫn hoạt động. Có metadata sai/partial/unknown version không bị coi là legacy hoặc silently overwrite. Metadata không cấp maintenance/OTA authority và không chứng minh cặp software/data lịch sử trước adoption.

Adoption API riêng chỉ cho serial archive owner sau khi caller đã quiesce capture/replay và kiểm quyền/maintenance ở boundary (chưa có remote endpoint). Bind expected station + ArchiveState CAS + operation ID và deadline/stop, không ghi nếu lệch. Tạo branch bên ngoài transaction qua provider bounded/non-reentrant, recheck CAS trong transaction, ALTER/UPDATE/commit atomic. Same operation retry trả đúng receipt sau mất ACK kể cả data counters đã đổi; operation khác không overwrite lineage. SQLite error/uncertain commit phải inspect/retry exact operation, không cấp ID mới rồi bỏ dấu hiệu cũ. Adoption origin ghi rõ; actual installed/fallback reader floors và physical generation pin vẫn là C2C3/prepare sau.

## Phạm vi trước sửa source

- `libs/protocols/iec104/include/sbk_edge/iec104/evn_archive_store.hpp`, `src/evn_archive_store.cpp`: types/source/open overload/lineage read/adopt CAS, deadline + SQL progress guard và validation, giữ numeric ArchiveError cũ (nếu thêm conflict thì append).
- `evn_archive_worker.hpp`: Config optional ID source append cuối, report metadata immutable từ startup; không tự nhận report cache là worker heartbeat hoặc OTA pin. Chưa mở adoption qua worker/IPC.
- `apps/connector/main.cpp`: Linux epoch provider ở app adapter cho DB mới, report lineage qua diagnostic archive stats; không đưa health generation/time quality vào branch, không thay northbound hoặc replay command semantics.
- Unit archive/CMake, lab compatibility helper/process và technical/SESSION/evidence. Trước sửa lưu binary Connector và library/source hash cũ vào private test prefix để kiểm actual v1 đọc/update DB có extension; không ghi block device host. Không formatter/generator ngoài scope, không động file riêng người dùng.

Không auto-adopt DB production cũ hoặc migrate shared data khi mở file. Không đổi signed release manifest hoặc giả lập fallback reader proof. Branch mới sau recreate/reset; append/prune/ACK/checkpoint/reopen không đổi branch. COW fork/migration chain cần gate riêng, chưa kết luận supported từ format1.

## Kiểm thử và đầu ra

CP0: tạo/reopen/source failure/legacy absent, append/ACK/prune giữ branch, recreate đổi branch, malformed/partial/unknown metadata, adopt CAS/deadline/cancel/idempotence/rollback và quota. CP1 archive component + ASan/UBSan; TSan khi worker/report path bị ảnh hưởng, actual old Connector read/write preserving metadata với provenance frozen. Kiểm page_count/WAL không thêm metadata write mỗi capture; giới hạn byte constant, không lấy syscall timing host làm tuổi thọ eMMC.

Sau freeze build ARM64/Connector integration, nối evidence metadata qua reboot QEMU256MiB/hai Ethernet WAN/LAN khi source ổn định. Chạy test theo checkpoint, không full matrix mỗi edit; old tests reused nếu relevant input không đổi. Technical docs phải phân biệt legacy-unverified/new/adopted, API/config, lifetime, error/migration và kết quả thực. Không nhận lineage alone là complete catalog/admission hoặc real A/B; tiếp tục time-policy/installed software/actual target và prepare/job/U3D sau component này. Chưa commit/push/CI, tunnel/board để sau.

CP2 wiring cụ thể trước sửa harness: `tests/integration/gateway_boot_test.py` lấy diagnostic archive stats ở các pha đã có (không thêm socket hoặc storage writer), đối chiếu branch qua Connector SIGKILL/network gate/Manager-Runtime restart và factory reset hiện chỉ reset config. Lưu reference metadata trong thư mục fixture root để kiểm boot sau; reference không là authority hoặc nguồn catalog. `tools/qemu/run-arm64-wan-lan-256mib.sh` đối chiếu hai report boot. Không đổi semantics reset archive; khi chính DB được tạo lại branch phải mới (unit). Dùng lại mode ota-confirmation256MiB/2NIC, sau native gateway và sanitizer component; actual A/B vẫn chưa có.
