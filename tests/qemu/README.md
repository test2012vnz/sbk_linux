# QEMU integration tests

Test boot/smoke, service/IPC, networking và OTA trên guest ARM64. Công cụ dựng/chạy lab ở `tools/qemu/`, profile máy ảo ở `board_profiles/qemu-arm64/`. Mock OTA pass không chứng minh boot trial/confirm/rollback thật.

`wan-lan-256mib.py` chạy cùng kịch bản trên image Release C1 x86_64 và image ARM64 dựng từ cross-build. Guest nhận hai NIC theo `wan-lan-256mib.nics.json`. Bài DHCP dùng hai namespace cách ly và backend veth N3. Client tải duy trì hai phiên IPC riêng cho Runtime và Manager. [Cách chạy x86_64](../../tools/qemu/README.md#wanlan-trên-qemu-x86_64-256-mib) · [Cách chạy ARM64](../../tools/qemu/README.md#wanlan-trên-qemu-arm64-256-mib).
