#pragma once
#include <sbk_edge/time/time_service.hpp>
#include <filesystem>
#include <utility>

namespace sbk::edge::platform::linux {
struct TimeSourceConfig {
    std::filesystem::path chronyc{"/usr/bin/chronyc"}, rtc;
    std::uint16_t monitor_port{323};
};
// Read-only observer. Never calls clock_settime, adjtimex with modes, RTC_SET_TIME
// or chronyc mutation commands. Invoke only from the dedicated time worker.
class LinuxTimeSource final {
public:
    explicit LinuxTimeSource(TimeSourceConfig value) : config_(std::move(value)) {}
    [[nodiscard]] time::Observation sample() const;
private:
    TimeSourceConfig config_;
};
}  // namespace sbk::edge::platform::linux
