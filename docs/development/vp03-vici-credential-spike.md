# VP03.3A — Kiểm chứng credential VICI và CRL

Ngày 28/11/2026. Probe Debug chạy trong QEMU 8.2.2 x86_64 với kernel guest `6.8.0-147-generic`, strongSwan `5.9.13-2ubuntu4.24.04.5` và `davici` v1.7 tại commit `c8f55cc8df7d2333422dc9233b30bd0eb9917883`. Fixture kế thừa hai namespace, veth, XFRM và traffic guard của VP01. Kho credential VP03.2 và đường áp VPN VP02 tiếp tục dùng contract hiện có. [Probe](../../tests/lab/vp03_vici_credential_probe.cpp) · [Fixture](../../tests/integration/ipsec_vp03_credentials.sh).

## Quyền socket và vòng đời credential

| Phép kiểm | Kết quả quan sát |
| --- | --- |
| Scope endpoint | Thư mục socket root/root 0700, socket root/root 0770. Root đọc được `SO_PEERCRED` gồm đúng PID của `charon`, UID/GID 0 và đối chiếu namespace mạng. Child UID/GID 65534, đã bỏ supplementary groups, bị từ chối với errno 13. |
| Nạp và thu hồi key | Kho VICI ban đầu có một key từ VP01. Nạp PKCS#8 P-256 DER thử làm inventory tăng lên hai. Nạp lại cùng key trả cùng ID và inventory vẫn hai. Unload đúng ID đưa danh sách về một. Lặp unload trả lỗi và key gốc được giữ. |
| Lifecycle chứng thư | `load-cert` nhận leaf DER, và `list-certs` vẫn thấy leaf sau khi private key của leaf đã được unload. ID key là dấu hiệu của public key. `get-keys` phản ánh phần inventory do VICI nạp. [Contract strongSwan 5.9.13](https://raw.githubusercontent.com/strongswan/strongswan/5.9.13/src/libcharon/plugins/vici/README.md#load-key). |
| Đổi daemon | Trong khi guard đóng, watcher thấy peer cũ mất hiệu lực. Kết nối lại trên cùng client tăng socket epoch và daemon epoch. Daemon mới trả key/connection inventory rỗng và `list-certs` rỗng trước lần nạp tiếp theo. Probe protected bị drop cả trước và sau restart. |

VICI đặt quyền truy cập ở ranh giới socket. Kết quả UID nêu trên áp dụng cho hai identity và cấu hình fixture đã thử. Composition production cần policy riêng cho UID/GID, namespace và quyền của supervisor. [Khuyến nghị socket VICI](https://docs.strongswan.org/docs/5.9/plugins/vici.html).

## Chính sách CRL strict

Gateway dùng `revocation = strict` cho remote identity hub. Fixture giữ cùng CA và leaf của hub, tạo các CRL ký trong guest, dùng daemon mới giữa các biến thể và đối chiếu inventory. Probe kiểm lý do validation từ log trong guest, số CHILD SA qua VICI và bộ đếm packet trên WAN ảo. Guard đóng trong giai đoạn thiết lập. Ca CRL còn hạn chỉ mở guard sau khi đọc lại đúng peer và CHILD ở hai đầu. Ca âm giữ guard và đối chiếu bộ đếm drop tăng. [Chính sách revocation](https://docs.strongswan.org/docs/5.9/swanctl/swanctlConf.html).

| CRL trên gateway | Kết quả IKE/CHILD | IKE UDP | ESP gateway → hub | ESP hub → gateway | Plaintext protected | Kernel drop |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Còn hạn, leaf chưa bị thu hồi | 1 CHILD mỗi đầu, ping hai chiều đạt | 6 | 4 | 4 | 0 | 0 |
| Thiếu | Từ chối, 0 CHILD cả hai đầu | 8 | 0 | 0 | 0 | 0 |
| Hết hạn | Từ chối, 0 CHILD cả hai đầu | 8 | 0 | 0 | 0 | 0 |
| Có entry thu hồi leaf của hub | Từ chối, 0 CHILD cả hai đầu | 8 | 0 | 0 | 0 | 0 |

## Checkpoint

```sh
cmake --preset linux-debug -DSBK_EDGE_ENABLE_IPSEC_LAB=ON
cmake --build --preset linux-debug --target sbk-edge-vp03-vici-credential-probe
bash -n tools/qemu/run-vp01-smoke.sh
bash -n tests/integration/ipsec_vp03_credentials.sh
bash tools/qemu/run-vp01-smoke.sh credentials
```

Build Debug đạt. Probe gọi ngoài fixture trên WSL bị từ chối. Guest trả `VP01_GUEST_EXIT=0` và snapshot mạng supervisor trước/sau trùng. Evidence ở `build/evidence/vp03.3a/guest-20261128T072733Z-421/`, gồm `crl-summary.log`, `guest.log`, `postcheck.log` và checksum. Khóa chỉ sinh trong guest. PCAP dùng tạm trong guest và chỉ export bộ đếm. Đã đối chiếu 36 checksum đầu vào ngoài runner, cùng checksum phiên bản runner hiện tại.

Lượt QEMU đầu đi hết bài trong guest. Bước kiểm log phía host trả lỗi vì coi hai header SSH công khai do cloud-init in là marker bí mật. Sau khi sửa, chạy lại chính bước kiểm cuối trên log đã thu và đạt. Hai mẫu marker private PEM và core dump đều bị từ chối. Tái dùng guest vì phần bootstrap, binary và fixture của bài chạy không đổi.

## Ràng buộc cho bước nối backend

- Gắn activation proof với phiên daemon, generation, leaf SHA-256, trust và bằng chứng IKE/CHILD/XFRM. Key ID có thể trùng khi dùng lại cùng public key. Nạp key thành công và đọc được inventory chỉ xác nhận thao tác credential trong phiên quan sát.
- Khi cleanup key/cert còn bất định, giữ guard và reconcile. Restart có guard là đường đã kiểm để về epoch rỗng trong fixture. Spike kiểm residue sau unload key. Ca chủ động làm mất ACK thuộc kiểm chứng tích hợp.
- Probe tái dùng đường JSON giới hạn 1 KiB của ViciLab. Dữ liệu thử DER P-256 phù hợp trần này. Thư viện đã pin giải phóng buffer request và có đường realloc. Bước kế tiếp cần đường gửi binary riêng có trần theo validator và kiểm xóa phần buffer chứa key do client sở hữu. [Source davici đã pin](https://github.com/strongswan/davici/blob/c8f55cc8df7d2333422dc9233b30bd0eb9917883/davici.c).
- Đã kiểm CRL local trên daemon fixture và đồng hồ guest. Mốc sau cần chứng minh tái áp dụng trong lúc rotation, lỗi mất ACK, thời gian chưa tin cậy và trạng thái revoke sống qua OTA. QEMU ARM64, BSP, board/HIL và bảo vệ credential sản phẩm chưa được kiểm ở bước này.
