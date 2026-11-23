# Service lifecycle packaging

Unit/readiness/watchdog và quyền process cho image dùng systemd khi được triển khai. Board dùng init khác đi qua LifecycleBackend; domain không phụ thuộc systemd. Chỉ bật service đã có binary/config và health contract phù hợp.
