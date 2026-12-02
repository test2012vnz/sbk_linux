# Storage support và reader floors

C4D5 integration phát hiện actual retained Manager inventories còn có
`sbk.config.reset` v1, khác `reset-protocol`. Model manifest bổ sung explicit reader/
writer v1 cho cả ba Manager owners và synthetic fixtures/regression cùng khai đủ
hai format. Không bỏ reset fact hoặc đổi unknown thành compatible khi thiếu
declaration; store bytes/schema không đổi.36 reader units và native gateway shared
assessment đã đạt ở [C4D5](ota-installed-catalog-checkpoint.md); expected unknown
gate trước khi khai đủ reset được giữ trong evidence chẩn đoán, không bỏ fact.

C4D5 model fixture bổ sung update.state `sbk.edge.staged-artifact` v1 và startup
reader `sbk.edge.installed-trust` v1 (tổng7 startup declarations). Legacy minor0
fixture giữ bytes cũ. Installed assessment chỉ thêm actual staged index sau native
acquire/check, không tự khai vào mọi source-only capture chưa có staging proof.
Xem [luồng main updater](ota-installed-catalog.md), native signed/current-process/
startup/storage checkpoint đã đạt; full target/platform/boot còn mở.

C4A thêm khai báo storage/startup vào release manifest và assessment shared-storage
metadata. Đây chưa là protected platform loader, installed-release proof hoặc
admission. Actual current/fallback phải được xác minh từ artifact/boot backend và
chữ ký; actual facts phải được owner capture cùng provenance/CAS/lifetime ở bước
kế tiếp. Không deserialize report/verified flag thành quyền cài.

## Manifest

`ReleaseManifest.storage_support` optional; old minor0 fixture bytes giữ nguyên.
Khi có field này, manifest minor và minimum_reader_minor đều≥1; current reader
minor1. Payload closed version1:

```json
{
  "version": 1,
  "owners": [{
    "owner": "manager.time-policy", "component": "manager",
    "formats": [{"id": "sbk.config.store", "read": {"min": 1, "max": 3}, "write": {"min": 1, "max": 3}}]
  }],
  "startup": [{"component": "manager", "schema_id": "sbk.manager.run-config", "read": {"min": 1, "max": 2}}]
}
```

Ví dụ rút gọn không là complete release: owners phải cover đúng data_owners của
manifest, components phải tồn tại. Owner≤16/formats1..8 mỗi owner/startup≤32;
ID≤64, version1..65535, ranges contiguous/inclusive. Own read chứa toàn own write;
duplicate owner/format ID hoặc startup(component,schema_id), unknown fields,
wrong type/reference/range đều reject. Semantic closure nằm ở C++ ngoài draft7
schema. Startup là read support riêng, không suy từ document schema1 hoặc IPC minor.
Generation/store/binding/journal/reset protocol/document formats là các contract
IDs riêng; bản khai phải đúng code có thể đọc/ghi, không chỉ version đang có trên
disk. Raw release SHA và chữ ký hiện có bao phủ field mới, không hash JSON dump thay
raw bytes. Thiếu declaration ở legacy vẫn parse nhưng không được suy là hỗ trợ.

## Shared-storage assessment

`assess_storage_readers` nhận immutable candidate/current/fallback ReleaseDocument,
required-owner policy riêng, observed owner/component/schema-family/format versions
và startup component/schema/version. Required1..16, facts đủ đúng set/không extras,
formats1..16/observed owner, startup1..32; invalid/duplicate/unbounded input trả unknown.
Fact schema family/owner component phải khớp declaration, không tự ánh xạ namespace.

Mọi phía phải khai reader cho actual formats và startup version. Với shared data,
write range của **mỗi** phía phải nằm trong read range **mọi** phía; vì vậy candidate
có thể ghi control3 vẫn bị chặn nếu fallback chỉ đọc2, dù hiện tại store còn2.
Format writer mới nằm ngoài observed inventory không được lọc đi để xanh. Manifest
thêm/bớt owner ngoài required policy làm incomplete/unknown. Missing declaration,
unsupported required extension/reader version trả unknown; explicit family/component/
range mismatch trả incompatible. Copy-on-write cần branch/prepare proof riêng và
trả unknown, không tự giả migrator đã đọc được dữ liệu. Logical schema version
đang lưu và write_schema của cả ba phía cũng phải nằm trong logical read range
của mọi phía. Với COW chưa có branch proof, bỏ các phép so shared-branch của owner
đó; component/schema-family binding vẫn được kiểm độc lập.

