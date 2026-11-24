# Storage

Định hướng, chưa triển khai: backend file JSON/generation cho cấu hình, commit nguyên tử và recovery; adapter SQLite cho history/event/audit/outbox, migration, checkpoint, retention và truy vấn có giới hạn. Manager sở hữu file config/history, Connector sở hữu outbox; mỗi store có writer owner rõ ràng. Config không lưu trong SQLite và storage không đặt I/O blocking vào control deadline path.
