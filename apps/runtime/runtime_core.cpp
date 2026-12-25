#include <sbk_edge/runtime/runtime_core.hpp>

#include <algorithm>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace sbk::edge::runtime {
namespace {
using namespace domain;
using namespace platform;
using namespace std::chrono_literals;

bool valid_policy(const RuntimePolicy& policy) {
    return policy.startup_timeout >= 1ms && policy.startup_timeout <= 5s &&
        policy.shutdown_timeout >= 1ms && policy.shutdown_timeout <= 5s &&
        policy.worker.interval >= 1ms && policy.worker.interval <= 1s &&
        policy.worker.probe_timeout >= 1ms && policy.worker.probe_timeout <= 2s &&
        policy.heartbeat_timeout > policy.worker.interval + policy.worker.probe_timeout && policy.heartbeat_timeout <= 5s &&
        policy.monitor_interval >= 1ms && policy.monitor_interval <= 100ms &&
        policy.monitor_interval < policy.heartbeat_timeout && policy.worker.queue_capacity >= 1 &&
        policy.worker.queue_capacity <= 64 && policy.max_workers >= 1 && policy.max_workers <= 128;
}
std::chrono::milliseconds shutdown_budget(const RuntimePolicy& policy) {
    return policy.shutdown_timeout >= 1ms && policy.shutdown_timeout <= 5s ? policy.shutdown_timeout : 2000ms;
}
struct WorkerRecord {
    ResourceKey key;
    bool required{};
    std::shared_ptr<ResourceWorker> worker;
};
struct WorkerFault { ResourceErrorCode reason; bool heartbeat{false}; };
struct ForwardStop {
    std::stop_source source;
    void operator()() const noexcept { source.request_stop(); }
};
bool genuine_fault(const std::optional<ResourceErrorCode>& reason) {
    return reason && reason != ResourceErrorCode::resource_operation_cancelled;
}
RuntimeFailure resolution_failure(const ResolutionReport& report) {
    if (report.batch_error) {
        return {report.batch_error->code == ResourceErrorCode::resource_deadline_exceeded
            ? RuntimeError::startup_timeout : RuntimeError::resolution_failed,
            report.batch_error->resource_key, report.batch_error->code};
    }
    for (const auto& entry : report.entries) {
        if (entry.reason == ResourceErrorCode::physical_resource_conflict ||
            entry.reason == ResourceErrorCode::resolution_contract_violation) {
            return {RuntimeError::resolution_failed, entry.key, entry.reason};
        }
        bool invalid = false;
        switch (entry.outcome) {
            case ResolutionOutcome::resolved:
                invalid = !entry.binding || entry.reason || entry.binding->key != entry.key ||
                    entry.binding->physical_id.value.empty() || entry.binding->backend_context_id == 0;
                break;
            case ResolutionOutcome::unresolved:
                invalid = !entry.reason || entry.binding.has_value();
                if (!invalid && entry.required) { return {RuntimeError::resolution_failed, entry.key, entry.reason}; }
                break;
            case ResolutionOutcome::not_declared:
                invalid = entry.required || entry.reason || entry.binding;
                break;
            default: invalid = true; break;
        }
        if (invalid) {
            return {RuntimeError::resolution_failed, entry.key, ResourceErrorCode::resolution_contract_violation};
        }
    }
    return {RuntimeError::resolution_failed, {}, ResourceErrorCode::resolution_contract_violation};
}
}  // namespace

class RuntimeCore::Impl {
public:
    Impl(RuntimePolicy policy, RuntimeCoreDependencies dependencies)
        : policy_(policy), dependencies_(std::move(dependencies)) {
        state_.simulated = dependencies_.environment == Environment::lab;
    }
    ~Impl() {
        (void)stop();
        join_coordinator();
        // Adapters must honor cancellation. Never detach a worker that may still
        // access its owner; a violating custom adapter cannot be declared stopped.
        for (const auto& record : workers_) { record.worker->request_stop(); record.worker->join(); }
        store_.close();
    }