Report giữ SHA ba manifest theo thứ tự candidate/current/fallback và tối đa16
issues. Incompatible không bị unknown hạ cấp khi diagnostic budget đã đầy.
Allocation/unexpected error không thành shared_compatible. Không OS/IPC/file I/O,
callback, persistent write, key/secret, schema migration, thread hoặc buffer tăng
không giới hạn. Caller giữ facts/policy sống tới khi call trả; result không giữ
mutable pointer sang chúng. Shared-compatible chỉ là các requirements đã xét,
không là whole-catalog completeness, freshness, signature/platform/installed proof,
maintenance, physical pin hoặc install grant. Actual target phải thu cả updater
state và các owners mới, không bỏ source thiếu để gọi hàm với set nhỏ hơn.

## Trạng thái và kiểm thử

Golden `release-storage-v1.json` là model-not-an-image có năm owner, không phải
installed software/support declaration production. Fixtures quan sát format viết
độc lập với declarations. Đã soạn tests parser/schema/version/closure/bounds,
legacy unknown, writer floors, startup2/fallback1, owner coverage/family binding,
COW/diagnostic cap và provenance. CP0 release19/storage22 rồi storage25 đạt trước
review cuối. Checkpoint CP1 ngày01/12/2026 đã đạt **release19+storage28+verifier21
mỗi Debug và strict ASan/UBSan**; ARM64 Release đạt release19+storage28 bằng QEMU
user-mode Cortex-A53, đồng thời compile native verifier/probe/helper ARM64. Không
chạy child-verifier21 hoặc RAUC signed reader trên ARM ở checkpoint này.

[Evidence](../../build/evidence/ota-c4a-storage-readers/verification.json) khóa552
source inputs SHA`9272c288efa58e38814706196cf3607d9394acc0d15d71b165363509b1177c69`,
compile commands C++20/sanitizer flags, binary SHA/ELF và test counts. Native Linux
verifier đạt **16 tình huống bundle LAB ký thật**, gồm storage_support/raw manifest
SHA và signed minimum_reader_minor0 bị reject dù reader xác minh chữ ký thành công.
Hai positive legacy/storage chạy riêng với strict ASan/UBSan; Python driver16 không
truyền sanitizer environment nên không gán nhãn cả16 là sanitizer pass. Raw parser
cũ vẫn đọc legacy, reject field mới; frozen native verifier cũ reject cùng signed
storage bundle ở invalid_manifest/child_exit0. Phép thử frozen đầu dùng nhầm staging
đã có ready nên exit3 trước verification; giữ log, chạy lại với root riêng đạt
semantic rejection, không sửa product source/bundle hoặc nhận exit3 là parser proof.

Fixture MODEL dù ký thật vẫn không chứng minh installed software hoặc reader
conformance của image. Source không đổi trong checkpoint, các jobs/collector đã
terminal; không chạy lại full P0/QEMU guest/TSan cho pure metadata assessment.
Actual owner/startup/updater-state sources, protected platform và signed installed
current/fallback proof, retention/pins/maintenance/prepare/admission và U3D real A/B
vẫn cần đầu ra riêng. [Kế hoạch và gate còn mở](ota-storage-reader-plan.md).

C4B1 đã bổ sung [actual updater journal inspection](ota-trial-journal.md#c4b1-đọc-kiểm-actual-updater-journal)
qua cùng serial owner và local development command. Raw SHA/format/revision được
đọc kiểm lại từ disk với full CAS và deadline/cancel/cross-read clock continuity,
không dùng snapshot cached làm disk proof. C4B2 đã [ghép source capture](ota-source-catalog.md)
với LAB backend/admission, Manager primary/polling/time, archive và applied startup
receipts qua một updater/client. Manager active metadata chưa là toàn bộ actual
control/retained disk inventory; persisted startup/protected installed records và
platform proof vẫn thiếu, catalog_complete/install_authority luôn false. C4A MODEL
declarations vẫn không được dùng thay actual software conformance.

[C4C1](ota-config-inventory.md) đã có read-only actual store/operations/reset/
binding/all-generation inventory và CP1 trực tiếp, chưa đi qua Manager IPC.
C4C2 đã thêm [typed owner/IPC handoff](ota-inventory-ipc.md) với compact ranges và
known absence. StoredFormat giữ legacy exact version hoặc exclusive observed_range/
known_absent. Exact/range phải có versions1..65535; absent có version0 và không
range, không tương đương missing proof. Assessment kiểm endpoints của observed
range; absent bỏ actual-instance check nhưng vẫn cần format declaration và mọi
writer floors của candidate/current/fallback. Không tự đặt catalog_complete.

Observed requirements cap16 không đổi signed release storage_support v1 cap8;
nếu actual kho có hơn tám contract IDs mà release không khai đủ thì gate giữ
unknown, không truncate hoặc suy software hỗ trợ. Summary của FileConfigStore
đọc kiểm cả generation không còn ref, vì vậy retained format cũ không bị mất.
