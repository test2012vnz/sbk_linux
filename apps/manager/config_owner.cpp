#include <sbk_edge/manager/config_owner.hpp>
#include "config_apply_state.hpp"
#include "factory_reset_state.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

namespace sbk::edge::manager {
namespace {
using Clock = std::chrono::steady_clock;
using storage::StoreOutcome;
constexpr std::array<std::string_view, 3> site_document_names{"site.json", "network.json", "storage.json"};
constexpr std::array site_document_schema_ids{"sbk.config.site", "sbk.config.network", "sbk.config.storage"};
constexpr std::array site_document_limits{
    config::site_document_max_bytes, config::network_document_max_bytes, config::storage_document_max_bytes};
std::size_t document_index(std::string_view name) {
    return static_cast<std::size_t>(std::ranges::find(site_document_names, name) - site_document_names.begin());
}
constexpr std::size_t mutation_limit = 4;
constexpr std::size_t control_limit = 8;
constexpr std::size_t completion_limit = 16;
constexpr std::size_t view_limit = 8;
constexpr std::size_t candidate_limit = 512U * 1024U;
constexpr auto admission_timeout = std::chrono::seconds(5);
constexpr auto apply_timeout = std::chrono::seconds(30);
constexpr std::size_t reset_candidate_bytes = 128U * 1024U;
constexpr auto reset_poll_interval = std::chrono::milliseconds(20);
bool take(std::atomic<std::size_t>& count, std::size_t maximum) noexcept {
    auto old = count.load();
    while (old < maximum) { if (count.compare_exchange_weak(old, old + 1)) { return true; } }
    return false;
}
bool binding_name(std::string_view name) {
    return !name.empty() && name.size() <= 64 && ((name.front() >= 'a' && name.front() <= 'z') || (name.front() >= '0' && name.front() <= '9')) &&
        std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; });
}
bool version_valid(const storage::ConfigVersion& v) {
    return parse_owner_id(v.store_id) && parse_owner_id(v.config_epoch) && parse_owner_id(v.generation_id) && binding_name(v.binding_id) && v.revision != 0;
}
bool branch_plan_action(OwnerAction action) { return action==OwnerAction::prepare_branch || action==OwnerAction::recover_branch; }
bool maintenance_write(OwnerAction a) { return a==OwnerAction::hold_branch_source||a==OwnerAction::release_branch_source; }
bool plan_payload(OwnerAction a) { return branch_plan_action(a)||maintenance_write(a); }
bool maintenance_action(OwnerAction a) { return maintenance_write(a)||a==OwnerAction::query_branch_maintenance; }
bool mutation(OwnerAction a) {
    return a == OwnerAction::save || a == OwnerAction::provision || a == OwnerAction::upgrade_metadata ||
        a == OwnerAction::reconcile || a == OwnerAction::confirm || a == OwnerAction::factory_reset || a == OwnerAction::recover_network ||
        plan_payload(a) || a == OwnerAction::reconcile_branches;
}
bool covers_protected(const config::NetworkPolicyV2& before, const config::NetworkPolicyV2& after) {
    return std::ranges::all_of(before.protected_destinations, [&](const auto& prefix) {
        return std::ranges::any_of(after.protected_destinations, [&](const auto& guard) {
            const auto mask = guard.prefix_length == 0 ? 0U : UINT32_MAX << (32U - guard.prefix_length);
            return prefix.prefix_length >= guard.prefix_length && (prefix.network & mask) == guard.network;
        });
    });
}
bool grant_valid(const Authorization& a) {
    return a.lease && a.lease->valid() && storage::valid_change_context({a.actor_id, a.source, a.actor_id});
}
bool branch_grant(const Authorization& value) {
    return value.branch_lease && value.branch_lease->valid() && value.branch_lease->registry_write_allowed();
}
bool plan_grant(const Authorization& grant,OwnerAction action,const storage::ConfigBranchForkPlan& plan) {
    return branch_grant(grant)&&grant.branch_lease->permits(plan)&&
        (action!=OwnerAction::hold_branch_source||grant.branch_lease->source_maintenance_allowed(plan))&&
        (action!=OwnerAction::release_branch_source||grant.branch_lease->source_release_allowed(plan));
}
OwnerOutcome outcome(StoreOutcome value) {
    switch (value) {
    case StoreOutcome::loaded: return OwnerOutcome::loaded;
    case StoreOutcome::saved: return OwnerOutcome::saved;
    case StoreOutcome::no_change: return OwnerOutcome::no_change;
    case StoreOutcome::not_initialized: return OwnerOutcome::unavailable;
    case StoreOutcome::not_committed: return OwnerOutcome::not_committed;
    case StoreOutcome::commit_indeterminate: return OwnerOutcome::indeterminate;
    case StoreOutcome::conflict: return OwnerOutcome::conflict;
    case StoreOutcome::invalid_input: return OwnerOutcome::invalid;
    case StoreOutcome::unsupported: return OwnerOutcome::unsupported;
    case StoreOutcome::capacity: return OwnerOutcome::capacity;
    case StoreOutcome::cancelled: return OwnerOutcome::cancelled;
    case StoreOutcome::revision_exhausted: return OwnerOutcome::revision_exhausted;
    case StoreOutcome::io_failed: case StoreOutcome::recovery_required: case StoreOutcome::maintenance: return OwnerOutcome::unavailable;
    }
    return OwnerOutcome::internal_error;
}
class RandomIdentity final : public OwnerIdentitySource {
public:
    std::optional<OwnerId> next() override {
        std::array<unsigned char, 16> bytes{};
        if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) { return {}; }
        OwnerId id{}; constexpr char digits[] = "0123456789abcdef";
        for (std::size_t i = 0; i < bytes.size(); ++i) { id[2*i] = digits[bytes[i] >> 4]; id[2*i+1] = digits[bytes[i] & 15]; }
        return valid_owner_id(id) ? std::optional{id} : std::nullopt;
    }
};
}

struct OwnerResources::State {
    std::atomic<bool> attached{};
    std::atomic<std::size_t> completions{};
    std::atomic<std::size_t> views{};
    std::atomic<std::size_t> apply_reads{};
    std::array<std::atomic<bool>, 4> envelopes{};
};
OwnerResources::OwnerResources() : state_(std::make_shared<State>()) {}
OwnerResources::~OwnerResources() = default;
struct OperationHandle::State {
    explicit State(std::shared_ptr<OwnerResources::State> p) : pool(std::move(p)) {}
    ~State() { pool->completions.fetch_sub(1); }
    std::shared_ptr<OwnerResources::State> pool;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::atomic<bool> done{};
    OwnerResult value;
};
bool OperationHandle::wait_until(Clock::time_point deadline) const {
    if (!state_) { return false; }
    std::unique_lock lock(state_->mutex);
    return state_->changed.wait_until(lock, deadline, [&] { return state_->done.load(); });
}
const OwnerResult* OperationHandle::result() const noexcept {
    return state_ && state_->done.load() ? &state_->value : nullptr;
}
ViewLease::~ViewLease() { if (pool_) { view_.reset(); pool_->views.fetch_sub(1); } }
ViewLease::ViewLease(ViewLease&& other) noexcept : pool_(std::move(other.pool_)), view_(std::move(other.view_)) {}
ViewLease& ViewLease::operator=(ViewLease&& other) noexcept {
    if (this != &other) {
        view_.reset();
        if (pool_) { pool_->views.fetch_sub(1); }
        pool_ = std::move(other.pool_); view_ = std::move(other.view_);
    }
    return *this;
}

struct ConfigOwner::Impl {
    struct Job {
        OwnerAction action{}; AuthContext auth; OwnerId operation{}; OwnerId trace{}; OwnerId actor{}; OwnerId apply_id{};
        storage::ChangeSource source{};
        std::optional<storage::ConfigVersion> expected;
        std::optional<storage::ConfigVersion> recovery_source;
        std::array<std::string, site_document_names.size()> documents;
        bool has_storage{};
        std::optional<ParticipantSession> session;
        std::shared_ptr<const detail::ParticipantLifetime> session_lifetime;
        std::optional<ApplyReceipt> receipt;
        Clock::time_point deadline{}; Clock::time_point apply_deadline{};
        std::size_t bytes{}; bool is_mutation{};
        bool storage_inventory{};
        bool restore_site_storage{};
        std::optional<storage::ConfigBranchForkPlan> branch_plan;
        std::uint64_t branch_registry_revision{};
        std::shared_ptr<OperationHandle::State> completion;
        bool deferred{};
    };
    template<std::size_t Size> struct Queue {
        std::array<std::optional<Job>, Size> data;
        std::size_t head{}; std::size_t count{};
        void push(Job&& job) { data[(head + count) % Size].emplace(std::move(job)); ++count; }
        Job pop() { auto job = std::move(*data[head]); data[head].reset(); head = (head + 1) % Size; --count; return job; }
    };
    std::unique_ptr<storage::FileConfigStore> store;
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::shared_ptr<const OwnerAuthority> authority;
    std::shared_ptr<OwnerResources::State> pool;
    OwnerOptions options;
    std::unique_ptr<OwnerIdentitySource> identities;
    config::SiteConfigLoader loader;
    explicit Impl(bool allow_network_v2_lab)
        : loader(allow_network_v2_lab ? config::NetworkSchemaSupport::v1_and_v2 : config::NetworkSchemaSupport::v1_only) {}
    std::atomic<OwnerLifecycle> lifecycle{OwnerLifecycle::created};
    std::atomic<OwnerOutcome> primary{OwnerOutcome::loaded};
    std::atomic<bool> exited{true};
    std::atomic<bool> stop{};
    std::atomic<std::size_t> reset_requests{};
    std::atomic<bool> reset_fence{};
    std::stop_source cancellation;
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    Queue<mutation_limit> mutations;
    Queue<control_limit> controls;
    std::size_t reservations{}; std::size_t control_credits{}; std::size_t bytes{};
    bool accepting{};
    std::atomic<std::shared_ptr<const OwnerView>> current;
    std::shared_ptr<OwnerView> stopping_view{new OwnerView};
    std::shared_ptr<OwnerView> terminal_view{new OwnerView};
    std::shared_ptr<const storage::FileConfigSnapshot> snapshot;
    std::shared_ptr<const config::ValidatedSiteBundle> bundle;
    std::shared_ptr<const storage::StoreRetentionView> retained;
    OwnerStatus status;
    std::uint64_t catalog_sequence{}; // Worker-owned; reads do not increment store/status revision.
    ConfigCatalogPool catalog_pool;
    detail::ApplyState apply;
    mutable std::mutex outbound_mutex;
    std::array<std::shared_ptr<const ApplyEnvelope>, 2> outbound;
    std::jthread worker;
    struct ResetWork {
        std::optional<Job> job;
        ResetAdmission admission;
        ResetCatalog catalog;
        std::string catalog_digest;
        std::optional<storage::ConfigResetPlan> plan;
        std::array<detail::ResetLivePeer, storage::reset_inventory_limit> live;
        Clock::time_point deadline{};
        bool internal_credit{};
        bool intent_established{};
        OwnerId operation{};
        OwnerId attempt{};
    };
    struct ResetDispositionPending {
        OwnerId operation{};
        std::optional<storage::ConfigVersion> before_intent;
        std::array<std::shared_ptr<const ResetParticipant>, storage::reset_inventory_limit> peers;
    };
    std::unique_ptr<ResetWork> reset_work;
    std::optional<ResetDispositionPending> reset_disposition;
    Clock::time_point reset_next{};
    std::chrono::seconds reset_backoff{1};