    RuntimeStartResult start(const std::function<config::ProfileLoadResult()>& load, std::stop_token cancellation) {
        {
            std::lock_guard lock(state_mutex_);
            if (state_.lifecycle != RuntimeLifecycle::created || started_once_) {
                return {false, RuntimeFailure{RuntimeError::invalid_state, {}, {}}};
            }
            started_once_ = true;
            state_.lifecycle = RuntimeLifecycle::starting;
            state_.cleanup_complete = false;
        }
        external_stop_.emplace(cancellation, ForwardStop{stop_});
        const auto deadline = clock_.now() + (valid_policy(policy_) ? policy_.startup_timeout : 0ms);
        try {
            if (!valid_policy(policy_)) { return abort_start({RuntimeError::invalid_policy, {}, {}}); }
            if (stop_.stop_requested()) { return abort_start({RuntimeError::cancelled, {}, {}}); }
            if (!dependencies_.backend || !dependencies_.epochs) {
                return abort_start({RuntimeError::invalid_dependencies, {}, {}});
            }
            auto loaded = load();
            if (loaded.internal_error) { return abort_start({RuntimeError::internal_error, {}, {}}); }
            if (loaded.valid()) {
                if (auto diagnostic = config::check_hardware_capacity(loaded.profile->inventory(), policy_.hardware_capacity)) {
                    loaded.diagnostics.push_back(std::move(*diagnostic));
                }
            }
            if (!loaded.valid()) {
                { std::lock_guard lock(state_mutex_); state_.profile_errors = std::move(loaded.diagnostics); }
                return abort_start({RuntimeError::profile_failed, {}, {}});
            }
            if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
            auto prepared = dependencies_.backend->prepare(*loaded.profile, {clock_, deadline, stop_.get_token()});
            if (prepared.failure) { return abort_start(*prepared.failure); }
            const auto& report = prepared.report;
            if (!report.resolution_allowed()) {
                const auto failure = resolution_failure(report);
                if (failure.detail == ResourceErrorCode::resource_operation_cancelled) {
                    if (const auto interrupted = startup_interruption(deadline)) { return abort_start(*interrupted); }
                }
                return abort_start(failure);
            }
            if (!prepared.resources || !prepared.probe) {
                return abort_start({RuntimeError::invalid_dependencies, {}, {}});
            }
            const auto epoch = dependencies_.epochs->create({clock_, deadline, stop_.get_token()});
            if (!epoch.successful()) {
                if (epoch.error == EpochError::cancelled) {
                    if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
                }
                if (epoch.error == EpochError::deadline_exceeded) {
                    return abort_start({RuntimeError::startup_timeout, {}, ResourceErrorCode::resource_deadline_exceeded});
                }
                return abort_start({RuntimeError::epoch_failed, {}, {}});
            }
            auto built = build_registry(loaded.profile, report, {*epoch.epoch, 1}, dependencies_.environment);
            if (!built.successful()) { return abort_start({RuntimeError::registry_failed, {}, {}}); }
            registry_ = std::move(built.registry);
            const auto resolved_count = std::count_if(registry_->entries().begin(), registry_->entries().end(),
                [](const auto& entry) { return entry.outcome == ResolutionOutcome::resolved; });
            if (static_cast<std::size_t>(resolved_count) > policy_.max_workers) {
                return abort_start({RuntimeError::invalid_policy, {}, {}});
            }
            const auto& resources = prepared.resources;
            const auto& probe = prepared.probe;
            const auto workers = dependencies_.workers ? dependencies_.workers : std::make_shared<ThreadResourceWorkerFactory>();
            for (const auto& entry : registry_->entries()) {
                if (entry.outcome != ResolutionOutcome::resolved) { continue; }
                if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
                try {
                    auto acquired = resources->create(*entry.binding, {clock_, deadline, stop_.get_token()});
                    if (!acquired.successful()) {
                        const auto reason = acquired.error ? acquired.error->code : ResourceErrorCode::resource_initialization_failed;
                        latch(entry.key, reason);
                        if (entry.required && reason != ResourceErrorCode::resource_operation_cancelled) {
                            return abort_start(initialization_failure(entry.key, failures_.at(entry.key).reason, deadline));
                        }
                        if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
                        if (entry.required) { return abort_start({RuntimeError::initialization_failed, entry.key, failures_.at(entry.key).reason}); }
                        continue;
                    }
                    auto worker = workers->create(std::move(acquired.owner), probe, policy_.worker, stop_.get_token());
                    if (!worker) { throw std::runtime_error("Worker creation failed."); }
                    auto shared = std::shared_ptr<ResourceWorker>(std::move(worker));
                    {
                        std::lock_guard lock(state_mutex_);
                        workers_.push_back({entry.key, entry.required, shared});
                    }
                    if (!shared->start()) {
                        const auto reason = shared->observation().status.reason;
                        if (genuine_fault(reason)) {
                            latch(entry.key, *reason);
                            if (entry.required) {
                                return abort_start(initialization_failure(entry.key, failures_.at(entry.key).reason, deadline));
                            }
                        }
                        if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
                        latch(entry.key, reason.value_or(ResourceErrorCode::resource_initialization_failed));
                        if (entry.required) { return abort_start({RuntimeError::initialization_failed, entry.key, failures_.at(entry.key).reason}); }
                    }
                } catch (...) {
                    latch(entry.key, ResourceErrorCode::resource_initialization_failed);
                    if (entry.required) { return abort_start({RuntimeError::initialization_failed, entry.key, failures_.at(entry.key).reason}); }
                    if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
                }
            }
            while (true) {
                if (stop_.stop_requested()) { return abort_start({RuntimeError::cancelled, {}, {}}); }
                bool pending = false;
                // Bootstrap has finished adding workers; the collection stays
                // frozen for this instance. Diagnostics still copies under lock.
                for (const auto& record : workers_) {
                    const auto observed = record.worker->observation();
                    if (observed.status.reason || observed.finished) {
                        if (genuine_fault(observed.status.reason)) {
                            latch(record.key, *observed.status.reason);
                            if (record.required) {
                                return abort_start(initialization_failure(record.key, failures_.at(record.key).reason, deadline));
                            }
                        }
                        if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
                        latch(record.key, observed.status.reason.value_or(ResourceErrorCode::resource_initialization_failed));
                        if (record.required) { return abort_start({RuntimeError::initialization_failed, record.key, failures_.at(record.key).reason}); }
                    } else if (record.required && observed.completed == 0) { pending = true; }
                }
                if (!pending) { break; }
                if (clock_.now() >= deadline) { return abort_start({RuntimeError::startup_timeout, {}, ResourceErrorCode::resource_deadline_exceeded}); }
                pause(std::min(deadline, clock_.now() + policy_.monitor_interval));
            }
            if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
            auto update = collect(false);
            if (const auto failure = required_failure(update)) {
                if (!genuine_fault(failure->detail)) {
                    if (const auto interruption = startup_interruption(deadline)) { return abort_start(*interruption); }
                }
                return abort_start(*failure);
            }
            update.lifecycle = aggregate(update);
            // The monitor waits for startup_finished. It cannot publish or clean
            // workers concurrently with an uncommitted/failed startup.
            coordinator_ = std::jthread([this] { coordinate(); });
            if (const auto failure = startup_interruption(deadline)) { return abort_start(*failure); }
            if (store_.publish_initial(registry_, update, clock_.now())) {
                return abort_start({RuntimeError::publish_failed, {}, {}});
            }
            {
                std::lock_guard lock(state_mutex_);
                committed_ = true;
                state_.lifecycle = update.lifecycle;
                state_.startup_finished = true;
            }
            wake_.notify_all();
            return {true, std::nullopt};
        } catch (...) {
            return abort_start({RuntimeError::internal_error, {}, {}});
        }
    }

