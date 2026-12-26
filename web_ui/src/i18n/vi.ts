export default {
  app: { name: 'SBK Edge Gateway', language: 'Ngôn ngữ', logout: 'Đăng xuất', role: 'Quyền' },
  nav: { dashboard: 'Tổng quan', ports: 'Cổng', devices: 'Thiết bị', control: 'Điều khiển', history: 'Lịch sử', network: 'Mạng & VPN', alarms: 'Cảnh báo', system: 'Hệ thống' },
  common: { loading: 'Đang tải…', retry: 'Thử lại', refresh: 'Làm mới', save: 'Lưu', cancel: 'Hủy', confirm: 'Xác nhận', none: 'Không có', noPermission: 'Quyền của bạn không cho phép thao tác này', yes: 'Có', no: 'Không' },
  err: { unauthorized: 'Phiên đã hết hạn', forbidden: 'Không đủ quyền', rate_limited: 'Quá nhiều yêu cầu, thử lại sau', conflict: 'Xung đột: dữ liệu đã đổi, hãy tải lại', http: 'Lỗi máy chủ', network: 'Không kết nối được gateway', timeout: 'Yêu cầu quá thời gian', unavailable: 'Dữ liệu không khả dụng' },
  quality: { GOOD: 'TỐT', STALE: 'CŨ', BAD: 'LỖI', UNAVAILABLE: 'KHÔNG CÓ', age: 'tuổi' },
  apply: { saved: 'Đã lưu', applied: 'Đã áp dụng', pending: 'Đang chờ', failed: 'Thất bại' },
  stage: { accepted: 'Đã nhận', dispatched: 'Đã gửi', readback_verified: 'Đã đọc lại xác minh', effect_observed: 'Đã quan sát hiệu quả', pending: 'chờ', done: 'xong', failed: 'lỗi', unknown: 'chưa rõ' },
  login: { title: 'Đăng nhập', username: 'Tên đăng nhập', password: 'Mật khẩu', submit: 'Đăng nhập', failed: 'Đăng nhập thất bại' },
  dash: { title: 'Tổng quan', pv: 'PV', pcc: 'PCC', load: 'Tải', bess: 'BESS', alarms: 'Cảnh báo đang hoạt động', uplink: 'Đường lên', vpn: 'VPN' },
  ports: { title: 'Cổng', rs485: 'RS485', ethernet: 'Ethernet', digital_inputs: 'Ngõ vào số', digital_outputs: 'Ngõ ra số', analog_inputs: 'Ngõ vào analog', can_buses: 'CAN', empty: 'Không có cổng loại này', usable: 'Dùng được', unusable: 'Không khả dụng / cũ', carrier: 'Liên kết', profile: 'Profile' },
  devices: { title: 'Thiết bị', bus: 'Bus', profile: 'Profile', poll: 'Thăm dò', empty: 'Chưa có thiết bị' },
  control: { title: 'Điều khiển', target: 'Mục tiêu', setpoint: 'Giá trị đặt (kW)', send: 'Gửi lệnh', confirmTitle: 'Xác nhận lệnh điều khiển', confirmBody: 'Lệnh sẽ được gửi tới thiết bị hiện trường.', stages: 'Các giai đoạn của lệnh', refresh: 'Làm mới giai đoạn' },
  history: { title: 'Lịch sử', series: 'Chuỗi', from: 'Từ (UTC)', to: 'Đến (UTC)', load: 'Tải', next: 'Trang sau', prev: 'Trang trước', end: 'Hết dữ liệu', page: 'Trang', empty: 'Không có dòng nào', time: 'Thời gian (UTC)', value: 'Giá trị' },
  net: { title: 'Mạng & VPN', wan: 'WAN', lan: 'LAN', unused: 'Không dùng', role: 'Vai trò', mode: 'Chế độ', address: 'Địa chỉ', prefix: 'Prefix', gateway: 'Gateway', apply: 'Áp dụng', revision: 'Revision', confirmTitle: 'Áp dụng cấu hình mạng', confirmBody: 'Áp dụng có thể làm gián đoạn kết nối. Bộ hẹn giờ rollback bảo vệ đường quản trị.', invalidAddress: 'Địa chỉ IPv4 không hợp lệ', invalidPrefix: 'Prefix phải từ 1–32', invalidGateway: 'Gateway không hợp lệ', duplicateRole: 'Chỉ một cổng được là WAN', conflictMsg: 'Cấu hình đã bị đổi ở nơi khác (xung đột revision). Hãy tải lại.', ipsec: 'IPsec', sas: 'Child SA', cert: 'Chứng chỉ hết hạn', failover: 'Failover', active: 'Đường lên đang dùng' },
  alarms: { title: 'Cảnh báo', ack: 'Xác nhận', acked: 'Đã xác nhận', empty: 'Không có cảnh báo' },
  system: { title: 'Hệ thống', ota: 'OTA', backup: 'Sao lưu cấu hình', preview: 'Xem trước bản sao lưu', password: 'Đổi mật khẩu', current: 'Mật khẩu hiện tại', next: 'Mật khẩu mới', change: 'Đổi', support: 'Phiên hỗ trợ', done: 'Xong' }
}