    std::optional<Authorization> authorize(const Job& job) const {
        AuthorizationScope scope{job.action, job.expected ? &*job.expected : nullptr, job.apply_id, apply.evidence};
        scope.restore_site_storage = job.restore_site_storage;
        if (job.recovery_source) { scope.recovery_source = &*job.recovery_source; }
        scope.branch_plan=job.branch_plan?&*job.branch_plan:nullptr; scope.branch_operation=job.operation;
        scope.branch_trace=job.trace;
        scope.branch_registry_revision=job.branch_registry_revision;
        if (job.session) { scope.participant = job.session->participant; scope.participant_epoch = job.session->epoch; }
        if (job.receipt) {
            scope.participant = job.receipt->participant; scope.participant_epoch = job.receipt->session_epoch;
            scope.target = &job.receipt->version; scope.apply_id = job.receipt->apply_id;
        }
        auto grant = authority->authorize(job.auth, scope);
        if (!grant || !grant_valid(*grant) || grant->actor_id != id_text(job.actor) || grant->source != job.source ||
            (job.recovery_source && !grant->network_recovery_allowed) ||
            ((plan_payload(job.action) || job.action==OwnerAction::reconcile_branches ||
              (job.action==OwnerAction::factory_reset && options.branches)) && !branch_grant(*grant)) ||
            (job.branch_plan && !plan_grant(*grant,job.action,*job.branch_plan))) { return {}; }
        return grant;
    }
    void clear_outbound() {
        std::lock_guard lock(outbound_mutex);
        for (auto& envelope : outbound) { envelope.reset(); }
    }
    void change_session(std::size_t index, std::optional<OwnerId> epoch,
                        std::shared_ptr<const detail::ParticipantLifetime> lifetime) {
        std::lock_guard lock(outbound_mutex);
        outbound[index].reset();
        apply.sessions[index] = epoch;
        apply.lifetimes[index] = std::move(lifetime);
        if (apply.phase == ApplyPhase::applying || apply.phase == ApplyPhase::applied) {
            apply.fail(ApplyReason::session_changed);
            apply.phase = ApplyPhase::unavailable;
            for (auto& envelope : outbound) { envelope.reset(); }
        }
        apply.evidence[index] = {static_cast<Participant>(index)};
    }
    bool expire_sessions(Clock::time_point now) {
        bool changed_session = false;
        for (std::size_t i = 0; i < apply.lifetimes.size(); ++i) {
            if (apply.lifetimes[i] && !apply.lifetimes[i]->valid(now)) {
                change_session(i, {}, {});
                changed_session = true;
            }
        }
        return changed_session;
    }
    bool reset_blocked() const noexcept { return reset_requests.load() != 0 || reset_fence.load(); }
    bool branch_blocked{}; // Worker-owned; a registry barrier also fences normal writes/apply.
    std::atomic<bool> source_fence{}; // Also read by submit/take_apply; never cleared by timeouts.
    void publish(std::shared_ptr<OwnerView> prepared, bool terminal = false) {
        if (status.revision == std::numeric_limits<std::uint64_t>::max()) { current.store(nullptr); return; }
        ++status.revision; status.lifecycle = lifecycle.load(); status.primary_error = primary.load(); status.worker_exited = terminal || exited.load();
        status.apply_phase = apply.phase; status.apply_reason = apply.reason; status.apply_id = apply.id; status.participants = apply.evidence;
        status.source_maintenance=source_fence.load();
        status.published_at = Clock::now();
        prepared->status_ = status;
        if (!reset_blocked()) { prepared->snapshot_ = snapshot; prepared->bundle_ = bundle; prepared->retention_ = retained; }
        current.store(std::move(prepared));
    }
    bool publication_available() {
        if (status.revision < std::numeric_limits<std::uint64_t>::max() - 2) { return true; }
        primary.store(OwnerOutcome::revision_exhausted); lifecycle.store(OwnerLifecycle::failed); stop.store(true); return false;
    }
    void refresh(const storage::StoreResult& result, std::shared_ptr<const config::ValidatedSiteBundle> candidate = {}, bool bootstrap = false) {
        const bool different = snapshot != result.snapshot;
        const bool new_version = !snapshot || !result.snapshot || snapshot->version != result.snapshot->version;
        snapshot = result.snapshot; retained = store->retention_view();
        if (different) { bundle = result.outcome == StoreOutcome::saved && candidate ? std::move(candidate) : nullptr; }
        if (new_version || bootstrap) { clear_outbound(); apply.reset(bootstrap ? ApplyPhase::unknown : ApplyPhase::pending); }
        if (store->state() != storage::StoreState::ready) {
            status.readiness = result.outcome == StoreOutcome::not_initialized ? ConfigReadiness::uninitialized :
                result.outcome == StoreOutcome::maintenance ? ConfigReadiness::maintenance :
                result.outcome == StoreOutcome::unsupported ? ConfigReadiness::unsupported :
                store->state() == storage::StoreState::reconcile_required ? ConfigReadiness::reconcile_required : ConfigReadiness::recovery_required;
        } else if (!snapshot || snapshot->hardware_profile_digest != hardware->sha256()) {
            bundle.reset(); status.readiness = ConfigReadiness::profile_mismatch;
        } else {
            if (!bundle) {
                const auto count = snapshot->files.size();
                if (count < 2 || count > site_document_names.size()) { status.readiness = ConfigReadiness::unsupported; return; }
                std::array<config::SiteConfigInput, site_document_names.size()> inputs;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto& file = snapshot->files[i];
                    const auto index = document_index(file.name);
                    const bool v2 = file.name == "network.json" && file.schema_version == "2" && options.allow_network_v2_lab;
                    if (index == inputs.size() || file.schema_id != site_document_schema_ids[index] ||
                        (file.schema_version != "1" && !v2)) {
                        status.readiness = ConfigReadiness::unsupported; return;
                    }
                    inputs[i] = {file.name, file.bytes};
                }
                auto validated = loader.load(std::span{inputs}.first(count), hardware);
                if (!validated.valid()) {
                    status.readiness = validated.outcome == config::SiteConfigOutcome::unsupported ? ConfigReadiness::unsupported : ConfigReadiness::recovery_required;
                    return;
                }
                if (std::ranges::any_of(snapshot->files, [&](const auto& file) {
                        const auto normalized = std::ranges::find(validated.bundle->documents(), file.name, &config::SiteConfigDocument::name);
                        return normalized == validated.bundle->documents().end() || normalized->schema_version != file.schema_version;
                    })) {
                    status.readiness = ConfigReadiness::recovery_required;
                    return;
                }
                bundle = std::move(validated.bundle);
            }
            status.readiness = retained && retained->metadata_format >= 2 ? ConfigReadiness::ready : ConfigReadiness::metadata_upgrade_required;
        }
        if ((branch_blocked||source_fence.load()) && status.readiness==ConfigReadiness::ready) { status.readiness=ConfigReadiness::maintenance; }
    }
    static void complete(Job& job, OwnerResult value) {
        { std::lock_guard lock(job.completion->mutex); job.completion->value = std::move(value); job.completion->done.store(true); }
        job.completion->changed.notify_all();
    }
    void observe_registry(const storage::ConfigBranchRegistryResult& result) {
        status.held_source_plan_sha256.clear();
        if (result.state&&snapshot) {
            const auto& state=*result.state;
            const bool held=state.maintenance&&!state.maintenance->release&&state.maintenance->branch_id==options.branches->active_branch_id();
            source_fence.store(held);
            branch_blocked=!options.branches->source_allowed(state,snapshot->version)||
                (held&&state.maintenance->expected!=snapshot->version);
            refresh({StoreOutcome::loaded,{}, {},store->current()});
            if (branch_blocked) { status.readiness=state.barrier?ConfigReadiness::maintenance:ConfigReadiness::recovery_required; }
            if (held && !branch_blocked && status.readiness==ConfigReadiness::maintenance &&
                store->state()==storage::StoreState::ready && bundle && retained && snapshot &&
                snapshot->version==state.maintenance->expected) {
                status.held_source_plan_sha256=state.maintenance->plan_sha256;
            }
        } else if (result.outcome!=StoreOutcome::not_initialized||source_fence.load()) {
            // A lost/uncertain registry is never evidence that a hold ended.
            branch_blocked=true; status.readiness=ConfigReadiness::recovery_required;
        }
        if (branch_blocked) {
            clear_outbound();
            if (apply.phase==ApplyPhase::applying) { apply.fail(ApplyReason::cancelled); }
        }
    }
    void release_job(Job& job) {
        for (auto& document : job.documents) { std::string{}.swap(document); }
        job.branch_plan.reset();
        std::lock_guard lock(mutex);
        bytes -= job.bytes;
        if (!job.is_mutation) { --control_credits; }
    }
    storage::ChangeContext change_context(const Job& job) const { return {std::string(id_text(job.actor)), job.source, std::string(id_text(job.trace))}; }
    storage::FileConfigCandidate candidate(const config::ValidatedSiteBundle& b) const {
        storage::FileConfigCandidate c{b.hardware_profile_digest(), {}};
        for (const auto& document : b.documents()) { c.files.push_back({document.name, document.schema_id, document.schema_version, document.bytes}); }
        return c;
    }
    void accept_store(storage::StoreResult result, OwnerResult& output,
                      std::shared_ptr<const config::ValidatedSiteBundle> validated = {}, bool bootstrap = false) {
        output.outcome = outcome(result.outcome); output.store_outcome = result.outcome;
        output.file_error = result.file_error; output.version = std::move(result.version);
        if (result.file_error != platform::FileError::none) {
            auto expected = OwnerOutcome::loaded;
            primary.compare_exchange_strong(expected, output.outcome == OwnerOutcome::saved || output.outcome == OwnerOutcome::indeterminate ? OwnerOutcome::unavailable : output.outcome);
        } else if (output.action == OwnerAction::reconcile && output.outcome == OwnerOutcome::loaded) { primary.store(OwnerOutcome::loaded); }
        refresh(result, std::move(validated), bootstrap);
        if (output.outcome == OwnerOutcome::loaded && (!bundle || !retained)) {
            output.outcome = status.readiness == ConfigReadiness::unsupported ? OwnerOutcome::unsupported : OwnerOutcome::unavailable;
        }
    }
    bool cow_wan_allowed(const storage::ConfigVersion* version) const noexcept {
        if (!options.branches) { return true; }
        const auto& grant = options.cow_wan_write;
        return grant && grant->lease && version && grant->branch_id == options.branches->active_branch_id() &&
            grant->store_id == version->store_id && grant->binding_id == version->binding_id &&
            grant->config_epoch == version->config_epoch && grant->lease->valid();
    }
    bool cow_wan_allowed() const noexcept { return cow_wan_allowed(snapshot ? &snapshot->version : nullptr); }
    struct NetworkWriteBoundary {
        const Impl& owner;
        const AdmissionLease& lease;
        bool network_v2;
        static bool allowed(const void* value) noexcept {
            const auto& check = *static_cast<const NetworkWriteBoundary*>(value);
            return check.lease.valid() && !check.owner.stop.load() && !check.owner.reset_blocked() &&
                !check.owner.source_fence.load() && !check.owner.branch_blocked &&
                (!check.network_v2 || check.owner.cow_wan_allowed());
        }
    };

    void recover_network(const Job& job, const Authorization& admission, OwnerResult& output) {
        if (status.readiness != ConfigReadiness::ready || !snapshot || !bundle || !retained || !retained->confirmed) {
            output.outcome = OwnerOutcome::unavailable;
            return;
        }
        if (*job.expected != snapshot->version || *job.recovery_source != *retained->confirmed ||
            store->operation_info(id_text(job.operation))) {
            output.outcome = OwnerOutcome::conflict;
            return;
        }
        const auto& previous = bundle->network().policy_v2;
        if (!previous || !admission.network_v2_compatible) { output.outcome = OwnerOutcome::unavailable; return; }

        const NetworkWriteBoundary boundary{*this, *admission.lease, true};
        if (!NetworkWriteBoundary::allowed(&boundary)) { output.outcome = OwnerOutcome::unavailable; return; }
        auto operation = storage::FileOperation{job.deadline, cancellation.get_token(), NetworkWriteBoundary::allowed, &boundary};
        const auto loaded = store->load_confirmed(*job.expected, *job.recovery_source, operation);
        if (!loaded.confirmed) {
            if (store->state() == storage::StoreState::recovery_required) {
                bundle.reset();
                clear_outbound();
                apply.reset(ApplyPhase::unknown);
            }
            accept_store({loaded.outcome, loaded.file_error, {}, store->current()}, output);
            return;
        }
        const auto& files = loaded.confirmed->files;
        const auto old = std::ranges::find(files, "network.json", &storage::ConfigFile::name);
        const auto live = std::ranges::find(snapshot->files, "site.json", &storage::ConfigFile::name);
        if (loaded.confirmed->hardware_profile_digest != hardware->sha256() || old == files.end() ||
            live == snapshot->files.end() || old->schema_id != "sbk.config.network" || old->schema_version != "2") {
            output.outcome = OwnerOutcome::conflict;
            return;
        }
        const auto policy = std::ranges::find(snapshot->files, "storage.json", &storage::ConfigFile::name);
        std::array inputs{config::SiteConfigInput{live->name, live->bytes}, config::SiteConfigInput{old->name, old->bytes},
            config::SiteConfigInput{}};
        if (policy != snapshot->files.end()) { inputs[2] = {policy->name, policy->bytes}; }
        const auto recovered = loader.load(std::span{inputs}.first(policy == snapshot->files.end() ? 2 : 3), hardware);
        if (!recovered.valid() || !recovered.bundle->network().policy_v2 ||
            !covers_protected(*previous, *recovered.bundle->network().policy_v2)) {
            output.outcome = OwnerOutcome::conflict;
            return;
        }
        const auto commit_grant = authorize(job);
        if (!commit_grant) { output.outcome = OwnerOutcome::denied; return; }
        if (!commit_grant->network_v2_compatible) { output.outcome = OwnerOutcome::unavailable; return; }
        const NetworkWriteBoundary commit_boundary{*this, *commit_grant->lease, true};
        operation.admission_context = &commit_boundary;
        accept_store(store->commit_audited(candidate(*recovered.bundle), *job.expected, std::string(id_text(job.operation)),
            change_context(job), operation), output, recovered.bundle);
    }
    std::shared_ptr<const ApplyEnvelope> envelope(std::size_t index, const detail::ApplyState& next) {
        bool expected = false;
        if (!pool->envelopes[index].compare_exchange_strong(expected, true)) { return {}; }
        ApplyEnvelope* raw = nullptr;
        try { raw = new ApplyEnvelope; } catch (...) { pool->envelopes[index].store(false); throw; }
        auto owned = std::shared_ptr<ApplyEnvelope>(raw, [p = pool, index](ApplyEnvelope* value) { delete value; p->envelopes[index].store(false); });
        owned->instance_ = status.instance; owned->apply_id_ = next.id; owned->participant_ = static_cast<Participant>(index);
        owned->session_ = *next.sessions[index]; owned->deadline_ = next.deadline; owned->lifetimes_ = next.lifetimes;
        owned->bundle_ = bundle; owned->snapshot_ = snapshot;
        return owned;
    }
    bool reset_intent_possible() const { const auto s = store->reset_state(); return s && s->pending; }
    void track_reset_fence() {
        if (reset_intent_possible() || reset_disposition) { reset_fence.store(true); }
        else if (store->state() == storage::StoreState::ready) { reset_fence.store(false); }
    }
    void finish_deferred_reset(ResetDisposition disposition, std::span<const ResetParticipantBinding> notified = {}) noexcept {
        for (const auto& peer : reset_disposition->peers) {
            if (peer && std::none_of(notified.begin(), notified.end(), [&](const auto& p) { return p.backend == peer; })) {
                peer->finish_attempt(disposition);
            }
        }
        reset_disposition.reset();
    }
    void settle_reset_disposition(const storage::StoreResult& reopened) {
        if (!reset_disposition) { return; }
        const auto state = store->verified_reset_state();
        const auto operation = id_text(reset_disposition->operation);
        if (state && state->pending && state->pending->operation_id == operation) {
            reset_disposition->before_intent.reset();
        } else if (reopened.outcome == StoreOutcome::loaded && reopened.snapshot) {
            if (state && state->completed && state->completed->operation_id == operation) {
                finish_deferred_reset(ResetDisposition::completed);
            } else if (reset_disposition->before_intent && *reset_disposition->before_intent == reopened.snapshot->version) {
                finish_deferred_reset(ResetDisposition::aborted_before_intent);
            }
        }
    }
    static FactoryResetStatus record_status(const storage::ConfigResetRecord& record) {
        return {record.phase == storage::ResetPhase::completed ? ResetRunPhase::completed : ResetRunPhase::pending,
            ResetReason::none, *parse_owner_id(record.operation_id), *parse_owner_id(record.expected.config_epoch),
            *parse_owner_id(record.target.config_epoch), record.phase, record.participants.size(),
            static_cast<std::size_t>(std::count_if(record.participants.begin(), record.participants.end(), [](const auto& p) { return p.purged; }))};
    }
    FactoryResetStatus status_for(const storage::ConfigResetRecord& record) const {
        auto result = record_status(record);
        if (result.operation == status.reset.operation && result.persisted == status.reset.persisted &&
            (result.phase != ResetRunPhase::completed || status.reset.phase == ResetRunPhase::completed)) {
            result.phase = status.reset.phase;
            result.reason = status.reset.reason;
        }
        return result;
    }
    void reset_status(ResetRunPhase phase, ResetReason reason = ResetReason::none) {
        const auto s = store->verified_reset_state();
        const auto* r = s && s->pending ? &*s->pending : s && s->completed ? &*s->completed : nullptr;
        if (r && phase != ResetRunPhase::quiescing) { status.reset = record_status(*r); }
        status.reset.phase = phase; status.reset.reason = reason;
    }
    std::shared_ptr<const config::ValidatedSiteBundle> reset_defaults(const storage::FileConfigSnapshot& value) {
        if (value.hardware_profile_digest != hardware->sha256() || value.files.size() != 2) { return {}; }
        std::array<config::SiteConfigInput, 2> inputs;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            const auto& f = value.files[i]; const auto label = f.name == "site.json" ? "sbk.config.site" : f.name == "network.json" ? "sbk.config.network" : "";
            if (f.schema_id != label || f.schema_version != "1") { return {}; } inputs[i] = {f.name, f.bytes};
        }
        auto valid = loader.load(inputs, hardware);
        return valid.valid() && !valid.bundle->site().site_id && !valid.bundle->network().policy_v2 ? std::move(valid.bundle) : nullptr;
    }
    bool start_reset_work(Job* job, OwnerResult& output) {
        output.action = OwnerAction::factory_reset;
        if (job && bundle && bundle->network().policy_v2) {
            output.outcome = OwnerOutcome::unsupported; return false;
        }
        if (!reset_work && reset_fence.load()) {
            // Resolve a previous uncertain intent rename before deciding which operation exists.
            auto reconciled = store->reconcile(); refresh(reconciled, {}, true);
            settle_reset_disposition(reconciled);
            track_reset_fence();
            if (!reset_fence.load() && store->state() == storage::StoreState::ready) {
                if (store->verified_reset_state()) { reset_status(ResetRunPhase::completed); }
                else { status.reset = {}; }
                reset_backoff = std::chrono::seconds(1);
            }
        }
        const auto state = store->verified_reset_state();
        const auto* pending = state && state->pending ? &*state->pending : nullptr;
        if (!reset_work && ((reset_fence.load() && !pending) || (!state && store->reset_state()))) {
            output.outcome = OwnerOutcome::recovery_required; return false;
        }
        if (job && state) {
            const auto* known = pending && pending->operation_id == id_text(job->operation) ? pending :
                state->completed && state->completed->operation_id == id_text(job->operation) ? &*state->completed : nullptr;
            if (known) {
                if (known->expected != job->expected || known->context != change_context(*job)) { output.outcome = OwnerOutcome::conflict; return false; }
                if (pending && known->phase == storage::ResetPhase::completed) {
                    output.outcome = OwnerOutcome::reset_completed; output.version = known->target;
                    output.reset = status_for(*known); return false;
                }
                if (!pending || reset_work) {
                    storage::ConfigResetPlan retry; retry.expected = *job->expected; retry.context = change_context(*job); retry.operation_id = id_text(job->operation);
                    const auto result = store->prepare_reset(std::move(retry));
                    output.outcome = result.outcome == storage::ResetOutcome::completed ? OwnerOutcome::reset_completed :
                        result.outcome == storage::ResetOutcome::pending ? OwnerOutcome::reset_pending : OwnerOutcome::recovery_required;
                    output.version = known->target; output.reset = status_for(*known); return false;
                }
            } else if (pending) { output.outcome = OwnerOutcome::conflict; return false; }
        }
        if (reset_work) { output.outcome = OwnerOutcome::busy; return false; }
        if (!options.reset_environment) { output.outcome = OwnerOutcome::unsupported; return false; }
        if (!pending && (!job || status.readiness != ConfigReadiness::ready || !snapshot || job->expected != std::optional{snapshot->version})) {
            output.outcome = job && snapshot && job->expected != std::optional{snapshot->version} ? OwnerOutcome::conflict : OwnerOutcome::unavailable; return false;
        }
        const auto operation = pending ? *parse_owner_id(pending->operation_id) : job->operation;
        const auto& expected = pending ? pending->expected : *job->expected;
        const auto admission = options.reset_environment->admit({status.instance, operation, &expected, pending});
        if (!admission || !admission->lease || !admission->lease->valid() || !admission->readers_support_reset_v1 || !admission->catalog) {
            output.outcome = OwnerOutcome::unavailable; return false;
        }
        if (!detail::valid_reset_catalog(*admission->catalog)) { output.outcome = OwnerOutcome::invalid; return false; }
        auto work = std::make_unique<ResetWork>(); work->admission = *admission; work->catalog = *admission->catalog;
        work->operation = operation; work->intent_established = pending != nullptr;
        std::sort(work->catalog.bindings.begin(), work->catalog.bindings.end());
        std::sort(work->catalog.participants.begin(), work->catalog.participants.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        work->catalog_digest = detail::reset_catalog_digest(work->catalog);
        if (!std::binary_search(work->catalog.bindings.begin(), work->catalog.bindings.end(), options.binding_id)) { output.outcome = OwnerOutcome::invalid; return false; }
        if (pending) {
            if (pending->catalog_digest != work->catalog_digest || pending->bindings != work->catalog.bindings || pending->hardware_digest != hardware->sha256()) {
                output.outcome = OwnerOutcome::recovery_required; return false;
            }
            const auto factory = store->load_reset_defaults();
            if (factory.outcome != StoreOutcome::loaded || !factory.snapshot) { output.outcome = OwnerOutcome::recovery_required; return false; }
            work->catalog.defaults = reset_defaults(*factory.snapshot);
        } else {
            const auto& supplied = *work->catalog.defaults;
            storage::FileConfigSnapshot value; value.hardware_profile_digest = supplied.hardware_profile_digest(); value.files = candidate(supplied).files;
            work->catalog.defaults = reset_defaults(value);
        }
        if (!work->catalog.defaults) { output.outcome = OwnerOutcome::invalid; return false; }
        const auto attempt = identities->next();
        if (!attempt || !valid_owner_id(*attempt)) { output.outcome = OwnerOutcome::internal_error; return false; }
        work->attempt = *attempt;
        if (!pending) {
            const auto epoch = identities->next();
            if (!epoch || !valid_owner_id(*epoch) || id_text(*epoch) == expected.config_epoch) { output.outcome = OwnerOutcome::internal_error; return false; }
            storage::ConfigResetPlan plan; plan.expected = expected; plan.operation_id = id_text(operation); plan.context = change_context(*job);
            plan.new_epoch = id_text(*epoch); plan.defaults = candidate(*work->catalog.defaults); plan.catalog_digest = work->catalog_digest; plan.bindings = work->catalog.bindings;
            for (const auto& p : work->catalog.participants) { plan.participants.push_back(p.id); }
            work->plan = std::move(plan);
            status.reset = {}; status.reset.operation = operation; status.reset.old_epoch = *parse_owner_id(expected.config_epoch);
            status.reset.new_epoch = *epoch; status.reset.participants = work->catalog.participants.size();
        }
        work->deadline = job ? job->apply_deadline : Clock::now() + apply_timeout;
        if (job) { job->deferred = true; work->job.emplace(std::move(*job)); }
        else {
            std::lock_guard lock(mutex);
            if (reset_candidate_bytes > candidate_limit - bytes) { output.outcome = OwnerOutcome::busy; return false; }
            bytes += reset_candidate_bytes; work->internal_credit = true;
        }
        clear_outbound(); apply.reset(ApplyPhase::unknown); apply.sessions.fill(std::nullopt); apply.lifetimes.fill(nullptr);
        status.readiness = ConfigReadiness::maintenance; reset_status(pending ? ResetRunPhase::pending : ResetRunPhase::quiescing);
        reset_work = std::move(work); reset_next = Clock::now();
        output.outcome = OwnerOutcome::accepted; return true;
    }
    void finish_reset_work(OwnerResult output, ResetReason reason, std::shared_ptr<OwnerView> view) {
        const bool completed = output.outcome == OwnerOutcome::reset_completed;
        const bool pending = !completed && (reset_work->intent_established || reset_intent_possible() ||
                                           output.outcome == OwnerOutcome::indeterminate);
        const auto disposition = completed ? ResetDisposition::completed : pending ? ResetDisposition::pending : ResetDisposition::aborted_before_intent;
        if (pending && !reset_disposition) {
            reset_disposition = ResetDispositionPending{reset_work->operation, {}, {}};
            auto& deferred = *reset_disposition;
            if (!reset_work->intent_established && reset_work->job) {
                deferred.before_intent = std::move(reset_work->job->expected);
            }
            const auto& participants = reset_work->catalog.participants;
            for (std::size_t i = 0; i < participants.size(); ++i) { deferred.peers[i] = participants[i].backend; }
        }
        for (const auto& p : reset_work->catalog.participants) { if (p.backend) { p.backend->finish_attempt(disposition); } }
        if (completed && reset_disposition && reset_disposition->operation == reset_work->operation) {
            finish_deferred_reset(disposition, reset_work->catalog.participants);
        }
        if (completed) {
            snapshot = store->current(); retained = store->retention_view(); bundle = reset_work->catalog.defaults;
            status.readiness = ConfigReadiness::ready; apply.reset(ApplyPhase::unknown); apply.sessions.fill(std::nullopt); apply.lifetimes.fill(nullptr);
            reset_status(ResetRunPhase::completed); reset_backoff = std::chrono::seconds(1);
            if (options.branches && branch_blocked) {
                const auto grant=reset_work->job?authorize(*reset_work->job):std::nullopt;
                const auto actual=store->verified_reset_state();
                bool acknowledged=false;
                if (grant && actual && actual->completed) {
                    struct Guard { const Impl& owner; const Authorization& grant; } guard{*this,*grant};
                    const storage::FileOperation op{reset_work->deadline,cancellation.get_token(),[](const void* p) noexcept {
                        const auto& g=*static_cast<const Guard*>(p); return !g.owner.stop.load()&&g.grant.lease->valid()&&branch_grant(g.grant);
                    },&guard};
                    const auto registry=options.branches->complete_reset(*actual->completed,op);
                    acknowledged=(registry.outcome==StoreOutcome::saved||registry.outcome==StoreOutcome::loaded)&&registry.state&&
                        options.branches->source_allowed(*registry.state,snapshot->version);
                }
                branch_blocked=!acknowledged;
                if (branch_blocked) { output.outcome=OwnerOutcome::recovery_required; status.readiness=ConfigReadiness::maintenance; reset_status(ResetRunPhase::blocked,ResetReason::storage); }
            }
        } else if (pending) {
            snapshot.reset(); bundle.reset(); retained.reset(); status.readiness = ConfigReadiness::maintenance;
            reset_status(ResetRunPhase::blocked, reason);
            reset_next = Clock::now() + reset_backoff; reset_backoff = std::min(reset_backoff * 2, std::chrono::seconds(30));
        } else if (store->state() != storage::StoreState::ready) {
            snapshot.reset(); bundle.reset(); retained.reset();
            status.readiness = store->state() == storage::StoreState::reconcile_required ?
                ConfigReadiness::reconcile_required : ConfigReadiness::recovery_required;
            reset_status(ResetRunPhase::blocked, reason);
        } else {
            status.readiness = retained && retained->metadata_format >= 2 ? ConfigReadiness::ready : ConfigReadiness::metadata_upgrade_required;
            reset_status(ResetRunPhase::idle, reason);
        }
        track_reset_fence();
        if (reset_work->job) { reset_requests.fetch_sub(1); }
        output.action = OwnerAction::factory_reset; output.reset = status.reset;
        output.store_state = store->state(); output.readiness = status.readiness;
        // A completed handle promises that its corresponding immutable view is visible.
        publish(std::move(view));
        if (reset_work->job) { complete(*reset_work->job, std::move(output)); release_job(*reset_work->job); }
        if (reset_work->internal_credit) { std::lock_guard lock(mutex); bytes -= reset_candidate_bytes; }
        reset_work.reset();
    }
    void pump_reset() {
        auto view = std::shared_ptr<OwnerView>(new OwnerView);
        OwnerResult output; output.action = OwnerAction::factory_reset;
        if (!reset_work) {
            if (!reset_fence.load()) { return; }
            if (!start_reset_work(nullptr, output)) {
                if (!reset_fence.load() && store->state() == storage::StoreState::ready) {
                    publish(std::move(view)); return;
                }
                reset_status(ResetRunPhase::blocked, ResetReason::admission); reset_next = Clock::now() + reset_backoff;
                reset_backoff = std::min(reset_backoff * 2, std::chrono::seconds(30)); publish(std::move(view)); return;
            }
        }
        auto& work = *reset_work;
        const auto state = store->verified_reset_state(); const auto* record = state && state->pending ? &*state->pending : nullptr;
        if (!record && !work.plan) {
            output.outcome = OwnerOutcome::reset_pending;
            finish_reset_work(std::move(output), ResetReason::storage, std::move(view)); return;
        }
        if (record) { output.version = record->target; }
        const bool expired = Clock::now() >= work.deadline;
        const auto grant = work.job && !expired && !stop.load() ? authorize(*work.job) : std::nullopt;
        const bool admitted = work.admission.lease->valid() && (!work.job || grant);
        if (expired || !admitted || stop.load()) {
            output.outcome = record ? OwnerOutcome::reset_pending : expired || stop.load() ? OwnerOutcome::cancelled : OwnerOutcome::denied;
            finish_reset_work(std::move(output), expired ? ResetReason::expired : stop.load() ? ResetReason::stopped : ResetReason::admission, std::move(view)); return;
        }
        const auto& expected = record ? record->expected : work.plan->expected;
        const auto new_epoch = record ? record->target.config_epoch : work.plan->new_epoch;
        struct ResetBoundary {
            const ResetWork& work;
            const std::atomic<bool>& stop;
            const AdmissionLease* authority;
            bool verify_required{};
            bool live() const noexcept {
                return !stop.load() && Clock::now() < work.deadline && work.admission.lease->valid() &&
                    (!authority || authority->valid());
            }
            bool proofs_live() const noexcept {
                for (std::size_t i = 0; i < work.catalog.participants.size(); ++i) {
                    const auto& p = work.catalog.participants[i];
                    const auto& proof = work.live[i];
                    if (p.backend && (!proof.quiesced || (verify_required && !proof.verified) ||
                                      p.backend->session_epoch() != proof.session)) { return false; }
                }
                return true;
            }
        } boundary{work, stop, grant ? grant->lease.get() : nullptr};
        // A new participant session invalidates every live proof from its predecessor.
        for (std::size_t i = 0; i < work.catalog.participants.size(); ++i) {
            const auto& p = work.catalog.participants[i]; if (!p.backend) { continue; }
            const auto epoch = p.backend->session_epoch();
            if (!valid_owner_id(epoch)) { status.reset.reason = ResetReason::participant; return; }
            if (work.live[i].session != epoch) { work.live[i] = {}; work.live[i].session = epoch; }
        }
        const auto step_peer = [&](std::size_t index, ResetStep step) -> std::optional<ResetStepReceipt> {
            const auto& peer = work.catalog.participants[index]; auto& live = work.live[index];
            ResetStepRequest request{work.operation, expected.store_id, expected.config_epoch, new_epoch, peer.id, live.session, step, status.instance, work.attempt};
            if (peer.backend->session_epoch() != live.session || (step != ResetStep::quiesce && !boundary.proofs_live()) || !boundary.live()) { return {}; }
            auto receipt = peer.backend->step(request);
            if (!receipt || peer.backend->session_epoch() != live.session || !detail::valid_reset_receipt(request, *receipt, live.sequence)) {
                status.reset.reason = ResetReason::receipt; return {};
            }
            live.sequence = receipt->sequence; return receipt;
        };
        for (std::size_t i = 0; i < work.catalog.participants.size(); ++i) {
            if (work.catalog.participants[i].backend && !work.live[i].quiesced) {
                const auto receipt = step_peer(i, ResetStep::quiesce);
                if (receipt && receipt->outcome == ResetStepOutcome::failed) {
                    output.outcome = record ? OwnerOutcome::reset_pending : OwnerOutcome::unavailable;
                    finish_reset_work(std::move(output), ResetReason::participant, std::move(view)); return;
                }
                if (receipt) { work.live[i].quiesced = true; } return;
            }
        }
        const storage::FileOperation file_op{work.deadline, cancellation.get_token(), [](const void* context) noexcept {
            const auto& check = *static_cast<const ResetBoundary*>(context);
            return check.proofs_live() && check.live();
        }, &boundary};
        storage::ConfigResetResult result;
        bool performed = false;
        if (!record) {
            result = store->prepare_reset(std::move(*work.plan), file_op); work.plan.reset();
            work.intent_established = result.outcome == storage::ResetOutcome::pending;
        }
        else {
            if (record->phase >= storage::ResetPhase::purging) {
                for (std::size_t i = 0; i < work.catalog.participants.size(); ++i) {
                    const auto& peer = work.catalog.participants[i]; if (!peer.backend || work.live[i].verified) { continue; }
                    const auto saved = std::find_if(record->participants.begin(), record->participants.end(), [&](const auto& p) { return p.id == peer.id; });
                    if (saved == record->participants.end()) { output.outcome = OwnerOutcome::recovery_required; finish_reset_work(std::move(output), ResetReason::catalog, std::move(view)); return; }
                    const auto receipt = step_peer(i, saved->purged ? ResetStep::verify : ResetStep::purge);
                    if (!receipt) { return; }
                    if (receipt->outcome == ResetStepOutcome::failed) { output.outcome = OwnerOutcome::reset_pending; finish_reset_work(std::move(output), ResetReason::participant, std::move(view)); return; }
                    if (saved->purged) { work.live[i].verified = true; return; }
                    const storage::ConfigResetReceipt proof{peer.id, std::string(id_text(receipt->session)), receipt->sequence};
                    result = store->advance_reset(record->operation_id, &proof, file_op);
                    performed = true; break;
                }
            }
            if (!performed) {
                boundary.verify_required = record->phase >= storage::ResetPhase::purging;
                result = store->advance_reset(record->operation_id, nullptr, file_op);
            }
        }
        output.file_error = result.file_error;
        if (result.file_error != platform::FileError::none) { auto old = OwnerOutcome::loaded; primary.compare_exchange_strong(old, OwnerOutcome::unavailable); }
        if (result.outcome == storage::ResetOutcome::completed) {
            output.outcome = OwnerOutcome::reset_completed; finish_reset_work(std::move(output), ResetReason::none, std::move(view)); return;
        }
        if (result.outcome == storage::ResetOutcome::pending) {
            if (!boundary.live()) {
                output.outcome = OwnerOutcome::reset_pending;
                const auto reason = stop.load() ? ResetReason::stopped : Clock::now() >= work.deadline ? ResetReason::expired : ResetReason::admission;
                finish_reset_work(std::move(output), reason, std::move(view)); return;
            }
            track_reset_fence();
            reset_status(ResetRunPhase::pending); publish(std::move(view)); return;
        }
        output.outcome = result.outcome == storage::ResetOutcome::conflict ? OwnerOutcome::conflict :
            result.outcome == storage::ResetOutcome::capacity ? OwnerOutcome::capacity :
            result.outcome == storage::ResetOutcome::cancelled ? OwnerOutcome::cancelled :
            result.outcome == storage::ResetOutcome::indeterminate ? OwnerOutcome::indeterminate :
            result.outcome == storage::ResetOutcome::invalid ? OwnerOutcome::invalid : OwnerOutcome::recovery_required;
        const auto reason = result.outcome != storage::ResetOutcome::cancelled ? ResetReason::storage :
            stop.load() ? ResetReason::stopped : Clock::now() >= work.deadline ? ResetReason::expired : ResetReason::admission;
        finish_reset_work(std::move(output), reason, std::move(view));
    }
    void process(Job& job, OwnerResult& output, std::shared_ptr<OwnerView>& view) {
        output.action = job.action;
        if (Clock::now() >= job.deadline || stop.load()) { output.outcome = OwnerOutcome::cancelled; return; }
        auto grant = authorize(job);
        if (!grant) { output.outcome = OwnerOutcome::denied; return; }
        if (job.action == OwnerAction::query_reset) {
            const auto state = store->verified_reset_state();
            if (!state && (store->reset_state() || store->state() == storage::StoreState::recovery_required)) {
                output.outcome = OwnerOutcome::recovery_required; return;
            }
            const auto* r = state && state->pending && state->pending->operation_id == id_text(job.operation) ? &*state->pending :
                state && state->completed && state->completed->operation_id == id_text(job.operation) ? &*state->completed : nullptr;
            if (!r) { output.outcome = OwnerOutcome::operation_unknown; return; }
            if (!grant->audit_read_all && (r->context.actor_id != grant->actor_id || r->context.source != grant->source)) { output.outcome = OwnerOutcome::denied; return; }
            output.outcome = r->phase == storage::ResetPhase::completed ? OwnerOutcome::reset_completed : OwnerOutcome::reset_pending;
            output.version = r->target; output.change_context = r->context; output.reset = status_for(*r); return;
        }
        if (reset_blocked() && job.action != OwnerAction::factory_reset && job.action != OwnerAction::query_operation) {
            output.outcome = job.is_mutation ? OwnerOutcome::cancelled : OwnerOutcome::busy; return;
        }
        if (job.is_mutation && apply.phase == ApplyPhase::applying) { output.outcome = OwnerOutcome::busy; return; }
        if (source_fence.load()&&((job.is_mutation&&!plan_payload(job.action))||job.action==OwnerAction::start_apply)) {
            output.outcome=OwnerOutcome::busy; return;
        }
        if (branch_blocked && job.is_mutation && !maintenance_write(job.action) && job.action!=OwnerAction::factory_reset && job.action!=OwnerAction::reconcile_branches && job.action!=OwnerAction::reconcile) {
            output.outcome=OwnerOutcome::busy; return;
        }
        if (maintenance_action(job.action)) {
            if (!options.branches) { output.outcome=OwnerOutcome::unsupported; return; }
            if (job.action==OwnerAction::hold_branch_source&&job.branch_plan->source_branch_id!=options.branches->active_branch_id()) { output.outcome=OwnerOutcome::conflict; return; }
            if (maintenance_write(job.action)&&(!snapshot||!bundle||store->state()!=storage::StoreState::ready||
                !job.expected||*job.expected!=snapshot->version)) { output.outcome=OwnerOutcome::conflict; return; }
            struct Guard { const Impl& owner; const Authorization& grant; const Job& job; } guard{*this,*grant,job};
            const storage::FileOperation operation{job.deadline,cancellation.get_token(),[](const void* pointer) noexcept {
                const auto& g=*static_cast<const Guard*>(pointer);
                return !g.owner.stop.load()&&!g.owner.reset_blocked()&&g.grant.lease->valid()&&
                    (!g.job.branch_plan||plan_grant(g.grant,g.job.action,*g.job.branch_plan));
            },&guard};
            storage::ConfigBranchRegistryResult result;
            if (job.action==OwnerAction::hold_branch_source) {
                // Refuse in-flight apply above; discard already-completed outbound
                // handles before establishing a new persistent hold.
                source_fence.store(true); clear_outbound();
                result=options.branches->hold_source(*store,job.branch_registry_revision,*job.branch_plan,change_context(job),operation,
                    grant->branch_lease->registry_fence());
            } else if (job.action==OwnerAction::release_branch_source) {
                result=options.branches->release_source(*store,*job.branch_plan,id_text(job.operation),change_context(job),operation,
                    grant->branch_lease->registry_fence());
            } else { result=options.branches->inspect(operation); }
            observe_registry(result); publish(std::move(view));
            output.outcome=outcome(result.outcome); output.store_outcome=result.outcome; output.file_error=result.file_error;
            const auto final=authorize(job);
            if (!final||Clock::now()>=job.deadline||stop.load()) { output.outcome=OwnerOutcome::cancelled; return; }
            if (result.state) {
                output.branch_registry_revision=result.state->revision;
                if (result.state->maintenance) {
                    const auto& hold=*result.state->maintenance;
                    if (!final->audit_read_all&&(hold.context.actor_id!=final->actor_id||hold.context.source!=final->source)) { output.outcome=OwnerOutcome::denied; return; }
                    output.branch_maintenance=hold;
                    output.branch_active_id=options.branches->active_branch_id();
                    if(snapshot){output.branch_active_version=snapshot->version;}
                    output.branch_source_verified=!hold.release&&source_fence.load()&&!branch_blocked&&snapshot&&bundle&&
                        store->state()==storage::StoreState::ready&&status.readiness==ConfigReadiness::maintenance&&
                        hold.branch_id==output.branch_active_id&&hold.expected==snapshot->version;
                }
            }
            output.branch_producer=status.instance; output.branch_sampled_at=Clock::now(); output.branch_admission=final->lease;
            return;
        }
        if (branch_plan_action(job.action) || job.action==OwnerAction::query_branch || job.action==OwnerAction::reconcile_branches) {
            if (!options.branches) { output.outcome=OwnerOutcome::unsupported; return; }
            if (job.action!=OwnerAction::query_branch && (!snapshot || !job.expected || snapshot->version!=*job.expected)) { output.outcome=OwnerOutcome::conflict; return; }
            struct BranchGuard { const Impl& owner; const Authorization& grant; const storage::ConfigBranchForkPlan* plan; bool writing; }
                guard{*this,*grant,job.branch_plan?&*job.branch_plan:nullptr,job.action!=OwnerAction::query_branch};
            const storage::FileOperation branch_op{job.deadline,cancellation.get_token(),[](const void* context) noexcept {
                const auto& g=*static_cast<const BranchGuard*>(context);
                return !g.owner.stop.load()&&!g.owner.reset_blocked()&&g.grant.lease->valid()&&
                    (!g.writing || branch_grant(g.grant))&&(!g.plan || g.grant.branch_lease->permits(*g.plan));
            },&guard};
            if (job.action==OwnerAction::reconcile_branches) {
                const auto actual=store->verified_reset_state();
                if (!actual || actual->pending || !actual->completed) { output.outcome=OwnerOutcome::conflict; return; }
                const auto reconciled=options.branches->complete_reset(*actual->completed,branch_op);
                output.outcome=outcome(reconciled.outcome); output.file_error=reconciled.file_error;
                if (reconciled.state && !reconciled.state->barrier && options.branches->source_allowed(*reconciled.state,snapshot->version)) {
                    branch_blocked=false; status.readiness=ConfigReadiness::ready; publish(std::move(view));
                }
                return;
            }
            if (branch_plan_action(job.action) && ((status.readiness!=ConfigReadiness::ready&&
                !(status.readiness==ConfigReadiness::maintenance&&source_fence.load()&&!branch_blocked)) || !job.branch_plan)) { output.outcome=OwnerOutcome::unavailable; return; }
            if (job.action==OwnerAction::query_branch) {
                const auto record=options.branches->record(id_text(job.operation),branch_op);
                if (record.consumer_capacity) { output.outcome=OwnerOutcome::busy; return; }
                if (record.job && !grant->audit_read_all && (record.job->context.actor_id!=grant->actor_id || record.job->context.source!=grant->source)) {
                    output.outcome=OwnerOutcome::denied; return;
                }
            }
            BranchPrepareResult prepared;
            if (job.action==OwnerAction::prepare_branch) { prepared=options.branches->prepare(*store,*job.branch_plan,change_context(job),branch_op,
                grant->branch_lease->registry_fence()); }
            else if (job.action==OwnerAction::recover_branch) { prepared=options.branches->recover(*store,*job.branch_plan,change_context(job),branch_op,
                grant->branch_lease->registry_fence()); }
            else { prepared=options.branches->query(id_text(job.operation),branch_op); }
            if (prepared.job && !grant->audit_read_all && (prepared.job->context.actor_id!=grant->actor_id || prepared.job->context.source!=grant->source)) {
                output.outcome=OwnerOutcome::denied; return;
            }
            const auto final=authorize(job);
            if (!final || !final->lease->valid() || Clock::now()>=job.deadline || stop.load() || reset_blocked()) { output.outcome=OwnerOutcome::cancelled; return; }
            output.outcome=prepared.consumer_capacity?OwnerOutcome::busy:outcome(prepared.outcome); output.file_error=prepared.file_error;
            output.store_outcome=prepared.outcome;
            output.branch=prepared.job; output.branch_verified=prepared.actual_target_verified; output.branch_eligible=prepared.eligible;
            if (store->state()!=storage::StoreState::ready) {
                accept_store({prepared.outcome,prepared.file_error,{},store->current()},output); publish(std::move(view));
            }
            output.branch_producer=status.instance; output.branch_sampled_at=Clock::now(); output.branch_admission=final->lease;
            return;
        }
        if (job.action == OwnerAction::inspect_storage) {
            try {
                if (store->state() != storage::StoreState::ready || (status.readiness != ConfigReadiness::ready&&
                    !(status.readiness==ConfigReadiness::maintenance&&source_fence.load()&&!branch_blocked)) || !snapshot || !retained || !bundle ||
                    snapshot->version != retained->active || snapshot->hardware_profile_digest != hardware->sha256()) { output.outcome = OwnerOutcome::unavailable; return; }
                if (job.expected && *job.expected != snapshot->version) { output.outcome = OwnerOutcome::conflict; return; }
                if (catalog_sequence == UINT64_MAX) { output.outcome = OwnerOutcome::revision_exhausted; return; }
                auto sampled = Clock::now();
                std::optional<storage::ConfigInventorySummary> inventory;
                if (job.storage_inventory) {
                    struct Guard { const Impl& owner; const AdmissionLease& lease; } guard{*this, *grant->lease};
                    const auto actual = store->inspect_storage(snapshot->version, {job.deadline, cancellation.get_token(), [](const void* pointer) noexcept {
                        const auto& check = *static_cast<const Guard*>(pointer);
                        return !check.owner.stop.load() && !check.owner.reset_blocked() && check.lease.valid();
                    }, &guard});
                    if (!actual.inventory) {
                        if (store->state() != storage::StoreState::ready) {
                            accept_store({actual.outcome, actual.file_error, {}, store->current()}, output);
                            publish(std::shared_ptr<OwnerView>(new OwnerView));
                        } else { output.outcome = outcome(actual.outcome); }
                        return;
                    }
                    inventory = storage::summarize_config_inventory(*actual.inventory);
                    if (!inventory) { output.outcome = OwnerOutcome::unsupported; return; }
                    sampled = inventory->sampled_at;
                }
                auto metadata = storage::describe_config_snapshot(*snapshot, retained->metadata_format);
                if (!metadata) { output.outcome = OwnerOutcome::unavailable; return; }
                auto sample = catalog_pool.make(status.instance, catalog_sequence + 1, sampled, std::move(*metadata), std::move(inventory));
                if (!sample) { output.outcome = OwnerOutcome::busy; return; }
                auto version = snapshot->version;
                if (stop.load() || Clock::now() >= job.deadline) { output.outcome = OwnerOutcome::cancelled; return; }
                const auto final_grant = authorize(job);
                if (!grant->lease->valid() || !final_grant) { output.outcome = OwnerOutcome::denied; return; }
                if (stop.load() || Clock::now() >= job.deadline) { output.outcome = OwnerOutcome::cancelled; return; }
                if (reset_blocked()) { output.outcome = OwnerOutcome::busy; return; }
                if (sample->inventory && Clock::now() >= sample->inventory->valid_until) { output.outcome = OwnerOutcome::cancelled; return; }
                ++catalog_sequence; output.catalog = std::move(sample); output.version = std::move(version); output.outcome = OwnerOutcome::loaded; return;
            } catch (const std::bad_alloc&) { output.catalog.reset(); output.outcome = OwnerOutcome::capacity; return; }
        }
        if (job.action == OwnerAction::factory_reset) {
            if (options.branches) {
                struct ResetBranchGuard { const Impl& owner; const Authorization& grant; } guard{*this,*grant};
                const storage::FileOperation reset_op{job.deadline,cancellation.get_token(),[](const void* p) noexcept {
                    const auto& g=*static_cast<const ResetBranchGuard*>(p); return !g.owner.stop.load()&&g.grant.lease->valid()&&branch_grant(g.grant);
                },&guard};
                const auto actual=store->verified_reset_state();
                const bool known=actual&&actual->completed&&actual->completed->operation_id==id_text(job.operation);
                const auto fenced=known?options.branches->complete_reset(*actual->completed,reset_op):
                    options.branches->fence_reset({options.branches->active_branch_id(),std::string(id_text(job.operation)),*job.expected,change_context(job)},reset_op);
                if (fenced.outcome!=StoreOutcome::saved && fenced.outcome!=StoreOutcome::loaded && fenced.outcome!=StoreOutcome::not_initialized) {
                    branch_blocked=true; status.readiness=ConfigReadiness::maintenance; publish(std::move(view));
                    output.outcome=outcome(fenced.outcome); output.file_error=fenced.file_error; return;
                }
                branch_blocked=fenced.state&&fenced.state->barrier.has_value();
            }
            if (start_reset_work(&job, output)) { publish(std::move(view)); }
            return;
        }
        const auto operation = storage::FileOperation{job.deadline, cancellation.get_token()};
        if (job.action == OwnerAction::recover_network) {
            recover_network(job, *grant, output);
            publish(std::move(view));
            return;
        }
        if (job.action == OwnerAction::save || job.action == OwnerAction::provision) {
            const bool initial = job.action == OwnerAction::provision;
            const bool known = store->operation_info(id_text(job.operation)).has_value();
            const bool initial_retry = initial && known && status.readiness == ConfigReadiness::ready;
            if ((initial && !initial_retry && status.readiness != ConfigReadiness::uninitialized) || (!initial && status.readiness != ConfigReadiness::ready)) {
                output.outcome = status.readiness == ConfigReadiness::metadata_upgrade_required ? OwnerOutcome::unsupported : OwnerOutcome::unavailable; return;
            }
            std::array<config::SiteConfigInput, site_document_names.size()> inputs;
            for (std::size_t i = 0; i < inputs.size(); ++i) { inputs[i] = {site_document_names[i], job.documents[i]}; }
            auto validated = loader.load(std::span{inputs}.first(job.has_storage ? 3 : 2), hardware);
            if (!validated.valid()) {
                output.outcome = validated.outcome == config::SiteConfigOutcome::unsupported ? OwnerOutcome::unsupported :
                    validated.outcome == config::SiteConfigOutcome::capacity ? OwnerOutcome::capacity :
                    validated.outcome == config::SiteConfigOutcome::internal_error ? OwnerOutcome::internal_error : OwnerOutcome::invalid; return;
            }
            if (!initial && !known && (job.expected != std::optional{snapshot->version} ||
                (bundle->site().site_id && bundle->site().site_id != validated.bundle->site().site_id) ||
                (!job.has_storage && std::ranges::find(bundle->documents(), "storage.json", &config::SiteConfigDocument::name) !=
                    bundle->documents().end()))) { output.outcome = OwnerOutcome::conflict; return; }
            if (initial && !initial_retry && (validated.bundle->site().site_id || job.source != storage::ChangeSource::provisioner)) { output.outcome = OwnerOutcome::invalid; return; }
            const auto& network_v2 = validated.bundle->network().policy_v2;
            if (!initial && !known && bundle->network().policy_v2) {
                if (!network_v2 || !covers_protected(*bundle->network().policy_v2, *network_v2)) {
                    output.outcome = OwnerOutcome::conflict; return;
                }
            }
            auto c = candidate(*validated.bundle); auto context = change_context(job);
            if (job.restore_site_storage) {
                const auto live = std::ranges::find(snapshot->files, "network.json", &storage::ConfigFile::name);
                const auto requested = std::ranges::find(c.files, "network.json", &storage::ConfigFile::name);
                if (live == snapshot->files.end() || requested == c.files.end() || *live != *requested) {
                    output.outcome = OwnerOutcome::conflict; return;
                }
            }
            grant = authorize(job);
            if (!grant) { output.outcome = OwnerOutcome::denied; return; }
            if (network_v2 && (!grant->network_v2_compatible || !cow_wan_allowed())) { output.outcome = OwnerOutcome::unavailable; return; }
            std::optional<NetworkWriteBoundary> boundary;
            const auto guarded_operation = [&](const Authorization& admission) {
                auto bounded = operation;
                if (network_v2 || job.restore_site_storage) {
                    boundary.emplace(*this, *admission.lease, network_v2.has_value());
                    bounded.admitted = NetworkWriteBoundary::allowed;
                    bounded.admission_context = &*boundary;
                }
                return bounded;
            };
            if (initial) {
                if (!grant->metadata_v2_compatible) { output.outcome = OwnerOutcome::unavailable; return; }
                const auto store_id = initial_retry ? parse_owner_id(snapshot->version.store_id) : identities->next();
                const auto epoch = initial_retry ? parse_owner_id(snapshot->version.config_epoch) : identities->next();
                if (!store_id || !epoch || !valid_owner_id(*store_id) || !valid_owner_id(*epoch)) { output.outcome = OwnerOutcome::internal_error; return; }
                accept_store(store->initialize_audited(options.binding_id, std::string(id_text(*store_id)), std::string(id_text(*epoch)),
                    std::move(c), std::string(id_text(job.operation)), std::move(context), guarded_operation(*grant)), output, std::move(validated.bundle));
            } else {
                auto saved = store->commit_audited(c, *job.expected, std::string(id_text(job.operation)), context, guarded_operation(*grant));
                if (saved.outcome == StoreOutcome::capacity && store->state() == storage::StoreState::ready &&
                    (!network_v2 || cow_wan_allowed()) &&
                    !store->operation_info(id_text(job.operation)) && Clock::now() < job.deadline && !stop.load()) {
                    auto gc = store->collect_garbage();
                    if (gc.outcome == StoreOutcome::saved && Clock::now() < job.deadline && !stop.load()) {
                        grant = authorize(job);
                        if (!grant) { output.outcome = OwnerOutcome::denied; return; }
                        if (network_v2 && (!grant->network_v2_compatible || !cow_wan_allowed())) { output.outcome = OwnerOutcome::unavailable; return; }
                        saved = store->commit_audited(std::move(c), *job.expected, std::string(id_text(job.operation)),
                            std::move(context), guarded_operation(*grant));
                    } else if (gc.outcome != StoreOutcome::saved) { saved = std::move(gc); }
                }
                accept_store(std::move(saved), output, std::move(validated.bundle));
            }
            publish(std::move(view)); return;
        }
        if (job.action == OwnerAction::upgrade_metadata) {
            if (!bundle || !retained) { output.outcome = OwnerOutcome::unavailable; return; }
            grant = authorize(job);
            if (!grant) { output.outcome = OwnerOutcome::denied; return; }
            if (!grant->metadata_v2_compatible) { output.outcome = OwnerOutcome::unavailable; return; }
            accept_store(store->upgrade_metadata_v2(*job.expected, change_context(job), operation), output);
            publish(std::move(view)); return;
        }
        if (job.action == OwnerAction::reconcile) {
            accept_store(store->reconcile(), output, {}, true); publish(std::move(view)); return;
        }
        if (job.action == OwnerAction::query_operation) {
            if (reset_fence.load() || store->state() == storage::StoreState::recovery_required) {
                output.outcome = OwnerOutcome::unavailable; return;
            }
            auto info = store->operation_info(id_text(job.operation));
            if (!info) { output.outcome = OwnerOutcome::operation_unknown; return; }
            if (!grant->audit_read_all && (!info->change_context || info->change_context->actor_id != grant->actor_id || info->change_context->source != grant->source)) {
                output.outcome = OwnerOutcome::denied; return;
            }
            output.outcome = info->phase == storage::OperationPhase::saved ? OwnerOutcome::saved :
                info->phase == storage::OperationPhase::not_committed ? OwnerOutcome::not_committed : OwnerOutcome::indeterminate;
            output.version = std::move(info->target); output.change_context = std::move(info->change_context); return;
        }
        if (job.action == OwnerAction::register_session || job.action == OwnerAction::revoke_session) {
            const auto index = *detail::participant_index(job.session->participant);
            if (job.action == OwnerAction::register_session && job.session->participant == Participant::network &&
                bundle && bundle->network().policy_v2 &&
                (!job.session_lifetime || !job.session_lifetime->supports_network_v2())) {
                output.outcome = OwnerOutcome::unsupported; return;
            }
            if (job.action == OwnerAction::revoke_session && apply.sessions[index] != std::optional{job.session->epoch}) { output.outcome = OwnerOutcome::no_change; return; }
            const auto next = job.action == OwnerAction::register_session ? std::optional{job.session->epoch} : std::nullopt;
            if (job.session_lifetime && !job.session_lifetime->valid(Clock::now())) { output.outcome = OwnerOutcome::cancelled; return; }
            if (apply.sessions[index] == next) {
                output.outcome = apply.lifetimes[index] == job.session_lifetime ? OwnerOutcome::no_change : OwnerOutcome::conflict;
                return;
            }
            change_session(index, next, job.session_lifetime);
            output.outcome = OwnerOutcome::accepted; publish(std::move(view)); return;
        }
        if (job.action == OwnerAction::receive_receipt) {
            if (!apply.receive(*job.receipt, Clock::now())) { output.outcome = OwnerOutcome::invalid; return; }
            if (apply.phase == ApplyPhase::failed) { clear_outbound(); }
            output.outcome = OwnerOutcome::accepted; publish(std::move(view)); return;
        }
        if (job.action == OwnerAction::start_apply) {
            if (status.readiness != ConfigReadiness::ready) { output.outcome = OwnerOutcome::unavailable; return; }
            if (*job.expected != snapshot->version) { output.outcome = OwnerOutcome::conflict; return; }
            const bool network_v2 = bundle->network().policy_v2.has_value();
            const NetworkWriteBoundary boundary{*this, *grant->lease, network_v2};
            if (network_v2 && !NetworkWriteBoundary::allowed(&boundary)) { output.outcome = OwnerOutcome::unavailable; return; }
            const auto sessions_live = apply.sessions_live(Clock::now());
            if (apply.phase == ApplyPhase::applying && sessions_live) { output.outcome = OwnerOutcome::busy; return; }
            clear_outbound();
            const auto& network_session = apply.lifetimes[*detail::participant_index(Participant::network)];
            if (network_v2 && (!network_session || !network_session->supports_network_v2())) {
                apply.reset(ApplyPhase::unavailable); apply.reason = ApplyReason::missing_session;
                output.outcome = OwnerOutcome::unavailable; publish(std::move(view)); return;
            }
            if (!sessions_live) {
                (void)expire_sessions(Clock::now());
                apply.reset(ApplyPhase::unavailable); apply.reason = ApplyReason::missing_session;
                output.outcome = OwnerOutcome::unavailable; publish(std::move(view)); return;
            }
            const auto id = identities->next();
            if (!id || !valid_owner_id(*id)) { output.outcome = OwnerOutcome::internal_error; return; }
            auto next = apply; next.begin(status.instance, *id, snapshot->version, job.apply_deadline);
            std::array<std::shared_ptr<const ApplyEnvelope>, 2> prepared;
            for (std::size_t i = 0; i < prepared.size(); ++i) {
                prepared[i] = envelope(i, next);
                if (!prepared[i]) {
                    apply.reset(ApplyPhase::unavailable); apply.reason = ApplyReason::dispatch_busy;
                    output.outcome = OwnerOutcome::busy; publish(std::move(view)); return;
                }
            }
            output.version = snapshot->version;
            {
                std::lock_guard lock(outbound_mutex);
                const auto now = Clock::now();
                if (stop.load() || reset_blocked() || lifecycle.load() != OwnerLifecycle::running ||
                    now >= job.deadline || now >= next.deadline) {
                    output.version.reset(); output.outcome = OwnerOutcome::cancelled; return;
                }
                if (!next.sessions_live(now) || (network_v2 && !NetworkWriteBoundary::allowed(&boundary))) {
                    output.version.reset(); output.outcome = OwnerOutcome::unavailable; return;
                }
                apply = std::move(next);
                outbound = std::move(prepared);
            }
            output.apply_id = *id;
            output.outcome = OwnerOutcome::accepted; publish(std::move(view)); return;
        }
        if (job.action == OwnerAction::confirm) {
            if (!snapshot || status.readiness != ConfigReadiness::ready || *job.expected != snapshot->version ||
                apply.phase != ApplyPhase::applied || job.apply_id != apply.id || Clock::now() >= apply.deadline || !apply.sessions_live(Clock::now())) {
                output.outcome = OwnerOutcome::unavailable; return;
            }
            grant = authorize(job);
            if (!grant) { output.outcome = OwnerOutcome::denied; return; }
            if (!grant->confirmation_allowed) { output.outcome = OwnerOutcome::unavailable; return; }
            if (Clock::now() >= job.deadline || Clock::now() >= apply.deadline || stop.load()) { output.outcome = OwnerOutcome::cancelled; return; }
            if (!apply.sessions_live(Clock::now()) || reset_blocked()) { output.outcome = OwnerOutcome::unavailable; return; }
            const NetworkWriteBoundary confirmation{*this, *grant->lease, bundle->network().policy_v2.has_value()};
            const storage::FileOperation confirm_op{std::min(job.deadline, apply.deadline), cancellation.get_token(),
                [](const void* context) noexcept {
                    const auto& check = *static_cast<const NetworkWriteBoundary*>(context);
                    return NetworkWriteBoundary::allowed(context) && check.owner.apply.sessions_live(Clock::now());
                }, &confirmation};
            accept_store(store->mark_confirmed(*job.expected, confirm_op), output); publish(std::move(view)); return;
        }
        output.outcome = OwnerOutcome::invalid;
    }
    void run() noexcept {
        try {
            const auto instance = identities->next();
            if (!instance || !valid_owner_id(*instance)) { throw std::runtime_error("identity unavailable"); }
            status.instance = *instance;
            auto initial_view = std::shared_ptr<OwnerView>(new OwnerView);
            auto opened = store->open(options.binding_id); refresh(opened, {}, true);
            const auto opened_reset = store->verified_reset_state();
            reset_fence.store(reset_intent_possible());
            if (opened_reset && opened_reset->pending) { reset_status(ResetRunPhase::pending); reset_next = Clock::now(); }
            else if (opened_reset && opened_reset->completed) { reset_status(ResetRunPhase::completed); }
            else if (store->reset_state()) { reset_status(ResetRunPhase::blocked, ResetReason::storage); }
            if (options.branches && snapshot) {
                const auto registry=options.branches->inspect({Clock::now()+admission_timeout,cancellation.get_token()});
                if (registry.outcome!=StoreOutcome::not_initialized && (!registry.state || !options.branches->source_allowed(*registry.state,snapshot->version))) {
                    branch_blocked=true;
                }
                observe_registry(registry);
            }
            if (opened.file_error != platform::FileError::none) { primary.store(outcome(opened.outcome)); }
            { std::lock_guard lock(mutex); if (!stop.load()) { lifecycle.store(OwnerLifecycle::running); accepting = true; } }
            publish(std::move(initial_view));
            unsigned control_streak = 0;
            while (!stop.load()) {
                if (!publication_available()) { break; }
                if ((reset_work || reset_fence.load()) && Clock::now() >= reset_next) {
                    reset_next = Clock::now() + reset_poll_interval; pump_reset();
                }
                if (expire_sessions(Clock::now())) { publish(std::shared_ptr<OwnerView>(new OwnerView)); }
                if (apply.phase == ApplyPhase::applying && Clock::now() >= apply.deadline) {
                    auto timer_view = std::shared_ptr<OwnerView>(new OwnerView);
                    if (apply.expire(Clock::now())) { clear_outbound(); publish(std::move(timer_view)); }
                }
                std::optional<Job> job;
                {
                    std::unique_lock lock(mutex);
                    const auto ready = [&] { return stop.load() || mutations.count != 0 || controls.count != 0; };
                    auto wake = Clock::time_point::max();
                    if (apply.phase == ApplyPhase::applying) { wake = apply.deadline; }
                    for (const auto& lifetime : apply.lifetimes) {
                        if (lifetime) { wake = std::min(wake, lifetime->deadline()); }
                    }
                    if (reset_work || reset_fence.load()) { wake = std::min(wake, reset_next); }
                    if (wake != Clock::time_point::max()) { changed.wait_until(lock, wake, ready); }
                    else { changed.wait(lock, ready); }
                    if (stop.load()) { break; }
                    if (controls.count != 0 && (control_streak < 4 || mutations.count == 0)) { job = controls.pop(); ++control_streak; }
                    else if (mutations.count != 0) { job = mutations.pop(); control_streak = 0; }
                }
                if (!job) { continue; }
                OwnerResult result; result.action = job->action;
                std::shared_ptr<OwnerView> view;
                try {
                    // A timer publication may have consumed the last normal revision.
                    if (!publication_available()) { result.outcome = OwnerOutcome::revision_exhausted; }
                    else {
                        view = std::shared_ptr<OwnerView>(new OwnerView);
                        process(*job, result, view);
                    }
                } catch (...) {
                    if (result.outcome != OwnerOutcome::saved && result.outcome != OwnerOutcome::indeterminate) { result.outcome = OwnerOutcome::internal_error; }
                    primary.store(OwnerOutcome::internal_error); lifecycle.store(OwnerLifecycle::failed); stop.store(true);
                }
                if (!job->deferred) {
                    if (job->action == OwnerAction::factory_reset) {
                        track_reset_fence();
                        const auto remaining = reset_requests.fetch_sub(1) - 1;
                        if (remaining == 0 && !reset_fence.load() && view && !stop.load()) { publish(std::move(view)); }
                    }
                    result.store_state = store->state(); result.readiness = status.readiness;
                    if (options.completion_observer) { options.completion_observer->observe(result); }
                    complete(*job, std::move(result)); release_job(*job);
                }
            }
        } catch (...) { primary.store(OwnerOutcome::internal_error); lifecycle.store(OwnerLifecycle::failed); stop.store(true); }
        if (reset_work) {
            OwnerResult result;
            result.outcome = reset_work->intent_established || reset_intent_possible() ? OwnerOutcome::reset_pending : OwnerOutcome::cancelled;
            finish_reset_work(std::move(result), ResetReason::stopped, std::move(stopping_view));
        }
        {
            std::lock_guard lock(mutex); accepting = false;
            if (lifecycle.load() != OwnerLifecycle::failed) { lifecycle.store(OwnerLifecycle::stopping); }
        }
        if (apply.phase == ApplyPhase::applying) { apply.fail(ApplyReason::cancelled); }
        if (valid_owner_id(status.instance) && stopping_view) { publish(std::move(stopping_view)); }
        for (;;) {
            std::optional<Job> job;
            { std::lock_guard lock(mutex); if (controls.count) { job = controls.pop(); } else if (mutations.count) { job = mutations.pop(); } }
            if (!job) { break; }
            if (job->action == OwnerAction::factory_reset) { reset_requests.fetch_sub(1); }
            OwnerResult cancelled; cancelled.action = job->action; cancelled.outcome = OwnerOutcome::cancelled;
            cancelled.store_state = store->state(); cancelled.readiness = status.readiness;
            complete(*job, std::move(cancelled)); release_job(*job);
        }
        { std::unique_lock lock(mutex); changed.wait(lock, [&] { return reservations == 0 && control_credits == 0; }); }
        clear_outbound(); store.reset(); retained.reset();
        if (lifecycle.load() != OwnerLifecycle::failed) { lifecycle.store(OwnerLifecycle::stopped); }
        if (valid_owner_id(status.instance)) { publish(std::move(terminal_view), true); }
        if (options.branches) { options.branches->detach(); }
        pool->attached.store(false);
        { std::lock_guard lock(mutex); exited.store(true); }
        changed.notify_all();
    }
};

