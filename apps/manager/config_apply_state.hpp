#pragma once
#include <sbk_edge/manager/config_apply.hpp>
#include <atomic>

namespace sbk::edge::manager::detail {
[[nodiscard]] std::optional<std::size_t> participant_index(Participant participant) noexcept;
// The adapter owns all writes. ConfigOwner and outstanding envelopes only read.
class ParticipantLifetime final {
public:
    using Time = std::chrono::steady_clock::time_point;
    explicit ParticipantLifetime(Time deadline, bool supports_network_v2 = false) noexcept
        : deadline_(deadline), supports_network_v2_(supports_network_v2) {}
    [[nodiscard]] bool supports_network_v2() const noexcept { return supports_network_v2_; }
    [[nodiscard]] Time deadline() const noexcept { return deadline_.load(); }
    [[nodiscard]] bool valid(Time now) const noexcept { return now < deadline(); }
    void renew(Time deadline) noexcept { deadline_.store(deadline); }
    void invalidate() noexcept { deadline_.store(Time::min()); }
private:
    std::atomic<Time> deadline_;
    const bool supports_network_v2_;
};
[[nodiscard]] bool lifetimes_live(const std::array<std::shared_ptr<const ParticipantLifetime>, 2>&,
                                  ParticipantLifetime::Time now) noexcept;
struct ApplyState {
    std::array<std::optional<OwnerId>, 2> sessions;
    std::array<std::shared_ptr<const ParticipantLifetime>, 2> lifetimes;
    std::array<ParticipantEvidence, 2> evidence{{{Participant::site}, {Participant::network}}};
    ApplyPhase phase{ApplyPhase::unknown};
    ApplyReason reason{ApplyReason::none};
    OwnerId instance{};
    OwnerId id{};
    std::optional<storage::ConfigVersion> target;
    std::chrono::steady_clock::time_point deadline{};
    void reset(ApplyPhase next) noexcept;
    void begin(OwnerId owner, OwnerId apply, const storage::ConfigVersion& version,
               std::chrono::steady_clock::time_point expires);
    bool receive(const ApplyReceipt& receipt, std::chrono::steady_clock::time_point now) noexcept;
    bool expire(std::chrono::steady_clock::time_point now) noexcept;
    [[nodiscard]] bool sessions_live(std::chrono::steady_clock::time_point now) const noexcept;
    void fail(ApplyReason why) noexcept;
};
}
