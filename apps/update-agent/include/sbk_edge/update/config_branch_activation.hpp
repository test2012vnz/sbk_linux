#pragma once
#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/backend.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <algorithm>
#include <stop_token>

namespace sbk::edge::update {
enum class BranchActivationError {none,invalid,unavailable,denied,conflict,expired,clock,cancelled,capacity,metadata};
struct PreparedBranchClockState;
class PreparedBranchClient;
class PreparedBranchObservation final {
public:
    [[nodiscard]] const ipc::manager_config::BranchReply& reply() const noexcept {return reply_;}
    [[nodiscard]] const ipc::Uuid& boot() const noexcept {return boot_;}
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool provenance_live() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ns() const noexcept {return until_ns_;}
private:
    friend class PreparedBranchClient;
    PreparedBranchObservation(ipc::manager_config::BranchReply,ipc::Uuid,std::int64_t,
        std::shared_ptr<PreparedBranchClockState>,std::uint64_t);
    const ipc::manager_config::BranchReply reply_;
    const ipc::Uuid boot_;
    const std::int64_t until_ns_;
    const std::shared_ptr<PreparedBranchClockState> state_;
    const std::uint64_t sequence_;
};
struct PreparedBranchCapture {
    BranchActivationError error{BranchActivationError::unavailable};
    std::shared_ptr<const PreparedBranchObservation> observation{};
    std::string_view stage{};
};
// One serial caller, actual negotiated Manager transport; query-only. Observed
// bytes never become Root install/readers/maintenance authority. Capture/check
// may perform I/O; observation.valid is a bounded in-memory expiry check only.
class PreparedBranchClient final {
public:
    explicit PreparedBranchClient(ipc::manager_config::ClientOptions);
    ~PreparedBranchClient();
    [[nodiscard]] PreparedBranchCapture capture(const storage::ConfigBranchForkPlan&,
        std::chrono::steady_clock::time_point,std::stop_token={}) noexcept;
    [[nodiscard]] BranchActivationError check(const PreparedBranchObservation&) noexcept;
    void stop() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class SourceMaintenanceClient;
class SourceMaintenanceObservation final {
public:
    [[nodiscard]] const ipc::manager_config::BranchReply& reply() const noexcept {return reply_;}
    [[nodiscard]] const ipc::Uuid& boot() const noexcept {return boot_;}
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool provenance_live() const noexcept;
    [[nodiscard]] std::int64_t valid_until_ns() const noexcept {return until_ns_;}
private:
    friend class SourceMaintenanceClient;
    SourceMaintenanceObservation(ipc::manager_config::BranchReply,ipc::Uuid,std::int64_t,
        std::shared_ptr<PreparedBranchClockState>,std::uint64_t);
    const ipc::manager_config::BranchReply reply_;
    const ipc::Uuid boot_;
    const std::int64_t until_ns_;
    const std::shared_ptr<PreparedBranchClockState> state_;
    const std::uint64_t sequence_;
};
struct SourceMaintenanceCapture {
    BranchActivationError error{BranchActivationError::unavailable};
    std::shared_ptr<const SourceMaintenanceObservation> observation{};
    std::string_view stage{};
};
// Serial Root orchestration and proof queries share one authenticated session.
// Every call/capture invalidates old observations; call returns DTOs only.
class SourceMaintenanceClient final {
public:
    explicit SourceMaintenanceClient(ipc::manager_config::ClientOptions);
    ~SourceMaintenanceClient();
    [[nodiscard]] ipc::Result<ipc::manager_config::Message> call(ipc::manager_config::BranchRequest,
        std::chrono::steady_clock::time_point,std::stop_token={}) noexcept;
    [[nodiscard]] SourceMaintenanceCapture capture(const storage::ConfigBranchForkPlan&,
        std::chrono::steady_clock::time_point,std::stop_token={}) noexcept;
    [[nodiscard]] BranchActivationError check(const SourceMaintenanceObservation&) noexcept;
    // Actual re-query without extending the original proof/permit deadline.
    [[nodiscard]] BranchActivationError recheck(const SourceMaintenanceObservation&,const storage::ConfigBranchForkPlan&,
        std::chrono::steady_clock::time_point,std::stop_token={}) noexcept;
    void stop() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Root-owned DTO derived from durable installed/activation records. This value
// alone is not provenance; the mandatory lease binds actual native evidence.
struct ConfigBranchActivationBinding {
    std::string boot,source_slot,target_slot,operation,job,release_sha256;
    std::uint64_t generation{};
    std::string install_intent_sha256,install_receipt_sha256,activation_intent_sha256;
    std::string installation_operation{}; // Stable install identity, distinct from activation attempt.
    bool operator==(const ConfigBranchActivationBinding&) const=default;
};
class ConfigBranchActivationLease {
public:
    virtual ~ConfigBranchActivationLease()=default;
    // Trusted Root provider must hold source maintenance, actual retained
    // readers, reset fence and whole-job reservations. Bounded, no I/O/reentry.
    // permits binds stable scope; Gate separately checks reply freshness at
    // admission/final grant. Metadata work may outlive the original reply age.
    [[nodiscard]] virtual bool valid() const noexcept {return false;}
    [[nodiscard]] virtual bool permits(const ConfigBranchActivationBinding&,
        const storage::ConfigBranchForkPlan&,const PreparedBranchObservation&,const SourceMaintenanceObservation&) const noexcept {return false;}
};
class ConfigBranchActivationGate;
class ConfigBranchActivationPermit final {
public:
    [[nodiscard]] const ConfigBranchActivationBinding& binding() const noexcept {return binding_;}
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::int64_t deadline_ms() const noexcept {return std::min({window_.deadline_ms,observation_->valid_until_ns()/1'000'000,
        source_->valid_until_ns()/1'000'000});}
private:
    friend class ConfigBranchActivationGate;
    ConfigBranchActivationPermit(ConfigBranchActivationBinding,std::shared_ptr<const storage::ConfigBranchForkPlan>,
        std::shared_ptr<const ConfigBranchActivationLease>,std::shared_ptr<const PreparedBranchObservation>,
        std::shared_ptr<const SourceMaintenanceObservation>,
        std::shared_ptr<const storage::ConfigInstallContext>,std::shared_ptr<const storage::ConfigBranchSelectionDocument>,UpdateWindow);
    const ConfigBranchActivationBinding binding_;
    const std::shared_ptr<const storage::ConfigBranchForkPlan> plan_;
    const std::shared_ptr<const ConfigBranchActivationLease> lease_;
    const std::shared_ptr<const PreparedBranchObservation> observation_;
    const std::shared_ptr<const SourceMaintenanceObservation> source_;
    const std::shared_ptr<const storage::ConfigInstallContext> context_;
    const std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection_;
    const UpdateWindow window_; // Clock source outlives the permit.
};
struct ConfigBranchActivationResult {
    BranchActivationError error{BranchActivationError::unavailable};
    storage::StoreOutcome metadata_outcome{storage::StoreOutcome::not_committed};
    std::shared_ptr<const ConfigBranchActivationPermit> permit{};
};
// Trusted serial Root coordinator; dependencies outlive it. No default lease or
// production issuer. prepare publishes before activation; check runs immediately
// before the separate NOR grant. Neither method performs a boot/NOR effect.
class ConfigBranchActivationGate final {
public:
    ConfigBranchActivationGate(RootConfigPublisher&,PreparedBranchClient&,SourceMaintenanceClient&,storage::ConfigBranchForkPlan,
        std::shared_ptr<const ConfigBranchActivationLease>);
    [[nodiscard]] ConfigBranchActivationResult prepare(const ConfigBranchActivationBinding&,const UpdateWindow&) noexcept;
    [[nodiscard]] BranchActivationError check(const ConfigBranchActivationPermit&,const UpdateWindow&) noexcept;
private:
    RootConfigPublisher& publisher_;
    PreparedBranchClient& client_;
    SourceMaintenanceClient& source_client_;
    const std::shared_ptr<const storage::ConfigBranchForkPlan> plan_;
    const std::shared_ptr<const ConfigBranchActivationLease> lease_;
};
} // namespace sbk::edge::update