ConfigOwner::ConfigOwner(std::unique_ptr<storage::FileConfigStore> store,
    std::shared_ptr<const domain::HardwareProfile> hardware, std::shared_ptr<const OwnerAuthority> authority,
    std::shared_ptr<OwnerResources> resources, OwnerOptions options, std::unique_ptr<OwnerIdentitySource> identities) {
    if (!store || !hardware || !authority || !resources || !binding_name(options.binding_id)) { throw std::invalid_argument("invalid owner dependencies"); }
    impl_ = std::make_unique<Impl>(options.allow_network_v2_lab); impl_->store = std::move(store); impl_->hardware = std::move(hardware);
    impl_->authority = std::move(authority); impl_->pool = resources->state_; impl_->options = std::move(options);
    impl_->identities = identities ? std::move(identities) : std::make_unique<RandomIdentity>();
}
ConfigOwner::~ConfigOwner() { request_stop(); if (impl_->worker.joinable()) { impl_->worker.join(); } }
OwnerOutcome ConfigOwner::start() {
    std::lock_guard lock(impl_->mutex);
    if (impl_->lifecycle.load() != OwnerLifecycle::created) { return OwnerOutcome::invalid; }
    bool expected = false;
    if (!impl_->pool->attached.compare_exchange_strong(expected, true)) { return OwnerOutcome::busy; }
    if (impl_->options.branches && !impl_->options.branches->attach()) { impl_->pool->attached.store(false); return OwnerOutcome::busy; }
    impl_->lifecycle.store(OwnerLifecycle::starting); impl_->exited.store(false);
    try { impl_->worker = std::jthread([p = impl_.get()] { p->run(); }); }
    catch (...) { if (impl_->options.branches) { impl_->options.branches->detach(); } impl_->pool->attached.store(false); impl_->exited.store(true); impl_->lifecycle.store(OwnerLifecycle::failed); impl_->primary.store(OwnerOutcome::internal_error); return OwnerOutcome::internal_error; }
    return OwnerOutcome::accepted;
}
void ConfigOwner::request_stop() noexcept {
    { std::lock_guard lock(impl_->mutex);
      impl_->accepting = false; impl_->stop.store(true);
      const auto life = impl_->lifecycle.load();
      if (life == OwnerLifecycle::created) { impl_->lifecycle.store(OwnerLifecycle::stopping); impl_->lifecycle.store(OwnerLifecycle::stopped); impl_->exited.store(true); }
      else if (life != OwnerLifecycle::failed && life != OwnerLifecycle::stopped) { impl_->lifecycle.store(OwnerLifecycle::stopping); }
    }
    impl_->cancellation.request_stop(); impl_->changed.notify_all();
}
bool ConfigOwner::wait_stopped(Clock::time_point deadline) const {
    std::unique_lock lock(impl_->mutex);
    return impl_->changed.wait_until(lock, deadline, [&] { return impl_->exited.load(); });
}

