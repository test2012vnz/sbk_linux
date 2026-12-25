# MQTT

Adapter libmosquitto client theo topic/payload/QoS contract đã chọn. Kết nối/publish callback không tự chứng minh ứng dụng backend đã lưu dữ liệu. Outbox persistent thuộc Connector và storage owner; không replay control hết hạn.

[Cấu hình và kiểm thử MQTT/TLS trên Horus](../../../docs/development/nb02-mqtt-delivery.md).
