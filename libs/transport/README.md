# Transport

Contract giao dịch/bus, timeout, scheduler và connection policy có giới hạn. Protocol adapter dùng contract này khi phù hợp; tài nguyên OS cụ thể nằm trong `platform/linux/`. Mỗi bus có một owner; scan và control không mở bus riêng.
