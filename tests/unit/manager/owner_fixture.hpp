#pragma once
#include <sbk_edge/manager/config_owner.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include "support/durable_test_support.hpp"
#include <nlohmann/json.hpp>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <thread>

namespace owner_test {
using namespace sbk::edge;
using namespace sbk::edge::manager;
using namespace std::chrono_literals;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
inline OwnerId id(unsigned value) { return *parse_owner_id(file_test::identifier(value)); }
inline AuthContext admin() { return {id(201)}; }
inline AuthContext factory() { return {id(202)}; }
inline AuthContext operator_two() { return {id(203)}; }
inline AuthContext peer(Participant part) { return {id(part == Participant::site ? 204 : 205)}; }
class Permit final : public AdmissionLease { public: bool valid() const noexcept override { return true; } };
// Explicit lab policy; not linked into the owner library or production runtime.
class LabAuthority final : public OwnerAuthority {
public:
    std::atomic<bool> allow_save{true};
    std::atomic<bool> compatible{true};
    std::atomic<bool> network_v2_compatible{};
    std::atomic<bool> network_recovery_allowed{};
    std::atomic<bool> confirm_allowed{};
    std::atomic<bool> audit_admin{true};
    std::atomic<bool> allow_reset{true};
    std::shared_ptr<const BranchPreparationLease> branch_lease{}; // Explicit lab proof only.
    std::function<void(const AuthorizationScope&)> observe;
    std::optional<Authorization> authorize(const AuthContext& auth, const AuthorizationScope& scope) const override {
        if (observe) { observe(scope); }
        if (auth.session == admin().session || auth.session == operator_two().session) {
            if (scope.action == OwnerAction::save && !allow_save.load()) { return {}; }
            if (scope.action == OwnerAction::factory_reset && !allow_reset.load()) { return {}; }
            return Authorization{file_test::identifier(auth.session == admin().session ? 10 : 20), storage::ChangeSource::local_cli,
                permit_, auth.session == admin().session && audit_admin.load(), compatible.load(),
                confirm_allowed.load() && scope.evidence.size() == 2 &&
                std::all_of(scope.evidence.begin(), scope.evidence.end(), [](const auto& e) { return e.phase == ApplyPhase::applied; }),
                network_v2_compatible.load(), network_recovery_allowed.load(),branch_lease};
        }
        if (auth.session == factory().session && (scope.action == OwnerAction::provision || scope.action == OwnerAction::read_view || scope.action == OwnerAction::query_operation)) {
            return Authorization{file_test::identifier(11), storage::ChangeSource::provisioner, permit_, false, compatible.load(),
                false, network_v2_compatible.load()};
        }
        if (scope.action == OwnerAction::take_apply || scope.action == OwnerAction::receive_receipt) {
            for (const auto part : {Participant::site, Participant::network}) {
                if (scope.participant == part && auth.session == peer(part).session) {
                    return Authorization{file_test::identifier(part == Participant::site ? 30 : 31), storage::ChangeSource::service, permit_, false, false, false};
                }
            }
        }
        return {};
    }
private:
    const std::shared_ptr<const AdmissionLease> permit_ = std::make_shared<Permit>();
};
class CounterIds final : public OwnerIdentitySource {
public:
    explicit CounterIds(std::shared_ptr<std::atomic<unsigned>> counter) : counter_(std::move(counter)) {}
    std::optional<OwnerId> next() override { return id(counter_->fetch_add(1)); }
private:
    std::shared_ptr<std::atomic<unsigned>> counter_;
};
class Gate {
public:
    void block() {
        std::unique_lock lock(mutex_); entered_ = true; cv_.notify_all();
        if (!cv_.wait_for(lock, 5s, [&] { return released_; })) { throw std::runtime_error("test gate timed out"); }
    }
    void wait() {
        std::unique_lock lock(mutex_);
        if (!cv_.wait_for(lock, 5s, [&] { return entered_; })) { throw std::runtime_error("test boundary not reached"); }
    }
    void release() { std::lock_guard lock(mutex_); released_ = true; cv_.notify_all(); }
    ~Gate() { release(); }
private:
    std::mutex mutex_; std::condition_variable cv_; bool entered_{}; bool released_{};
};
class Harness {
public:
    explicit Harness(std::filesystem::path external = {}, std::filesystem::path fixtures =
        std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/config/site",
        config::HardwareCapacityProfile capacity = config::HardwareCapacityProfile::standard)
        : scratch(external.empty() ? std::optional<file_test::TempRoot>(std::in_place) : std::nullopt),
          root(scratch ? scratch->path : std::move(external)) {
        auto loaded = config::HardwareConfigLoader{capacity}.load_profile_text(file_test::get(fixtures / "lab-2eth.hardware.json"));
        if (!loaded.valid()) { throw std::runtime_error("hardware fixture failed"); }
        hardware = std::move(loaded.profile);
        site = Json::parse(file_test::get(fixtures / "site.json"));
        network = Json::parse(file_test::get(fixtures / "network-2eth.json"));
    }
    ~Harness() { stop(); }
    void make_owner(std::unique_ptr<storage::FileConfigStore> store = {}, std::string binding = "local",
        std::shared_ptr<const OwnerAuthority> owner_authority = {},
        std::shared_ptr<OwnerCompletionObserver> completion_observer = {}) {
        if (!store) {
            store = std::make_unique<storage::FileConfigStore>(std::make_unique<file_test::FaultFiles>(file_test::files(root), faults));
        }
        std::unique_ptr<OwnerIdentitySource> source;
        if (!real_identities) { source = std::make_unique<CounterIds>(ids); }
        owner = std::make_shared<ConfigOwner>(std::move(store), hardware, owner_authority ? std::move(owner_authority) : authority, resources,
            OwnerOptions{std::move(binding), reset_environment, allow_network_v2_lab,branches,
                std::move(completion_observer), cow_wan_write}, std::move(source));
    }
    void start() {
        if (!owner) { make_owner(); }
        if (owner->start() != OwnerOutcome::accepted) { throw std::runtime_error("owner start rejected"); }
        const auto deadline = Clock::now() + 5s;
        while (owner->diagnostics().lifecycle == OwnerLifecycle::starting && Clock::now() < deadline) { std::this_thread::sleep_for(1ms); }
        if (owner->diagnostics().lifecycle != OwnerLifecycle::running) { throw std::runtime_error("owner start failed"); }
    }
    void stop() {
        if (owner) { owner->request_stop(); (void)owner->wait_stopped(Clock::now() + 6s); owner.reset(); }
    }
    OwnerRequest request(OwnerAction action, unsigned operation, AuthContext auth = admin()) const {
        OwnerRequest r; r.action = action; r.auth = auth; r.operation_id = id(operation); r.trace_id = id(operation + 10000); return r;
    }
    OwnerResult wait(Submission submission) const {
        if (submission.outcome != OwnerOutcome::accepted || !submission.handle.wait_until(Clock::now() + 6s)) { throw std::runtime_error("request not completed"); }
        return *submission.handle.result();
    }
    OwnerResult call(OwnerRequest r) { return wait(owner->submit(r)); }
    Submission save_async(std::string name, const storage::ConfigVersion& expected, unsigned operation, AuthContext auth = admin()) {
        auto desired = site; desired["display_name"] = std::move(name);
        const auto a = desired.dump(); const auto b = network.dump();
        const std::array docs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
        auto r = request(OwnerAction::save, operation, auth); r.expected = &expected; r.documents = docs; return owner->submit(r);
    }
    OwnerResult provision(unsigned operation = 3) {
        const auto a = site.dump(); const auto b = network.dump();
        const std::array docs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
        auto r = request(OwnerAction::provision, operation, factory()); r.documents = docs; return call(r);
    }
    ViewResult view() const { return owner->acquire_view(admin()); }
    storage::ConfigVersion version() const {
        auto v = view();
        if (!v.lease || !v.lease.view().version()) { throw std::runtime_error("view missing"); }
        return *v.lease.view().version();
    }
    OwnerStatus status() const { auto v = view(); if (!v.lease) { throw std::runtime_error("view unavailable"); } return v.lease.view().status(); }
    void settle_completions(std::size_t maximum) const {
        const auto deadline = Clock::now() + 3s;
        while (owner->diagnostics().completion_objects > maximum && Clock::now() < deadline) { std::this_thread::sleep_for(1ms); }
    }
    void ready() { start(); if (provision().outcome != OwnerOutcome::saved) { throw std::runtime_error("provision failed"); } }
    storage::FileConfigCandidate validated_candidate() const {
        const auto a = site.dump(); const auto b = network.dump();
        const std::array inputs{config::SiteConfigInput{"site.json", a}, config::SiteConfigInput{"network.json", b}};
        auto valid = config::SiteConfigLoader{}.load(inputs, hardware);
        if (!valid.valid()) { throw std::runtime_error("candidate fixture failed"); }
        storage::FileConfigCandidate candidate{hardware->sha256(), {}};
        for (const auto& d : valid.bundle->documents()) { candidate.files.push_back({d.name, d.schema_id, d.schema_version, d.bytes}); }
        return candidate;
    }
    void sessions(unsigned epoch = 50) {
        for (auto part : {Participant::site, Participant::network}) {
            const ParticipantSession session{part, id(epoch + static_cast<unsigned>(part))};
            auto r = request(OwnerAction::register_session, 80 + static_cast<unsigned>(part)); r.session = &session;
            if (call(r).outcome != OwnerOutcome::accepted) { throw std::runtime_error("session rejected"); }
        }
    }
    OwnerResult apply_start(unsigned operation = 90, Clock::time_point deadline = {}) {
        const auto v = version(); auto r = request(OwnerAction::start_apply, operation); r.expected = &v; r.deadline = deadline; return call(r);
    }
    OwnerResult receipt(const ApplyEnvelope& envelope, std::uint64_t sequence = 1, ReceiptOutcome outcome = ReceiptOutcome::applied) {
        const ApplyReceipt receipt{envelope.manager_instance(), envelope.apply_id(), envelope.version(), envelope.participant(), envelope.session_epoch(), sequence, outcome};
        auto r = request(OwnerAction::receive_receipt, 100 + static_cast<unsigned>(envelope.participant()), peer(envelope.participant())); r.receipt = &receipt; return call(r);
    }
    std::optional<file_test::TempRoot> scratch;
    std::filesystem::path root;
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::shared_ptr<LabAuthority> authority = std::make_shared<LabAuthority>();
    std::shared_ptr<OwnerResources> resources = std::make_shared<OwnerResources>();
    std::shared_ptr<std::atomic<unsigned>> ids = std::make_shared<std::atomic<unsigned>>(1000);
    std::shared_ptr<file_test::FaultControl> faults = std::make_shared<file_test::FaultControl>();
    std::shared_ptr<ConfigOwner> owner;
    Json site; Json network;
    bool real_identities{};
    bool allow_network_v2_lab{};
    std::shared_ptr<const ResetEnvironment> reset_environment;
    std::shared_ptr<ConfigBranchPrepare> branches{};
    std::optional<CowWanWriteAdmission> cow_wan_write;
};
struct BoundaryStop {
    Harness& harness;
    Gate& gate;
    ~BoundaryStop() { gate.release(); harness.stop(); }
};
struct OwnerStop { Harness& harness; ~OwnerStop() { harness.stop(); } };
}