    void request_stop() noexcept { stop_.request_stop(); wake_.notify_all(); }
    bool stop() {
        request_stop();
        {
            std::unique_lock lock(state_mutex_);
            if (!started_once_) {
                started_once_ = true;
                state_.lifecycle = RuntimeLifecycle::stopped;
                state_.startup_finished = true;
                state_.cleanup_complete = true;
                terminal_ = true;
            }
            if (!wake_.wait_until(lock, clock_.now() + shutdown_budget(policy_),
                    [this] { return state_.startup_finished && terminal_; })) {
                if (state_.lifecycle == RuntimeLifecycle::stopped && state_.cleanup_complete) { return true; }
                return false;
            }
        }
        join_coordinator();
        std::lock_guard lock(state_mutex_);
        return state_.cleanup_complete;
    }
    RuntimeLifecycle lifecycle() const {
        std::lock_guard lock(state_mutex_);
        return state_.lifecycle;
    }
    RuntimeDiagnostics diagnostics() const {
        RuntimeDiagnostics result;
        { std::lock_guard lock(state_mutex_); result = state_; }
        for (const auto& record : records()) { result.workers.push_back(record.worker->observation()); }
        return result;
    }
    std::shared_ptr<const HardwareViewEnvelope> view() const noexcept { return store_.acquire(); }
    std::shared_ptr<const HardwareViewEnvelope> view(RegistryVersion expected) const noexcept { return store_.acquire(expected); }
    ProbeEnqueueResult enqueue(const ResourceKey& key, MonotonicTime deadline) {
        std::shared_ptr<ResourceWorker> worker;
        {
            std::lock_guard lock(state_mutex_);
            if ((state_.lifecycle != RuntimeLifecycle::running && state_.lifecycle != RuntimeLifecycle::degraded) || stop_.stop_requested()) {
                return ProbeEnqueueResult::stopped;
            }
            const auto found = std::find_if(workers_.begin(), workers_.end(), [&](const auto& record) { return record.key == key; });
            if (found != workers_.end()) { worker = found->worker; }
        }
        return worker ? worker->enqueue_probe(deadline) : ProbeEnqueueResult::stopped;
    }
private:
    std::vector<WorkerRecord> records() const {
        std::lock_guard lock(state_mutex_);
        return workers_;
    }
    void latch(const ResourceKey& key, ResourceErrorCode reason, bool heartbeat = false) {
        failures_.try_emplace(key, WorkerFault{reason, heartbeat});
    }
    RuntimeFailure initialization_failure(const ResourceKey& key, ResourceErrorCode reason,
                                          MonotonicTime deadline) const {
        return {reason == ResourceErrorCode::resource_deadline_exceeded && clock_.now() >= deadline
            ? RuntimeError::startup_timeout : RuntimeError::initialization_failed, key, reason};
    }
    std::optional<RuntimeFailure> startup_interruption(MonotonicTime deadline) const {
        if (stop_.stop_requested()) { return RuntimeFailure{RuntimeError::cancelled, {}, {}}; }
        if (clock_.now() >= deadline) { return RuntimeFailure{RuntimeError::startup_timeout, {}, ResourceErrorCode::resource_deadline_exceeded}; }
        return std::nullopt;
    }
    void pause(MonotonicTime until) {
        std::unique_lock lock(state_mutex_);
        wake_.wait_until(lock, until, [this] { return stop_.stop_requested(); });
    }
    StatusUpdate collect(bool stopped) {
        auto update = initial_status(*registry_, clock_.now());
        // Only bootstrap mutates workers_, before any call to collect().
        for (const auto& record : workers_) {
            const auto observed = record.worker->observation();
            // initial_status preserves the immutable registry's key order.
            auto found = std::lower_bound(update.resources.begin(), update.resources.end(), record.key,
                [](const auto& resource, const auto& key) { return resource.key < key; });
            if (found == update.resources.end() || found->key != record.key || observed.status.key != record.key) {
                throw std::runtime_error("Invalid worker observation identity.");
            }
            *found = observed.status;
            if (observed.status.reason) { latch(record.key, *observed.status.reason); }
            if (observed.finished) {
                record.worker->join();
                if (!stop_.stop_requested() && !observed.status.reason) {
                    latch(record.key, ResourceErrorCode::resource_unavailable);
                }
            }
            const auto progress_anchor = observed.status.last_progress_at.value_or(observed.status.observed_at);
            if (!stopped && !observed.finished &&
                clock_.now() - progress_anchor > policy_.heartbeat_timeout) {
                latch(record.key, ResourceErrorCode::resource_deadline_exceeded, true);
                record.worker->request_stop();
            }
        }
        const auto now = clock_.now();
        update.observed_at = now;
        for (auto& resource : update.resources) {
            const auto failed = failures_.find(resource.key);
            if (failed != failures_.end()) {
                resource.health = ResourceHealth::failed;
                resource.reason = failed->second.reason;
                resource.ethernet.reset();
                if (failed->second.heartbeat) { resource.availability = Availability::unknown; }
                resource.observed_at = now;
            }
            if (stopped && resource.health != ResourceHealth::not_applicable) {
                resource.health = ResourceHealth::stopped;
                resource.ethernet.reset();
                resource.observed_at = now;
            }
        }
        return update;
    }
    std::optional<RuntimeFailure> required_failure(const StatusUpdate& update, bool shutting_down = false) const {
        for (const auto& resource : update.resources) {
            const auto* entry = registry_->find(resource.key);
            if (!entry) { return RuntimeFailure{RuntimeError::publish_failed, {}, {}}; }
            if (entry->required && resource.health != ResourceHealth::healthy) {
                const bool clean_stop = (!resource.reason && resource.health == ResourceHealth::stopped) ||
                    (resource.reason == ResourceErrorCode::resource_operation_cancelled &&
                     (resource.health == ResourceHealth::failed || resource.health == ResourceHealth::stopped));
                if (shutting_down && clean_stop) { continue; }
                const auto fault = failures_.find(resource.key);
                return RuntimeFailure{fault != failures_.end() && fault->second.heartbeat
                    ? RuntimeError::heartbeat_expired : RuntimeError::worker_failed, resource.key, resource.reason};
            }
        }
        return std::nullopt;
    }
    RuntimeLifecycle aggregate(const StatusUpdate& update) const {
        return std::any_of(update.resources.begin(), update.resources.end(), [](const auto& resource) {
            return resource.health != ResourceHealth::healthy && resource.health != ResourceHealth::not_applicable;
        }) ? RuntimeLifecycle::degraded : RuntimeLifecycle::running;
    }
    bool cleanup_workers() {
        request_stop();
        const auto deadline = clock_.now() + shutdown_budget(policy_);
        bool complete = true;
        // Only bootstrap mutates this collection; cleanup is reached after it
        // stops adding workers. Avoid allocating a copy on the failure path.
        for (const auto& record : workers_) {
            record.worker->request_stop();
            if (record.worker->wait_stopped(deadline)) { record.worker->join(); }
            else { complete = false; }
        }
        return complete;
    }
    RuntimeStartResult abort_start(RuntimeFailure failure) {
        const bool complete = cleanup_workers();
        if (failure.code == RuntimeError::cancelled) {
            // A required probe may report its genuine result while cleanup is
            // joining it. Only cancellation without a real fault is a clean stop.
            try {
                for (const auto& record : workers_) {
                    if (!record.required) { continue; }
                    const auto observed = record.worker->observation();
                    if (genuine_fault(observed.status.reason)) {
                        failure = {RuntimeError::initialization_failed, record.key, observed.status.reason};
                        break;
                    }
                }
            } catch (...) { failure = {RuntimeError::internal_error, {}, {}}; }
        }
        {
            std::lock_guard lock(state_mutex_);
            state_.failure = failure;
            if (!complete) { state_.cleanup_failure = RuntimeFailure{RuntimeError::shutdown_timeout, {}, {}}; }
            state_.lifecycle = failure.code == RuntimeError::cancelled && complete ? RuntimeLifecycle::stopped : RuntimeLifecycle::failed;
            state_.cleanup_complete = complete;
            state_.startup_finished = true;
            terminal_ = true;
        }
        wake_.notify_all();
        join_coordinator();
        return {false, failure};
    }
    void publish_view(const StatusUpdate& update) {
        const auto old = store_.acquire();
        if (!old || store_.update_status(update, old->status().revision(), clock_.now())) {
            throw std::runtime_error("Status publication failed.");
        }
    }
    void publish_progress(StatusUpdate update, RuntimeLifecycle lifecycle) {
        update.lifecycle = lifecycle;
        publish_view(update);
        std::lock_guard lock(state_mutex_);
        state_.lifecycle = lifecycle;
    }
    void coordinate() noexcept {
        {
            std::unique_lock lock(state_mutex_);
            wake_.wait(lock, [this] { return state_.startup_finished; });
            if (!committed_) { return; }
        }
        std::optional<RuntimeFailure> failure;
        try {
            while (!stop_.stop_requested()) {
                pause(clock_.now() + policy_.monitor_interval);
                if (stop_.stop_requested()) { break; }
                auto update = collect(false);
                // Stop may arrive while collect() observes a worker that has
                // already stopped. Keep genuine faults, but do not classify
                // clean shutdown/cancellation observations as device failures.
                const bool shutting_down = stop_.stop_requested();
                failure = required_failure(update, shutting_down);
                if (failure) { break; }
                if (shutting_down) { break; }
                const auto lifecycle = aggregate(update);
                publish_progress(std::move(update), lifecycle);
            }
            auto stopping = collect(false);
            if (!failure) { failure = required_failure(stopping, true); }
            publish_progress(std::move(stopping), RuntimeLifecycle::stopping);
        } catch (...) {
            if (!failure) { failure = RuntimeFailure{RuntimeError::publish_failed, {}, {}}; }
        }
        const bool complete = cleanup_workers();
        if (!complete && !failure) { failure = RuntimeFailure{RuntimeError::shutdown_timeout, {}, {}}; }
        try {
            auto terminal = collect(complete);
            if (!failure) { failure = required_failure(terminal, true); }
            terminal.lifecycle = failure ? RuntimeLifecycle::failed : RuntimeLifecycle::stopped;
            publish_view(terminal);
        }
        catch (...) {
            if (!failure) { failure = RuntimeFailure{RuntimeError::publish_failed, {}, {}}; }
            store_.close();
        }
        {
            std::lock_guard lock(state_mutex_);
            // Publish terminal diagnostics together, after the view has been committed or closed.
            state_.failure = failure;
            if (!complete) { state_.cleanup_failure = RuntimeFailure{RuntimeError::shutdown_timeout, {}, {}}; }
            state_.lifecycle = failure ? RuntimeLifecycle::failed : RuntimeLifecycle::stopped;
            state_.cleanup_complete = complete;
            terminal_ = true;
        }
        wake_.notify_all();
    }
    void join_coordinator() {
        std::lock_guard join(join_mutex_);
        if (coordinator_.joinable()) { coordinator_.join(); }
    }

