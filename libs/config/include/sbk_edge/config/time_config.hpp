#pragma once
#include <sbk_edge/domain/hardware.hpp>
#include <sbk_edge/time/time_service.hpp>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::config {
inline constexpr std::size_t time_policy_max_bytes = 8192;
inline constexpr int time_policy_max_depth = 8;
inline constexpr std::size_t time_policy_max_events = 256;
inline constexpr std::string_view time_policy_schema_id = "sbk.config.time";
inline constexpr std::string_view time_policy_schema_version = "1";
enum class TimeBackend { linux_clock, fixture };
struct TimePolicySettings {
    TimeBackend backend{TimeBackend::linux_clock};
    time::Policy policy;
    std::filesystem::path chronyc{"/usr/bin/chronyc"};
    std::uint16_t monitor_port{323};
    std::int64_t fixture_utc_ms{1788393600000LL};
};
enum class TimePolicyError { none, size_limit, malformed, duplicate_key, complexity, invalid,
    unsupported_version, fixture_forbidden, hash_failed, capacity };
class TimePolicyDocument;
class ProfileHasher;
struct TimePolicyLoadResult {
    std::shared_ptr<const TimePolicyDocument> document;
    TimePolicyError error{TimePolicyError::invalid};
    [[nodiscard]] bool valid() const noexcept { return document && error == TimePolicyError::none; }
};
// Memory-only validation; no file/clock side effects or persisted identity.
[[nodiscard]] TimePolicyLoadResult parse_time_policy(std::string_view, domain::Environment) noexcept;
[[nodiscard]] TimePolicyLoadResult parse_time_policy(std::string_view, domain::Environment, const ProfileHasher&) noexcept;
class TimePolicyDocument final {
public:
    [[nodiscard]] const TimePolicySettings& settings() const noexcept { return settings_; }
    [[nodiscard]] const std::string& bytes() const noexcept { return bytes_; }
    [[nodiscard]] const std::string& sha256() const noexcept { return sha256_; }
private:
    friend TimePolicyLoadResult parse_time_policy(std::string_view, domain::Environment, const ProfileHasher&) noexcept;
    TimePolicyDocument(TimePolicySettings settings, std::string bytes, std::string digest)
        : settings_(std::move(settings)), bytes_(std::move(bytes)), sha256_(std::move(digest)) {}
    const TimePolicySettings settings_;
    const std::string bytes_, sha256_;
};
}  // namespace sbk::edge::config
