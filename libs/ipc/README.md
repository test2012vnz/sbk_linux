# IPC

ZeroMQ/libzmq cùng cppzmq vận chuyển payload Protobuf qua `ipc://` trên Linux. Hợp đồng gốc ở `schemas/ipc/`; code generated nằm trong build directory. RPC DEALER/ROUTER có deadline/ID/ACK; PUB/SUB snapshot có bootstrap/resync và giới hạn queue.

Socket có owner thread riêng; domain/control không phụ thuộc header ZeroMQ/Protobuf. Các gate reconnect, duplicate, timeout sau dispatch và quyền peer ở mục 19.7 của kế hoạch.
