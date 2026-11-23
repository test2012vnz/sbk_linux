# Storage

Adapter SQLite, transaction, migration, checkpoint, retention và truy vấn có giới hạn. Mỗi database có writer owner rõ ràng. Manager sở hữu config/history, Connector sở hữu outbox; storage không đặt transaction blocking vào control deadline path.
