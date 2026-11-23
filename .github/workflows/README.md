# Workflow CI

`native.yml` chạy configure/build/CTest Debug và Release trên Ubuntu 24.04; checkout pin bằng SHA và không lưu credential. [Run G0.1](https://github.com/test2012vnz/sbk_linux/actions/runs/45102295770) đã hoàn tất thành công cho cả hai job tại commit source `c69af50`. Các job ASan hosted/QEMU/target chưa có trong workflow này; xem [evidence](../../docs/releases/g0.1-github.md).
