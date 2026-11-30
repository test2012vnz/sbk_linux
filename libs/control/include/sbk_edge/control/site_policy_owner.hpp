#pragma once

#include <sbk_edge/control/grid_limit_owner.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>

namespace sbk::edge::control {

inline constexpr auto external_site_target_ttl = std::chrono::seconds(180);

enum class SitePolicyMode { no_limit, fixed_watts, percent, export_limit, evn_export_limit, external_slave };
enum class SitePolicyAction { no_limit, fixed_watts, percent, export_limit, external_slave,
    external_legacy_pv, external_pair, external_pv, external_pcs };

struct SitePolicyChange {
    std::uint64_t expected_revision{};
    SitePolicyAction action{};
    std::uint32_t pv_w_or_percent_milli{};
    std::int32_t pcs_w{};
};

struct ExternalSiteTarget {
    CommandLease lease;
    CommandArbiter::TimePoint deadline;
    std::optional<std::uint32_t> pv_ceiling_w;  // Absent leaves PV unconstrained.
    std::optional<std::int32_t> pcs_target_w;   // Positive is discharge.
    auto operator<=>(const ExternalSiteTarget&) const = default;
};

struct SitePowerPolicy {
    GridLimitState grid;  // Its revision covers all site policy modes.
    SitePolicyMode mode{SitePolicyMode::no_limit};
    std::uint32_t fixed_pv_w{};
    std::uint32_t pv_percent_milli{};
    std::optional<ExternalSiteTarget> external;
    auto operator<=>(const SitePowerPolicy&) const = default;
};

struct SitePolicyContext {
    GridLimitContext grid;
    std::optional<std::uint32_t> controllable_pv_w;
    std::optional<PowerPermission> pcs_permission;
};

struct SitePolicyDispatch {
    PowerIntent intent;
    SitePowerPolicy proposed;
    auto operator<=>(const SitePolicyDispatch&) const = default;
};

using SiteChange = std::variant<GridLimitChange, SitePolicyChange>;

// A single serial Runtime owner for the site's grid, PV and PCS policy.
// A commit changes policy only. Each actuator still has its own verified dispatch path.
class SitePolicyOwner final {
public:
    using TimePoint = CommandArbiter::TimePoint;
    using Duration = CommandArbiter::Duration;

    SitePolicyOwner(CommandTarget, Duration command_ttl, CommandPriorities, GridLimitState initial) noexcept;
    [[nodiscard]] const SitePowerPolicy& state() const noexcept { return state_; }
    [[nodiscard]] bool activate(CommandLease) noexcept;
    [[nodiscard]] bool revoke(CommandLease) noexcept;
    [[nodiscard]] bool replace_target(CommandTarget) noexcept;
    // Clears both external channels together on expiry, authority loss or invalid feedback.
    [[nodiscard]] bool refresh(TimePoint now, SitePolicyContext) noexcept;
    [[nodiscard]] CommandAdmission submit(CommandLease, std::uint64_t id, SiteChange, TimePoint deadline,
        TimePoint now, SitePolicyContext) noexcept;
    [[nodiscard]] std::optional<SitePolicyDispatch> claim(TimePoint now, SitePolicyContext) noexcept;
    [[nodiscard]] DispatchCompletion commit(const SitePolicyDispatch&, TimePoint now, SitePolicyContext) noexcept;

private:
    struct Staged {
        SiteChange change;
        SitePolicyDispatch dispatch;
        TimePoint received_at;
    };

    void clear_external() noexcept;
    [[nodiscard]] std::optional<SitePowerPolicy> propose(const SiteChange&, CommandLease, TimePoint received_at,
        SitePolicyContext) const noexcept;
    [[nodiscard]] bool update_time(TimePoint now, SitePolicyContext) noexcept;

    CommandArbiter arbiter_;
    const CommandPriorities priorities_;
    SitePowerPolicy state_;
    TimePoint last_check_at_{};
    std::optional<Staged> waiting_, claimed_;
};

}  // namespace sbk::edge::control
