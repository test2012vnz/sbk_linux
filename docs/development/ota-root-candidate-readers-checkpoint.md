# C3C2B checkpoint trên QEMU ARM64

Ngày02/12/2026; source chưa commit, base7be91564e60e81596e955ad0841f7b60a1622ade.
[Plan](ota-root-candidate-reader-plan.md), [technical](ota-root-candidate-readers.md).
Trạng thái: **CP1 và CP2 đạt trên source R9**.
Không dùng checkpoint này để công bố production/repeated OTA/board support.

Cập nhật rà chốt: R7 full QEMU1198,883s +raw audit +23 corruption replay đạt.
Sau đó targeted regression chứng minh late-success deadline; sửa snapshot và
global cleanup remaining budget. R9 kiểm 687 inputs với SHA
a1d5607f41f795f6b82cad28368d78a73777c89eab2e4faa7ffbe28de40f2fe1.
Native/ASan11 candidate cases mới đạt, reuse50 case không đổi (61 mỗi variant);
native16,665s/ASan19,591s/ARM installer25,104s/sáu CTest groups2,211s đạt.

R9 chạy 1.214,696 giây trên QEMU ARM64, RAM 256 MiB, hai NIC WAN/LAN.
Sáu candidate bị từ chối trước khi ghi slot, một candidate hợp lệ được cài và
kích hoạt sau khi đọc lại cặp A/B. Chuỗi boot A → B → fallback A → cold A đạt,
gồm hai lần resume không cấp lại quyền ghi và tám lần kiểm reader của Root.
Audit độc lập kiểm bảy signed bundle, policy, ảnh đĩa, NOR và journal. SQLite
quick check đạt với 909 mẫu lịch sử. Verifier từ chối 23 ca sửa sai dữ liệu.
Trong 328 mẫu RAM, MemAvailable thấp nhất 124.856 KiB và PSS cộng cao nhất
81.109 KiB. Đây là số liệu lấy mẫu trên QEMU.

`build/evidence/ota-c3c-candidate-readers/r9/checkpoint.json` ghi kết quả và
SHA-256 của `independent-audit.json` và `verifier-replay.json`. Dữ liệu B/NOR/
inventory của từng denial do guest quan sát. Audit host kiểm ảnh sau khi VM dừng.

## Evidence và kiểm tra thực tế

Evidence `build/evidence/ota-c3c-candidate-readers/` giữ từng revision/status/lệnh.
R1 native build81,574s,56 C++ cases đạt. R2 ASan subset39,455s,56 cases đạt;
ARM bốn helper82,765s/strip đạt. Normal ARM note SHA vẫn
46237bbd4b8eac222be7cab5cee8ece15f313dbec092612f8310c6dee42b7e66;
limited GC1 note a6e52cb2f5e2c3c77b73ee0f4d3568f0402d1cefb9ecc34b856bf1a816f0d565.
Actual legacy helper SHA1022599a5addc57fe9ec78510c98eb41015bb283ec45589fadd6fd4e4ab86d88.
Bốn application files đối chiếu unchanged; runtime Python/package tạo mới.

R7 chạy mới9 candidate cases native/ASan đạt, native build15,421s, ASan18,686s,
ARM installer24,802s/strip đạt; sáu CTest contract/verifier groups2,373s đạt.
Reuse50 case ngoài candidate parser không đổi, tổng phạm vi component hiện59
native và59 ASan, không là full matrix mới. Python verifier/volume8 cases nằm
trong CTest group. R7 source687 inputs, SHA
7aaed0e8162cb7234d46e149ce14938e1d7844ddad7463dabbf1dc1dce125f2e.

## Các lỗi đã tìm trong integration

| Revision | Kết quả | Thay đổi tiếp theo |
| --- | --- | --- |
| R2 | Dừng trước boot: generic image cap256MiB | Chỉ payload fixture≤512MiB; slot/RAM giữ256MiB |
| R3 | Dừng trước boot: ext4 metadata/journal vượt32MiB headroom | Payload512MiB/reserve64MiB; actual mke2fs bảy bundles đạt |
| R4 | Boot A; reader infrastructure error trước inactive write | Bounded fixed reader/mount diagnostic tails |
| R5 | Actual trusted mount dùng leaf `bundle`, adapter đòi `bundle.*` | Exact pinned mount leaf và regression extra/symlink |
| R6 | Mapping sysfs read lỗi lúc teardown | Typed errno/path, bounded stable snapshots; unbound loops absent |
| R7 | Full QEMU và raw audit/replay đạt | Chốt1198,883s/23 corruptions; rà deadline followup |
| R8 | Component10 cases đạt, chủ động dừng VM | Gom global cleanup deadline refinement |
| R9 | 11 ca component, full QEMU, raw audit và replay đạt | Chốt source để đưa lên Git |

Actual payload mkfs riêng đạt1,600s với bảy signed bundle385.921.094 bytes vào
file image512MiB; inputs unchanged. Đây chỉ là host regular-file filesystem test,
không là actual candidate mount/activation hoặc HIL evidence.

## Phạm vi tiếp theo

R9 xác minh lần cài đầu từ A trong LAB. OTA lặp lại và đảo chiều slot còn cần
định danh admission theo generation. Kiểm mất điện, NOR dự phòng và board thật
thuộc các bước nghiệm thu riêng.

Người dùng yêu cầu tiếp theo tự commit/push, kiểm và sửa CI, rồi tiếp tục roadmap
tự động. [Publication plan](p0-ota-publication-plan-2026-12-02.md) tách UI/AGENTS/
user docs, pin exact source CI SHA và không commit build/evidence/private keys.
Hiện chưa có commit/push/CI mới cho checkpoint này.
