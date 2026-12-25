#pragma once

#include <sbk_edge/manager/confirmed_observation_mailbox.hpp>
#include <sbk_edge/manager/config_owner.hpp>
#include <sbk_edge/observability/alarm_filter.hpp>

#include <cstdint>
#include <mutex>
#include <optional>

namespace sbk::edge::manager {

// A copy of one immutable Owner view; no config documents or credentials cross
// the handoff. Version is used only to reset debounce at an identity change.
struct ConfigApplyAlarmSample {
    observability::AlarmObservation observation;
    std::optional<storage::ConfigVersion> version;
};

class ConfigApplyAlarmSource final {
public:
    [[nodiscard]] static ConfigApplyAlarmSample capture(const OwnerStatus* status,
        const storage::ConfigVersion* version, bool authoritative, std::int64_t observed_mono_ms,
        std::optional<std::int64_t> trusted_utc_ms);
};

class AlarmSampleMailbox final {
public:
    [[nodiscard]] MailboxOffer try_offer(const ConfigApplyAlarmSample& sample);
    [[nodiscard]] bool try_take(std::optional<ConfigApplyAlarmSample>& sample);
    void close();
    [[nodiscard]] std::uint64_t dropped_events() const;
    [[nodiscard]] bool has_pending() const;

private:
    mutable std::mutex mutex_;
    std::optional<ConfigApplyAlarmSample> pending_;
    std::uint64_t dropped_{};
    bool closed_{};
};

}  // namespace sbk::edge::manager
