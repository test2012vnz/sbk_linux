#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::time {
inline constexpr std::int64_t utc_min_ms = 946684800000LL, utc_max_ms = 4102444800000LL;
enum class State { unavailable = 1, unsynchronized, acquiring, synchronized, holdover, rtc, discontinuous };
struct Policy {
    std::int64_t source_max_age_ms{300000}, holdover_ms{300000}, stable_ms{2000}, jump_ms{250},
        suspend_ms{5}, max_error_ms{1000}, rtc_tolerance_ms{2000}, rtc_boot_valid_ms{300000};
    bool trust_rtc{};
};
[[nodiscard]] bool valid_policy(const Policy&) noexcept;
struct Tracking {
    std::int64_t reference_utc_ms{};
    std::uint32_t stratum{};
    double error_ms{}, skew_ppm{};
    bool synchronized{}, external{};
};
[[nodiscard]] std::optional<Tracking> parse_chrony_tracking(std::string_view) noexcept;
struct Observation {
    std::int64_t monotonic_ms{}, boottime_ms{}, utc_ms{};
    bool clock_ok{}, kernel_synchronized{}, rtc_voltage_ok{};
    std::optional<std::int64_t> rtc_utc_ms;
    std::optional<Tracking> ntp;
};
struct Snapshot {
    std::string epoch;
    std::uint64_t generation{}, sequence{};
    State state{State::unavailable};
    std::int64_t sampled_ms{}, valid_until_ms{};
    std::optional<std::int64_t> utc_ms;
    bool valid{}, rtc_readable{}, rtc_voltage_ok{}, ntp_reachable{};
};
[[nodiscard]] std::string_view state_name(State) noexcept;
[[nodiscard]] std::string encode_snapshot(const Snapshot&);
[[nodiscard]] std::optional<Snapshot> decode_snapshot(std::string_view) noexcept;
[[nodiscard]] std::optional<std::uint64_t> project_utc(const Snapshot&, std::int64_t now_ms) noexcept;
class Coordinator final {
public:
    Coordinator(Policy, std::string epoch);
    [[nodiscard]] Snapshot observe(const Observation&);
private:
    Policy policy_;
    Snapshot current_;
    std::optional<Observation> previous_;
    std::optional<std::int64_t> trusted_boot_, reference_utc_, acquire_boot_, rtc_boot_;
    double trusted_error_ms_{}, trusted_skew_ppm_{};
    State acquire_source_{State::unavailable};
};
}  // namespace sbk::edge::time
