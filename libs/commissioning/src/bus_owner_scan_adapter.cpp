#include <sbk_edge/commissioning/bus_owner_scan_adapter.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <stdexcept>
#include <thread>

namespace sbk::edge::commissioning {
namespace {

ProbeResult failed(const char* code, std::uint32_t rtt_ms = 0) {
    ProbeResult result;
    result.reachable = false;
    result.rtt_ms = rtt_ms;
    result.error_code = code;
    return result;
}

bool has_control(std::string_view text) noexcept {
    return std::any_of(text.begin(), text.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20 || u == 0x7f;
    });
}

}  // namespace

BusOwnerScanAdapter::BusOwnerScanAdapter(RegisterBusOwner& owner, std::vector<ProbeSignature> signatures,
                                         ScanClock& clock)
    : owner_(owner), signatures_(std::move(signatures)), clock_(clock) {
    if (signatures_.empty()) { throw std::invalid_argument("probe_signatures_empty"); }
    for (const auto& sig : signatures_) {
        if (sig.word_count < 1 || sig.word_count > kMaxProbeSignatureWords) {
            throw std::invalid_argument("probe_signature_word_count");
        }
        if (sig.model_hint.empty() || has_control(sig.model_hint)) {
            throw std::invalid_argument("probe_signature_model_hint");
        }
    }
}

std::shared_ptr<BusOwnerScanAdapter::BusLock> BusOwnerScanAdapter::lock_for(const std::string& bus_id) {
    std::lock_guard<std::mutex> guard(locks_mutex_);
    auto it = locks_.find(bus_id);
    if (it == locks_.end()) { it = locks_.emplace(bus_id, std::make_shared<BusLock>()).first; }
    return it->second;
}

ProbeResult BusOwnerScanAdapter::probe(const Endpoint& endpoint, std::uint32_t timeout_ms, std::stop_token stop) {
    if (endpoint.transport != EndpointTransport::rs485) { return failed("unsupported_transport"); }
    if (stop.stop_requested()) { return failed("cancelled"); }
    if (!owner_.owns_bus(endpoint.bus_id)) { return failed("unknown_bus"); }
    if (owner_.bus_quarantined(endpoint.bus_id)) { return failed("bus_quarantined"); }
    if (endpoint.unit_id > 255) { return failed("io_error"); }
    probe_count_.fetch_add(1);

    const std::uint64_t start_ms = clock_.now_ms();
    const auto elapsed = [&]() -> std::uint64_t {
        const auto now = clock_.now_ms();
        return now >= start_ms ? now - start_ms : 0;
    };
    const auto remaining = [&]() -> std::uint32_t {
        const auto used = elapsed();
        return used >= timeout_ms ? 0U : static_cast<std::uint32_t>(timeout_ms - used);
    };
    // B5: giữ thời gian đo thật (51 ms khi hạn 50 ms); không kẹp về timeout_ms để scanner thấy phản hồi quá hạn.
    const auto rtt = [&]() { return static_cast<std::uint32_t>(std::min<std::uint64_t>(elapsed(), UINT32_MAX)); };

    // Tuần tự hóa theo bus_id; hai bus khác nhau không chặn nhau. Chờ khóa vẫn tôn trọng stop và ngân sách.
    const auto bus_lock = lock_for(endpoint.bus_id);
    std::unique_lock<std::mutex> serial(bus_lock->mutex, std::defer_lock);
    // try_lock + ngủ ngắn thay cho timed_mutex: libtsan của gcc 13 không chặn pthread_mutex_clocklock (báo sai).
    while (!serial.try_lock()) {
        if (stop.stop_requested()) { return failed("cancelled"); }
        if (remaining() == 0) { return failed("timeout", rtt()); }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // Bus có thể bị cô lập trong lúc chờ khóa.
    if (owner_.bus_quarantined(endpoint.bus_id)) { return failed("bus_quarantined"); }

    bool seen_alive = false;
    bool fault_after_alive = false;
    std::array<std::uint16_t, kMaxProbeSignatureWords> buffer{};
    for (const auto& sig : signatures_) {
        if (stop.stop_requested()) { return failed("cancelled"); }
        const auto budget = remaining();
        if (budget == 0) {
            if (seen_alive) { break; }
            return failed("timeout", rtt());
        }
        const auto words = std::span<std::uint16_t>(buffer.data(), sig.word_count);
        const BusReadOutcome out = owner_.read_registers(endpoint.bus_id, sig.bank,
            static_cast<std::uint8_t>(endpoint.unit_id), sig.start_register, words, budget, stop);
        // Hủy hoặc quá hạn xảy ra trong lúc đọc thì kết quả không còn hợp lệ, kể cả khi đọc thành công.
        if (stop.stop_requested()) { return failed("cancelled", rtt()); }
        if (elapsed() > timeout_ms) { return failed("timeout", rtt()); }
        switch (out.error) {
        case BusReadError::none:
            seen_alive = true;
            if (!sig.expected_first_word || buffer[0] == *sig.expected_first_word) {
                ProbeResult hit;
                hit.reachable = true;
                hit.model_hint = sig.model_hint;
                hit.rtt_ms = rtt();
                return hit;
            }
            break;
        case BusReadError::exception_response:
            seen_alive = true;  // thiết bị sống nhưng không hỗ trợ thanh ghi này
            break;
        case BusReadError::quarantined:
            return failed("bus_quarantined");
        case BusReadError::unknown_bus:
            return failed("unknown_bus");
        case BusReadError::cancelled:
            return failed("cancelled");
        case BusReadError::timeout:
        case BusReadError::crc_error:
        case BusReadError::io_error: {
            // Không gọi thêm signature để không vượt ngân sách và không đoán qua khung lỗi.
            if (seen_alive) { fault_after_alive = true; break; }
            const char* code = out.error == BusReadError::timeout ? "timeout"
                : out.error == BusReadError::crc_error ? "crc_error" : "io_error";
            return failed(code, rtt());
        }
        }
        if (fault_after_alive) { break; }
    }
    if (seen_alive) {
        if (elapsed() > timeout_ms) { return failed("timeout", rtt()); }
        ProbeResult generic_hit;
        generic_hit.reachable = true;
        generic_hit.model_hint = kGenericModbusRtuHint;
        generic_hit.rtt_ms = rtt();
        return generic_hit;
    }
    return failed("io_error", rtt());
}

}  // namespace sbk::edge::commissioning
