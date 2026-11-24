#include <sbk_edge/ipc/time.hpp>
#include "internal.hpp"

#include <limits>

namespace sbk::edge::ipc {
namespace {
bool add(std::int64_t a, std::int64_t b, std::int64_t& output) {
    if ((b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
        (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b)) { return false; }
    output = a + b; return true;
}
}
Result<std::int64_t> seal_age(std::int64_t now_ns, std::int64_t observed_ns) noexcept {
    if (observed_ns < 0 || now_ns < observed_ns) { return detail::fail<std::int64_t>(CodecError::invalid_message); }
    std::int64_t age{};
    if (!add(now_ns - observed_ns, limits::age_guard_ns, age)) { return detail::fail<std::int64_t>(CodecError::resource_limit); }
    return {age, std::nullopt};
}
Result<std::int64_t> effective_age(std::int64_t sealed_age_ns, std::int64_t sampled_ns, std::int64_t now_ns) noexcept {
    if (sealed_age_ns < limits::age_guard_ns || sampled_ns < 0 || now_ns < sampled_ns) {
        return detail::fail<std::int64_t>(CodecError::invalid_message);
    }
    std::int64_t age{};
    if (!add(sealed_age_ns, now_ns - sampled_ns, age) || !add(age, limits::age_guard_ns, age)) {
        return detail::fail<std::int64_t>(CodecError::resource_limit);
    }
    return {age, std::nullopt};
}
std::optional<CodecError> check_deadline(std::int64_t sampled_ns, std::int64_t deadline_ns, std::int64_t now_ns) noexcept {
    if (sampled_ns < 0 || now_ns < sampled_ns || deadline_ns <= sampled_ns ||
        deadline_ns - sampled_ns > limits::max_ttl_ns) { return CodecError::invalid_message; }
    if (now_ns >= deadline_ns) { return CodecError::deadline_expired; }
    return std::nullopt;
}
std::optional<CodecError> ClockGuard::observe(ClockSample sample) noexcept {
    if (discontinuity_) { return CodecError::clock_discontinuity; }
    const auto [before, boot, after] = sample;
    if (before < 0 || boot < 0 || after < before || after - before > limits::bracket_ns) { return CodecError::clock_unavailable; }
    const Interval current{boot - after, boot - before};
    if (!baseline_) { baseline_ = current; return std::nullopt; }
    std::int64_t upper{}, lower{};
    if (!add(baseline_->upper, limits::discontinuity_ns, upper) ||
        !add(baseline_->lower, -limits::discontinuity_ns, lower)) { return CodecError::clock_unavailable; }
    if (current.lower > upper || current.upper < lower) { discontinuity_ = true; return CodecError::clock_discontinuity; }
    return std::nullopt;
}
bool resource_usable(const Snapshot& snapshot, const ResourceRecord& resource,
                     std::int64_t sampled_ns, std::int64_t now_ns) noexcept {
    if (!detail::lab_valid(snapshot.provenance) ||
        (snapshot.lifecycle != domain::RuntimeLifecycle::running && snapshot.lifecycle != domain::RuntimeLifecycle::degraded) ||
        resource.availability != domain::Availability::available || resource.health != domain::ResourceHealth::healthy ||
        resource.resolution != domain::ResolutionOutcome::resolved || resource.resolution_reason || resource.status_reason ||
        !resource.last_progress_age_ns || resource.observation_age_ns < snapshot.snapshot_age_ns ||
        *resource.last_progress_age_ns < resource.observation_age_ns || snapshot.snapshot_max_age_ns != limits::snapshot_max_age_ns ||
        snapshot.resource_max_age_ns < limits::min_resource_max_age_ns || snapshot.resource_max_age_ns > limits::max_ttl_ns) { return false; }
    const auto found = std::find_if(snapshot.resources.begin(), snapshot.resources.end(),
        [&resource](const auto& item) { return item.key == resource.key; });
    if (found == snapshot.resources.end() || *found != resource) { return false; }
    const auto snapshot_age = effective_age(snapshot.snapshot_age_ns, sampled_ns, now_ns);
    const auto observation_age = effective_age(resource.observation_age_ns, sampled_ns, now_ns);
    const auto progress_age = effective_age(*resource.last_progress_age_ns, sampled_ns, now_ns);
    return snapshot_age.successful() && observation_age.successful() && progress_age.successful() &&
        *snapshot_age.value <= snapshot.snapshot_max_age_ns && *observation_age.value <= snapshot.resource_max_age_ns &&
        *progress_age.value <= snapshot.resource_max_age_ns;
}
}  // namespace sbk::edge::ipc
