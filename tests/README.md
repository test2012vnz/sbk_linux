# Kiểm thử

Phân loại theo mục đích: `unit`, `golden`, `integration`, `scenarios`, `qemu`, `hil`, `e2e`, `fixtures`. Cùng source/contract/scenario dùng lại giữa host, guest và target. Ghi tách evidence local/CI/QEMU/HIL.

Fixture lab hợp lệ dùng nguồn ở `configs/lab/`, không copy thành nhiều bản nguồn. Fixture sai/biên phục vụ test ở `tests/fixtures/`.

Đã có 45 unit test GoogleTest trong `unit/config/` và một nhóm CLI Python standard library với 8 tình huống trong `config_cli_test.py`; mỗi preset có 46 mục CTest. Nhóm CLI gồm kiểm tên public trong help/version sau khi đổi sang `sbk-edge-runtime`. Các thư mục integration/QEMU/HIL khác vẫn là khung cho đợt sau; xem [evidence G0.1](../docs/releases/g0.1-native.md) và [đổi tên](../docs/releases/g0.1-rename.md).
