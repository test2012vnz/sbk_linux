#pragma once
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::ipc::development {
template<class Bytes> std::string health_identity(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string output;
    output.reserve(bytes.size() * 2);
    for (const auto byte : bytes) { output.push_back(digits[byte >> 4U]); output.push_back(digits[byte & 15U]); }
    return output;
}
inline nlohmann::json health_report(std::string_view component, std::uint64_t& sequence,
    std::string generation, nlohmann::json checks, nlohmann::json scope = nlohmann::json::object()) {
    if (sequence == std::numeric_limits<std::uint64_t>::max()) { throw std::runtime_error("health_sequence_exhausted"); }
    const auto sampled = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return {{"event", "service_health"}, {"version", 1}, {"component", component}, {"sequence", ++sequence},
            {"sampled_ms", sampled}, {"generation", std::move(generation)}, {"checks", std::move(checks)}, {"scope", std::move(scope)}};
}
}  // namespace sbk::edge::ipc::development
