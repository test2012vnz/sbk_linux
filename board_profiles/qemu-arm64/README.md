# QEMU ARM64 profile

Dành cho board ảo ARM64 `virt` với kernel/rootfs, tài nguyên ảo và update layout riêng. Profile phục vụ QEMU.

Boot smoke 256 MiB đã chạy với Ubuntu ARM64 `6.8.0-151-generic`, BusyBox, CPU Cortex-A53 và hai NIC virtio. Guest đối chiếu MAC để xác định WAN/LAN. Initramfs thử và evidence ở `build/qemu-arm64/` và `build/evidence/qemu-arm64-256mib-boot/`.

CP2 Release đạt hai lượt với Runtime, Manager và net-agent chạy đồng thời. DHCP và LAN ARP đi qua backend `veth` N3. Hai NIC virtio được kiểm nhận diện và bind vai trò theo MAC. Runner dùng TCG `icount` để kiểm chức năng và RAM. [Kết quả ARM64](../../docs/development/board-256mib-ethernet-ipsec-capacity-plan.md#kết-quả-cp2-arm64-ngày-29112026).
