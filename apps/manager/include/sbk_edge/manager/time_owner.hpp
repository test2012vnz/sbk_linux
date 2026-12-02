#pragma once
#include <sbk_edge/manager/config_catalog.hpp>
#include <sbk_edge/manager/time_policy_store.hpp>
#include <sbk_edge/time/time_service.hpp>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace sbk::edge::manager::development {
enum class TimePolicyPhase { raw, starting, ready, pending_restart, unavailable, failed, stopped };
struct TimePolicyStatus {
    bool managed{};
    TimePolicyPhase phase{TimePolicyPhase::starting};
    OwnerId instance{};
    std::optional<storage::ConfigVersion> persisted_version, applied_version;
    std::string applied_sha256;
    storage::StoreOutcome storage_outcome{storage::StoreOutcome::not_initialized};
};
struct TimePolicyBootstrap {
    std::string bytes;
    TimePolicyEnrollment enrollment;
    // Deferred bounded read only for an explicitly enrolled empty store.
    std::filesystem::path seed_file{};
};
using TimeObservationSource = std::function<time::Observation()>;
using TimeObservationFactory = std::function<TimeObservationSource(const config::TimePolicySettings&)>;
struct ManagedTimeOptions {
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::unique_ptr<TimePolicyStore> repository;
    std::string expected_store_id, expected_config_epoch;
    std::optional<TimePolicyBootstrap> bootstrap;
    std::shared_ptr<const AdmissionLease> startup_admission;
    // Explicit lab test seam. Production always uses the Linux adapter.
    TimeObservationFactory observation_factory;
};
struct TimeRequestContext {
    std::chrono::steady_clock::time_point deadline;
    std::stop_token stop;
    std::shared_ptr<const AdmissionLease> admission;
};
enum class TimePolicyOutcome { accepted, loaded, saved, no_change, busy, stopped, expired, cancelled,
    denied, invalid, unsupported, unavailable, conflict, indeterminate, capacity, exhausted, failed };
struct TimePolicyReply {
    TimePolicyOutcome outcome{TimePolicyOutcome::unavailable};
    storage::StoreOutcome storage_outcome{storage::StoreOutcome::not_initialized};
    std::optional<storage::ConfigVersion> operation_version;
    std::shared_ptr<const ConfigCatalogSample> catalog;
};
struct TimeSubmission {
    TimePolicyOutcome outcome{TimePolicyOutcome::unavailable};
    std::future<TimePolicyReply> completion;
};
// One time/storage worker. Controller start/stop, concurrent bounded submissions;
// consumers read immutable views. Persisted policy applies only at new startup.
class TimeOwner final {
public:
    using Clock = std::chrono::steady_clock;
    TimeOwner(const std::filesystem::path&, const domain::HardwareProfile&);
    explicit TimeOwner(ManagedTimeOptions);
    ~TimeOwner();
    TimeOwner(const TimeOwner&) = delete;
    TimeOwner& operator=(const TimeOwner&) = delete;
    void start();
    void stop() noexcept;
    [[nodiscard]] std::shared_ptr<const time::Snapshot> view() const noexcept;
    [[nodiscard]] std::shared_ptr<const TimePolicyStatus> policy_status() const noexcept;
    bool fixture_command(std::string_view);
    [[nodiscard]] TimeSubmission save(std::string_view bytes, const storage::ConfigVersion& expected,
        std::string_view operation_id, const storage::ChangeContext&, TimeRequestContext);
    [[nodiscard]] TimeSubmission reconcile(TimeRequestContext);
    [[nodiscard]] TimeSubmission inspect_storage(TimeRequestContext, std::optional<storage::ConfigVersion> expected = {}, bool storage_inventory = false);
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::manager::development