    const RuntimePolicy policy_;
    const RuntimeCoreDependencies dependencies_;
    SteadyClock clock_;
    std::stop_source stop_;
    mutable std::mutex state_mutex_;
    std::mutex join_mutex_;
    std::condition_variable wake_;
    RuntimeDiagnostics state_;
    bool started_once_{false};
    bool committed_{false};
    bool terminal_{false};
    std::vector<WorkerRecord> workers_;
    std::map<ResourceKey, WorkerFault> failures_;
    std::shared_ptr<const HardwareRegistry> registry_;
    HardwareRegistryStore store_;
    std::optional<std::stop_callback<ForwardStop>> external_stop_;
    std::jthread coordinator_;
};

RuntimeCore::RuntimeCore(RuntimePolicy policy, RuntimeCoreDependencies dependencies)
    : impl_(std::make_unique<Impl>(policy, std::move(dependencies))) {}
RuntimeCore::~RuntimeCore() = default;
RuntimeStartResult RuntimeCore::start(const std::filesystem::path& path, std::stop_token cancellation) {
    return impl_->start([&path] { return config::HardwareConfigLoader{}.load_profile_file(path); }, cancellation);
}
RuntimeStartResult RuntimeCore::start_profile(std::shared_ptr<const HardwareProfile> profile, std::stop_token cancellation) {
    return impl_->start([profile = std::move(profile)] { return config::ProfileLoadResult{profile, {}, {}}; }, cancellation);
}
void RuntimeCore::request_stop() noexcept { impl_->request_stop(); }
bool RuntimeCore::stop() { return impl_->stop(); }
RuntimeLifecycle RuntimeCore::lifecycle() const { return impl_->lifecycle(); }
RuntimeDiagnostics RuntimeCore::diagnostics() const { return impl_->diagnostics(); }
std::shared_ptr<const HardwareViewEnvelope> RuntimeCore::view() const noexcept { return impl_->view(); }
std::shared_ptr<const HardwareViewEnvelope> RuntimeCore::view(RegistryVersion expected) const noexcept { return impl_->view(expected); }
ProbeEnqueueResult RuntimeCore::request_probe(const ResourceKey& key, MonotonicTime deadline) { return impl_->enqueue(key, deadline); }

}  // namespace sbk::edge::runtime
