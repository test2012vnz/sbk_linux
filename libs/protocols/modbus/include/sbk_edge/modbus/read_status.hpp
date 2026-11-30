#pragma once

namespace sbk::edge::modbus {

enum class ReadStatus { ok, invalid_request, unknown_bus, busy, cancelled, timeout, exception, io_error, quarantined,
    backoff, unknown_endpoint };

}  // namespace sbk::edge::modbus