Submission ConfigOwner::submit(const OwnerRequest& request) { return submit_request(request, false); }
Submission ConfigOwner::factory_reset(const FactoryResetContext& context) {
    OwnerRequest request; request.action = OwnerAction::factory_reset; request.auth = context.auth;
    request.operation_id = context.operation_id; request.trace_id = context.trace_id;
    request.expected = context.expected; request.deadline = context.deadline;
    return submit_request(request, true);
}
Submission ConfigOwner::submit_request(const OwnerRequest& request, bool reset_entry) {
    auto& p = *impl_;
    if (request.storage_inventory && request.action != OwnerAction::inspect_storage) { return {OwnerOutcome::invalid, {}}; }
    if (request.restore_site_storage && request.action != OwnerAction::save) { return {OwnerOutcome::invalid, {}}; }
    if (plan_payload(request.action)!=(request.branch_plan!=nullptr)||
        (request.action==OwnerAction::hold_branch_source?!request.branch_registry_revision:request.branch_registry_revision!=0)) { return {OwnerOutcome::invalid,{}}; }
    const auto submitted_at = Clock::now();
    std::size_t reserved_bytes = 0; bool reserved = false; bool completion_credit = false;
    const bool is_mutation = mutation(request.action);
    try {
        if (request.action == OwnerAction::factory_reset && !reset_entry) { return {OwnerOutcome::invalid, {}}; }
        if (reset_entry && !p.options.reset_environment) { return {OwnerOutcome::unsupported, {}}; }
        if (!valid_owner_id(request.operation_id) || !valid_owner_id(request.trace_id) ||
            (request.expected && !version_valid(*request.expected))) { return {OwnerOutcome::invalid, {}}; }
        const bool needs_expected = request.action == OwnerAction::save || request.action == OwnerAction::upgrade_metadata ||
            request.action == OwnerAction::start_apply || request.action == OwnerAction::confirm || request.action == OwnerAction::factory_reset ||
            request.action == OwnerAction::recover_network || plan_payload(request.action) || request.action==OwnerAction::reconcile_branches;
        if (needs_expected && !request.expected) { return {OwnerOutcome::invalid, {}}; }
        if ((request.action == OwnerAction::recover_network) != (request.recovery_source != nullptr) ||
            (request.recovery_source && !version_valid(*request.recovery_source))) { return {OwnerOutcome::invalid, {}}; }
        if (request.action == OwnerAction::provision && request.expected) { return {OwnerOutcome::invalid, {}}; }
        const bool docs = request.action == OwnerAction::save || request.action == OwnerAction::provision;
        std::array<std::string_view, site_document_names.size()> input;
        std::array<bool, site_document_names.size()> seen{};
        if (docs) {
            if (request.documents.size() < 2 || request.documents.size() > input.size()) { return {OwnerOutcome::invalid, {}}; }
            for (const auto& document : request.documents) {
                const auto i = document_index(document.name);
                if (i == input.size() || seen[i]) { return {OwnerOutcome::invalid, {}}; }
                if (document.bytes.size() > site_document_limits[i]) { return {OwnerOutcome::capacity, {}}; }
                seen[i] = true; input[i] = document.bytes; reserved_bytes += document.bytes.size();
            }
            if (!seen[0] || !seen[1]) { return {OwnerOutcome::invalid, {}}; }
        } else if (!request.documents.empty()) { return {OwnerOutcome::invalid, {}}; }
        const bool session = request.action == OwnerAction::register_session || request.action == OwnerAction::revoke_session;
        if (session && (!request.session || !detail::participant_index(request.session->participant) || !valid_owner_id(request.session->epoch))) { return {OwnerOutcome::invalid, {}}; }
        if (request.session_lifetime && (request.action != OwnerAction::register_session || request.session->participant != Participant::network)) {
            return {OwnerOutcome::invalid, {}};
        }
        if (request.action == OwnerAction::receive_receipt && (!request.receipt || !detail::participant_index(request.receipt->participant) ||
            !valid_owner_id(request.receipt->manager_instance) || !valid_owner_id(request.receipt->apply_id) || !valid_owner_id(request.receipt->session_epoch) ||
            !version_valid(request.receipt->version))) { return {OwnerOutcome::invalid, {}}; }
        if (request.action == OwnerAction::read_view || request.action == OwnerAction::take_apply ||
            static_cast<unsigned>(request.action) > static_cast<unsigned>(OwnerAction::query_branch_maintenance)) { return {OwnerOutcome::invalid, {}}; }
        if (request.branch_plan) {
            const auto encoded=storage::encode_config_branch_plan(*request.branch_plan);
            if (!encoded || (request.action!=OwnerAction::release_branch_source&&
                (request.branch_plan->operation_id!=id_text(request.operation_id)||request.branch_plan->expected_source!=*request.expected)) ||
                (request.action==OwnerAction::release_branch_source&&request.branch_plan->operation_id==id_text(request.operation_id))) { return {OwnerOutcome::invalid,{}}; }
            reserved_bytes=encoded->size();
        }
        if (reset_entry) { reserved_bytes = reset_candidate_bytes; }
        AuthorizationScope scope{request.action, request.expected, request.apply_id, {}};
        scope.restore_site_storage = request.restore_site_storage;
        scope.branch_registry_revision=request.branch_registry_revision;
        scope.recovery_source = request.recovery_source;
        scope.branch_plan=request.branch_plan; scope.branch_operation=request.operation_id;
        scope.branch_trace=request.trace_id;
        if (session) { scope.participant = request.session->participant; scope.participant_epoch = request.session->epoch; }
        if (request.action == OwnerAction::receive_receipt) { scope.participant = request.receipt->participant; scope.participant_epoch = request.receipt->session_epoch; scope.target = &request.receipt->version; scope.apply_id = request.receipt->apply_id; }
        if (!take(p.pool->completions, completion_limit)) { return {OwnerOutcome::busy, {}}; }
        completion_credit = true;
        {
            std::lock_guard lock(p.mutex);
            if (!p.accepting || p.stop.load()) { p.pool->completions.fetch_sub(1); return {OwnerOutcome::unavailable, {}}; }
            if (reset_entry&&p.source_fence.load()) { p.pool->completions.fetch_sub(1); return {OwnerOutcome::busy,{}}; }
            if (p.reset_blocked() && request.action != OwnerAction::factory_reset &&
                (is_mutation || request.action == OwnerAction::start_apply)) { p.pool->completions.fetch_sub(1); return {OwnerOutcome::busy, {}}; }
            if ((is_mutation && p.mutations.count + p.reservations >= mutation_limit) || (!is_mutation && p.control_credits >= control_limit) ||
                reserved_bytes > candidate_limit - p.bytes) { p.pool->completions.fetch_sub(1); return {OwnerOutcome::busy, {}}; }
            if (is_mutation) { ++p.reservations; } else { ++p.control_credits; }
            p.bytes += reserved_bytes; reserved = true;
        }
        auto state = std::make_shared<OperationHandle::State>(p.pool); completion_credit = false;
        auto grant = p.authority->authorize(request.auth, scope);
        if (!grant || !grant_valid(*grant) || (request.recovery_source && !grant->network_recovery_allowed) ||
            ((plan_payload(request.action) || request.action==OwnerAction::reconcile_branches ||
             (request.action==OwnerAction::factory_reset && p.options.branches)) && !branch_grant(*grant)) ||
            (request.branch_plan && !plan_grant(*grant,request.action,*request.branch_plan))) {
            { std::lock_guard lock(p.mutex); p.bytes -= reserved_bytes; if (is_mutation) { --p.reservations; } else { --p.control_credits; } }
            reserved = false; p.changed.notify_all(); return {OwnerOutcome::denied, {}};
        }
        Impl::Job job; job.action = request.action; job.auth = request.auth; job.operation = request.operation_id; job.trace = request.trace_id;
        job.storage_inventory = request.storage_inventory;
        job.restore_site_storage = request.restore_site_storage;
        job.branch_registry_revision=request.branch_registry_revision;
        if (request.branch_plan) { job.branch_plan=*request.branch_plan; }
        job.actor = *parse_owner_id(grant->actor_id); job.source = grant->source; job.apply_id = request.apply_id;
        if (request.expected) { job.expected = *request.expected; }
        if (request.recovery_source) { job.recovery_source = *request.recovery_source; }
        for (std::size_t i = 0; i < input.size(); ++i) { if (docs) { job.documents[i] = input[i]; } }
        job.has_storage = seen[2];
        if (session) { job.session = *request.session; job.session_lifetime = request.session_lifetime; }
        if (request.action == OwnerAction::receive_receipt) { job.receipt = *request.receipt; }
        const auto requested = request.deadline == Clock::time_point{} ? Clock::time_point::max() : request.deadline;
        const auto window=branch_plan_action(request.action) || request.action==OwnerAction::query_branch?
            std::chrono::duration_cast<Clock::duration>(storage::config_branch_prepare_max_window):std::chrono::duration_cast<Clock::duration>(admission_timeout);
        job.deadline = std::min(requested, submitted_at + window); job.apply_deadline = std::min(requested, submitted_at + apply_timeout);
        job.bytes = reserved_bytes; job.is_mutation = is_mutation; job.completion = state;
        {
            std::lock_guard lock(p.mutex);
            if (!p.accepting || p.stop.load() || (reset_entry&&p.source_fence.load()) || (p.reset_blocked() && request.action != OwnerAction::factory_reset &&
                (is_mutation || request.action == OwnerAction::start_apply))) {
                p.bytes -= reserved_bytes; if (is_mutation) { --p.reservations; } else { --p.control_credits; }
                reserved = false; p.changed.notify_all(); return {p.stop.load() ? OwnerOutcome::unavailable : OwnerOutcome::busy, {}};
            }
            if (reset_entry) { p.reset_requests.fetch_add(1); }
            if (is_mutation) { --p.reservations; p.mutations.push(std::move(job)); } else { p.controls.push(std::move(job)); }
            reserved = false;
        }
        OperationHandle handle; handle.state_ = std::move(state); p.changed.notify_one(); return {OwnerOutcome::accepted, std::move(handle)};
    } catch (...) {
        if (completion_credit) { p.pool->completions.fetch_sub(1); }
        if (reserved) { std::lock_guard lock(p.mutex); p.bytes -= reserved_bytes; if (is_mutation) { --p.reservations; } else { --p.control_credits; } }
        p.changed.notify_all();
        return {OwnerOutcome::internal_error, {}};
    }
}
ViewResult ConfigOwner::acquire_view(const AuthContext& auth) const {
    auto& p = *impl_;
    bool credit = false;
    try {
        if (!take(p.pool->views, view_limit)) { return {OwnerOutcome::busy, {}}; }
        credit = true;
        auto grant = p.authority->authorize(auth, {OwnerAction::read_view});
        if (!grant || !grant_valid(*grant)) { p.pool->views.fetch_sub(1); return {OwnerOutcome::denied, {}}; }
        auto view = p.current.load();
        if (!view) { p.pool->views.fetch_sub(1); return {OwnerOutcome::unavailable, {}}; }
        if (p.reset_blocked() && view->authoritative()) { p.pool->views.fetch_sub(1); return {OwnerOutcome::unavailable, {}}; }
        ViewLease lease; lease.pool_ = p.pool; lease.view_ = std::move(view); return {OwnerOutcome::loaded, std::move(lease)};
    } catch (...) { if (credit) { p.pool->views.fetch_sub(1); } return {OwnerOutcome::internal_error, {}}; }
}
ApplyLease ConfigOwner::take_apply(const AuthContext& auth, ParticipantSession session) {
    ApplyLease lease;
    const auto index = detail::participant_index(session.participant);
    if (!index || !valid_owner_id(session.epoch) || impl_->stop.load() || impl_->reset_blocked()||impl_->source_fence.load()) { return lease; }
    if (!take(impl_->pool->apply_reads, control_limit)) { return lease; }
    try {
        AuthorizationScope scope{OwnerAction::take_apply}; scope.participant = session.participant; scope.participant_epoch = session.epoch;
        auto grant = impl_->authority->authorize(auth, scope);
        if (grant && grant_valid(*grant)) {
            std::lock_guard lock(impl_->outbound_mutex);
            auto& queued = impl_->outbound[*index];
            const auto now = Clock::now();
            if (!impl_->stop.load() && impl_->lifecycle.load() == OwnerLifecycle::running && !impl_->reset_blocked()&&!impl_->source_fence.load() &&
                queued && queued->session_epoch() == session.epoch && now < queued->deadline() &&
                detail::lifetimes_live(queued->lifetimes_, now) &&
                (!queued->bundle_->network().policy_v2 || impl_->cow_wan_allowed(&queued->version()))) {
                lease.envelope_ = std::move(queued);
            }
        }
    } catch (...) { }
    impl_->pool->apply_reads.fetch_sub(1);
    return lease;
}
OwnerDiagnostics ConfigOwner::diagnostics() const {
    std::lock_guard lock(impl_->mutex);
    const auto view=impl_->current.load();
    return {impl_->lifecycle.load(), impl_->primary.load(), impl_->exited.load(), impl_->mutations.count + impl_->reservations,
        impl_->controls.count, impl_->bytes, impl_->pool->completions.load(), impl_->pool->views.load(),view?view->status().instance:OwnerId{}};
}
}  // namespace sbk::edge::manager
