#pragma once
#include <sbk_edge/update/config_branch_publication.hpp>
#include <sbk_edge/update/root_job_broker.hpp>
#include <sbk_edge/update/backend.hpp>
#include <sbk_edge/ipc/manager_config/client.hpp>
#include <algorithm>
#include <functional>
#include <limits>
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
enum class RootBranchCommandState { not_sent, rejected, indeterminate, observed };
struct RootBranchCommandResult {
    RootBranchCommandState state{RootBranchCommandState::not_sent};
    BranchActivationError error{BranchActivationError::unavailable};
    RootJobBrokerError broker_error{RootJobBrokerError::none};
    std::optional<ipc::manager_config::BranchReply> observation{};
    // The maintenance query supplies the committed registry revision. Prepared
    // record replies intentionally do not carry it in the wire schema.
    std::uint64_t registry_revision{};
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
    // Sends one exact scoped command after Root receives the Manager's
    // attachment acknowledgement. Observes the durable result separately.
    [[nodiscard]] RootBranchCommandResult dispatch(const RootJobBrokerLease&,const UpdateWindow&) noexcept;
    // Read-only resolution for an admitted or interrupted attempt. The
    // observation is diagnostic state and cannot be used as an effect permit.
    [[nodiscard]] RootBranchCommandResult observe(const RootBranchWriteScope&,const UpdateWindow&) noexcept;
    void stop() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Serial Root owner entry. Both reservations belong to this operation and the
// connection comes from trusted supervision. No resubmission on lost ACK.
[[nodiscard]] RootBranchCommandResult execute_root_branch_write(int,RootJobBrokerPeer,RootConfigPublisher&,
    std::shared_ptr<const RootConfigReservation>,std::shared_ptr<RootJobRecordSession>,
    RootBranchWriteScope,RootBranchReaders,SourceMaintenanceClient&,const UpdateWindow&,
    RootBranchPreflight=RootBranchPreflight::none) noexcept;
// Root-owned DTO derived from durable installed/activation records. This value
// alone is not provenance; the mandatory lease binds actual native evidence.
struct ConfigBranchActivationBinding {
    std::string boot,source_slot,target_slot,operation,job,release_sha256;
    std::uint64_t generation{};
    std::string install_intent_sha256,install_receipt_sha256,activation_intent_sha256;
    std::string installation_operation{}; // Stable install identity, distinct from activation attempt.
    bool operator==(const ConfigBranchActivationBinding&) const=default;
};
struct ConfigBranchActivationRecords {
    std::shared_ptr<RootJobRecordSession> session;
    // Actual boot names as resolved from the native slot policy. Metadata
    // binds separately to its stable logical slot IDs.
    std::string source_bootname,target_bootname;
    // Required by the fixed-health actor; holds both exact Root handles.
    std::shared_ptr<const RootJobBrokerLease> broker{};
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
    [[nodiscard]] virtual std::int64_t valid_until_ms() const noexcept {return std::numeric_limits<std::int64_t>::max();}
    // Serial owner only. May recheck pinned native resources with bounded I/O.
    [[nodiscard]] virtual BranchActivationError recheck(const UpdateWindow&) const noexcept {
        return valid()?BranchActivationError::none:BranchActivationError::denied;
    }
};
class ConfigBranchActivationGate;
class ConfigBranchActivationPermit final {
public:
    [[nodiscard]] const ConfigBranchActivationBinding& binding() const noexcept {return binding_;}
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::int64_t deadline_ms() const noexcept {return std::min({window_.deadline_ms,observation_->valid_until_ns()/1'000'000,
        source_->valid_until_ns()/1'000'000,broker_deadline_ms_,lease_->valid_until_ms()});}
private:
    friend class ConfigBranchActivationGate;
    ConfigBranchActivationPermit(ConfigBranchActivationBinding,std::shared_ptr<const storage::ConfigBranchForkPlan>,
        std::shared_ptr<const ConfigBranchActivationLease>,std::shared_ptr<const PreparedBranchObservation>,
        std::shared_ptr<const SourceMaintenanceObservation>,
        std::shared_ptr<const storage::ConfigInstallContext>,std::shared_ptr<const storage::ConfigBranchSelectionDocument>,
        std::shared_ptr<const RootConfigReservation>,std::shared_ptr<RootJobRecordSession>,
        std::shared_ptr<const RootJobBrokerLease>,std::int64_t,UpdateWindow);
    const ConfigBranchActivationBinding binding_;
    const std::shared_ptr<const storage::ConfigBranchForkPlan> plan_;
    const std::shared_ptr<const ConfigBranchActivationLease> lease_;
    const std::shared_ptr<const PreparedBranchObservation> observation_;
    const std::shared_ptr<const SourceMaintenanceObservation> source_;
    const std::shared_ptr<const storage::ConfigInstallContext> context_;
    const std::shared_ptr<const storage::ConfigBranchSelectionDocument> selection_;
    const std::shared_ptr<const RootConfigReservation> reservation_;
    const std::shared_ptr<RootJobRecordSession> records_;
    const std::shared_ptr<const RootJobBrokerLease> broker_;
    const std::int64_t broker_deadline_ms_;
    const UpdateWindow window_; // Clock source outlives the permit.
};
struct ConfigBranchActivationResult {
    BranchActivationError error{BranchActivationError::unavailable};
    storage::StoreOutcome metadata_outcome{storage::StoreOutcome::not_committed};
    std::shared_ptr<const ConfigBranchActivationPermit> permit{};
    std::string_view stage{}; // Static diagnostic label; never contains input data.
};
// Trusted serial Root coordinator; dependencies outlive it. No default lease or
// production issuer. prepare publishes before activation; check runs immediately
// before the separate NOR grant. Neither method performs a boot/NOR effect.
// Optional trusted remeasurement runs once after committed publication, before
// fresh Manager queries. It must return a distinct native lease for the exact
// binding; the original operation/broker deadline is never renewed.
class ConfigBranchActivationGate final {
public:
    ConfigBranchActivationGate(RootConfigPublisher&,PreparedBranchClient&,SourceMaintenanceClient&,storage::ConfigBranchForkPlan,
        std::shared_ptr<const ConfigBranchActivationLease>);
    [[nodiscard]] ConfigBranchActivationResult prepare(const ConfigBranchActivationBinding&,const UpdateWindow&,
        const std::optional<ConfigBranchActivationRecords>& = std::nullopt,
        const std::function<std::shared_ptr<const ConfigBranchActivationLease>()>& remeasure={}) noexcept;
    [[nodiscard]] BranchActivationError check(const ConfigBranchActivationPermit&,const UpdateWindow&,
        std::string_view* stage=nullptr) noexcept;
private:
    RootConfigPublisher& publisher_;
    PreparedBranchClient& client_;
    SourceMaintenanceClient& source_client_;
    const std::shared_ptr<const storage::ConfigBranchForkPlan> plan_;
    std::shared_ptr<const ConfigBranchActivationLease> lease_; // Serial coordinator; fresh objects only.
};
} // namespace sbk::edge::update
