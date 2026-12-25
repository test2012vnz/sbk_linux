#pragma once
#include <sbk_edge/config/time_config.hpp>
#include <sbk_edge/domain/hardware_registry.hpp>
#include <sbk_edge/storage/config_catalog.hpp>
#include <sbk_edge/storage/storage_inventory.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sbk::edge::manager {
inline constexpr std::string_view time_policy_binding = "time-policy-v1";
// Metadata budgets are fixed for this format. Trusted composition may lower
// payload/generation/retention/operation-count/quota/free-floor only.
[[nodiscard]] storage::StoreLimits time_policy_store_limits() noexcept;
struct TimePolicyEnrollment {
    std::string store_id, config_epoch, operation_id;
    storage::ChangeContext context;
};
// Persisted only: no applied receipt, fresh capture, physical pin or OTA grant.
struct StoredTimePolicy {
    const storage::ConfigCatalogMetadata metadata;
    const std::shared_ptr<const config::TimePolicyDocument> document;
};
struct TimePolicyStoreResult {
    storage::StoreOutcome outcome{storage::StoreOutcome::recovery_required};
    platform::FileError file_error{platform::FileError::none};
    // May name a historical idempotent receipt; current always names actual state.
    std::optional<storage::ConfigVersion> operation_version;
    std::shared_ptr<const StoredTimePolicy> current;
    config::TimePolicyError policy_error{config::TimePolicyError::none};
};
// Single serial caller. Open first; enrollment is explicit, never a legacy-file
// fallback. Save may reclaim generations after checking their references.
class TimePolicyStore final {
public:
    TimePolicyStore(std::unique_ptr<platform::DurableFiles>, std::shared_ptr<const domain::HardwareProfile>,
        storage::StoreLimits = time_policy_store_limits(), std::unique_ptr<storage::GenerationIdSource> = {});
    ~TimePolicyStore();
    TimePolicyStore(const TimePolicyStore&) = delete;
    TimePolicyStore& operator=(const TimePolicyStore&) = delete;
    [[nodiscard]] TimePolicyStoreResult open(storage::FileOperation = {}) noexcept;
    [[nodiscard]] TimePolicyStoreResult reconcile(storage::FileOperation = {}) noexcept;
    [[nodiscard]] TimePolicyStoreResult enroll(std::string_view bytes, const TimePolicyEnrollment&, storage::FileOperation = {}) noexcept;
    [[nodiscard]] TimePolicyStoreResult save(std::string_view bytes, const storage::ConfigVersion& expected,
        std::string_view operation_id, const storage::ChangeContext&, storage::FileOperation = {},
        const storage::ConfigVersion* applied = nullptr) noexcept;
    // Last verified point-in-time state; this getter does not perform I/O/progress.
    [[nodiscard]] std::shared_ptr<const StoredTimePolicy> current() const noexcept;
    [[nodiscard]] storage::ConfigInventoryResult inspect_storage(const storage::ConfigVersion&, storage::FileOperation = {}) noexcept;
private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace sbk::edge::manager
