#include <sbk_edge/commissioning/bounded_scanner.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <set>

namespace sbk::edge::commissioning {
namespace {

bool field_ok(const std::string& value) noexcept {
    if (value.empty() || value.size() > kMaxEndpointFieldLength) return false;
    return std::none_of(value.begin(), value.end(), [](char c) {
        const auto u = static_cast<unsigned char>(c);
        return u < 0x20U || u == 0x7FU;
    });
}

constexpr std::uint64_t saturating_add(std::uint64_t a, std::uint64_t b) noexcept {
    return a > std::numeric_limits<std::uint64_t>::max() - b ? std::numeric_limits<std::uint64_t>::max()
                                                             : a + b;
}

}  // namespace

std::string endpoint_key(const Endpoint& endpoint) {
    if (endpoint.transport == EndpointTransport::rs485) {
        return "rs485|" + endpoint.bus_id + "|" + std::to_string(endpoint.unit_id);
    }
    return "tcp|" + endpoint.host + "|" + std::to_string(endpoint.port) + "|" +
           std::to_string(endpoint.unit_id);
}

bool endpoint_valid(const Endpoint& endpoint) noexcept {
    if (endpoint.transport == EndpointTransport::rs485) {
        return field_ok(endpoint.bus_id) && endpoint.host.empty() && endpoint.port == 0 &&
               endpoint.unit_id >= 1 && endpoint.unit_id <= 247;
    }
    return field_ok(endpoint.host) && endpoint.bus_id.empty() && endpoint.port != 0 &&
           endpoint.unit_id <= 255;
}

std::uint64_t SteadyScanClock::now_ms() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

bool SteadyScanClock::wait_until_ms(std::uint64_t deadline_ms, std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any cv;
    std::unique_lock lock(mutex);
    const auto deadline = std::chrono::steady_clock::time_point(
        std::chrono::milliseconds(static_cast<std::chrono::milliseconds::rep>(deadline_ms)));
    // Trả true khi tới hạn mà chưa bị stop.
    cv.wait_until(lock, stop, deadline, [] { return false; });
    return !stop.stop_requested() && std::chrono::steady_clock::now() >= deadline;
}

const char* scan_status_name(ScanStatus status) noexcept {
    switch (status) {
        case ScanStatus::completed: return "completed";
        case ScanStatus::cancelled: return "cancelled";
        case ScanStatus::duration_exceeded: return "duration_exceeded";
        case ScanStatus::invalid_request: return "invalid_request";
    }
    return "unknown";
}

std::string BoundedScanner::validate(const std::vector<Endpoint>& targets, const ScanLimits& limits) {
    if (limits.max_targets == 0 || limits.max_probes_per_sec == 0 || limits.per_probe_timeout_ms == 0 ||
        limits.max_duration_ms == 0) {
        return "invalid_limits";
    }
    if (targets.empty()) return "empty_targets";
    if (targets.size() > limits.max_targets) return "too_many_targets";
    std::set<std::string> seen;
    for (const Endpoint& target : targets) {
        if (!endpoint_valid(target)) return "invalid_endpoint";
        if (!seen.insert(endpoint_key(target)).second) return "duplicate_endpoint";
    }
    return {};
}

ScanResult BoundedScanner::scan(const std::vector<Endpoint>& targets, const ScanLimits& limits,
                                std::stop_token stop) {
    ScanResult result;
    if (std::string error = validate(targets, limits); !error.empty()) {
        result.status = ScanStatus::invalid_request;
        result.error_code = std::move(error);
        return result;
    }

    const std::uint64_t start_ms = clock_.now_ms();
    const std::uint64_t deadline_ms = saturating_add(start_ms, limits.max_duration_ms);
    // Khoảng cách tối thiểu giữa hai lần bắt đầu probe: (r-1)*I + I >= 1000 ms nên không
    // bao giờ có quá r probe trong bất kỳ cửa sổ 1 s nào.
    const std::uint64_t interval_ms =
        (std::uint64_t{1000} + limits.max_probes_per_sec - 1U) / limits.max_probes_per_sec;
    std::uint64_t last_start_ms = start_ms;
    result.status = ScanStatus::completed;
    result.endpoints.reserve(targets.size());

    for (std::size_t index = 0; index < targets.size(); ++index) {
        if (stop.stop_requested()) {
            result.status = ScanStatus::cancelled;
            break;
        }
        if (index > 0) {
            const std::uint64_t next_ms = saturating_add(last_start_ms, interval_ms);
            if (next_ms >= deadline_ms) {
                result.status = ScanStatus::duration_exceeded;
                break;
            }
            if (!clock_.wait_until_ms(next_ms, stop)) {
                result.status = ScanStatus::cancelled;
                break;
            }
        }
        const std::uint64_t now_ms = clock_.now_ms();
        if (stop.stop_requested()) {
            result.status = ScanStatus::cancelled;
            break;
        }
        if (now_ms >= deadline_ms) {
            result.status = ScanStatus::duration_exceeded;
            break;
        }
        const auto remaining_ms = deadline_ms - now_ms;
        const std::uint32_t timeout_ms = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(limits.per_probe_timeout_ms, remaining_ms));
        last_start_ms = now_ms;

        ProbeResult probe = backend_.probe(targets[index], timeout_ms, stop);
        // B5: hủy đúng lúc probe (kể cả probe cuối cùng) phải báo cancelled, không bao giờ completed.
        if (stop.stop_requested() || probe.error_code == "cancelled") {
            result.status = ScanStatus::cancelled;
            break;
        }
        // Đo thêm bằng đồng hồ của scanner để không tin hoàn toàn rtt do backend tự báo.
        const std::uint64_t after_ms = clock_.now_ms();
        const std::uint64_t measured_ms = after_ms >= now_ms ? after_ms - now_ms : 0;
        const std::uint64_t effective_rtt_ms = std::max<std::uint64_t>(probe.rtt_ms, measured_ms);
        DiscoveredEndpoint found{.endpoint = targets[index],
                                 .reachable = probe.reachable,
                                 .model_hint = std::move(probe.model_hint),
                                 .firmware_hint = std::move(probe.firmware_hint),
                                 .rtt_ms = probe.rtt_ms,
                                 .error_code = std::move(probe.error_code)};
        if (found.reachable && effective_rtt_ms > timeout_ms) {
            // Phản hồi trễ quá hạn không được tính là tìm thấy.
            found.reachable = false;
            found.error_code = "probe_timeout";
            found.rtt_ms = static_cast<std::uint32_t>(std::min<std::uint64_t>(effective_rtt_ms, UINT32_MAX));
        }
        if (!found.reachable && found.error_code.empty()) found.error_code = "unreachable";
        if (found.reachable) {
            found.error_code.clear();
            ++result.found_count;
        }
        ++result.probed_count;
        result.endpoints.push_back(std::move(found));
    }

    const std::uint64_t end_ms = clock_.now_ms();
    result.elapsed_ms = end_ms >= start_ms ? end_ms - start_ms : 0;
    return result;
}

}  // namespace sbk::edge::commissioning
