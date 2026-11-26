# Storage

PL06.2 đã triển khai FileConfigStore: JSON/generation, manifest/binding, CAS, durable commit/indeterminate/reconcile, journal và retention/pins/GC. Dùng Linux DurableFiles và một caller serial. Xem [technical](../../docs/development/file-config-store.md) và [native PL06.2](../../docs/releases/pl06.2-file-config-native.md); owner extension đã triển khai sau đó ở B bên dưới.

Extension PL06.3B thêm audited metadata2/explicit upgrade, retention cache/operation-info và [owner](../../docs/development/config-owner.md). PL06.4 thêm [reset engine/store3](../../docs/development/factory-reset.md)/[report](../../docs/releases/pl06.4-factory-reset-native.md): epoch fence, intent/recovery/all-binding factory publication. Field apply/real service purge vẫn chưa có; reader-floor do trusted admission cấp, không auto-migrate khi open.

Manager vẫn là owner file config/history, Connector sở hữu outbox; không đặt storage I/O vào control deadline path. Config không lưu trong SQLite. SQLite history/event/audit/outbox và các owner tương ứng thuộc scope sau; storage pass không là production/board/power-cut pass.
