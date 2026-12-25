#include <sbk_edge/manager/time_owner.hpp>
#include <sbk_edge/platform/file_input.hpp>
#include <sbk_edge/platform/linux/runtime_identity.hpp>
#include <sbk_edge/platform/linux/time_source.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace sbk::edge::manager::development {
namespace {
using Clock = TimeOwner::Clock;
using storage::StoreOutcome;
using namespace std::chrono_literals;
OwnerId identity() {
    platform::linux::LinuxRuntimeEpochProvider identities; platform::SteadyClock clock;
    const auto epoch = identities.create({clock, clock.now() + 100ms, {}});
    if (!epoch.successful()) { throw std::runtime_error("time_epoch"); }
    constexpr char alphabet[] = "0123456789abcdef"; std::string text; text.reserve(32);
    for (auto byte : epoch.epoch->bytes) { text += alphabet[byte >> 4U]; text += alphabet[byte & 15U]; }
    const auto value = parse_owner_id(text); if (!value) { throw std::runtime_error("time_epoch"); } return *value;
}
bool valid_version(const storage::ConfigVersion& v) {
    return v.binding_id == time_policy_binding && v.revision && parse_owner_id(v.store_id) && parse_owner_id(v.config_epoch) && parse_owner_id(v.generation_id);
}
TimePolicyOutcome mapped(StoreOutcome value) {
    switch (value) {
    case StoreOutcome::loaded: return TimePolicyOutcome::loaded;
    case StoreOutcome::saved: return TimePolicyOutcome::saved;
    case StoreOutcome::no_change: return TimePolicyOutcome::no_change;
    case StoreOutcome::conflict: return TimePolicyOutcome::conflict;
    case StoreOutcome::invalid_input: return TimePolicyOutcome::invalid;
    case StoreOutcome::unsupported: return TimePolicyOutcome::unsupported;
    case StoreOutcome::capacity: return TimePolicyOutcome::capacity;
    case StoreOutcome::cancelled: return TimePolicyOutcome::cancelled;
    case StoreOutcome::commit_indeterminate: return TimePolicyOutcome::indeterminate;
    case StoreOutcome::revision_exhausted: return TimePolicyOutcome::exhausted;
    default: return TimePolicyOutcome::unavailable;
    }
}
bool same_source(const config::TimePolicySettings& a, const config::TimePolicySettings& b) {
    return a.backend == b.backend && a.chronyc == b.chronyc && a.monitor_port == b.monitor_port && a.fixture_utc_ms == b.fixture_utc_ms;
}
std::filesystem::path rtc(const domain::HardwareProfile& hardware) {
    for (const auto& peripheral : hardware.inventory().peripherals) {
        if (peripheral.kind == "rtc" && peripheral.present && peripheral.adapter == "linux_rtc") { return peripheral.device; }
    }
    return {};
}
TimePolicyReply reply(TimePolicyOutcome outcome) { TimePolicyReply result; result.outcome = outcome; return result; }
}  // namespace
class TimeOwner::Impl {
public:
    enum class Mode { sync, lost, jump, suspend, invalid, rtc, rtc_bad };
    enum class Action { save, reconcile, inspect };
    struct Job {
        Action action;
        TimeRequestContext context;
        std::string bytes, operation_id;
        std::optional<storage::ConfigVersion> expected;
        storage::ChangeContext change;
        std::promise<TimePolicyReply> promise;
        bool mutation_entered{};
        bool storage_inventory{};
    };
    struct Guard {
        const std::atomic_bool& closing;
        std::stop_token owner_stop, request_stop;
        std::shared_ptr<const AdmissionLease> lease;
        bool valid() const noexcept {
            return !closing.load() && !owner_stop.stop_requested() && !request_stop.stop_requested() && lease && lease->valid() &&
                !closing.load() && !owner_stop.stop_requested() && !request_stop.stop_requested();
        }
        static bool admitted(const void* value) noexcept { return static_cast<const Guard*>(value)->valid(); }
    };
    const bool managed;
    const OwnerId instance = identity();
    const domain::Environment environment;
    const std::filesystem::path rtc_path;
    std::optional<ManagedTimeOptions> options;
    std::shared_ptr<const config::TimePolicyDocument> configuration;
    std::optional<storage::ConfigVersion> applied_version;
    std::unique_ptr<time::Coordinator> coordinator;
    TimeObservationSource source;
    ConfigCatalogPool pool;
    std::uint64_t sequence{};
    std::atomic<Mode> mode{Mode::sync};
    std::atomic_bool fixture_enabled{};
    std::atomic<std::shared_ptr<const time::Snapshot>> snapshot;
    std::atomic<std::shared_ptr<const TimePolicyStatus>> status;
    const std::shared_ptr<const TimePolicyStatus> stopped_status, failed_status, unavailable_status;
    std::mutex mutex, lifecycle;
    std::condition_variable_any wake;
    std::array<std::unique_ptr<Job>, 4> queue;
    std::size_t head{}, tail{}, queued{}, outstanding{};
    bool started{}, stopping{};
    bool recovery_required{};  // Worker only; never cleared by reading a cached view.
    std::atomic_bool closing{};
    std::stop_source lifetime;
    std::jthread worker;

    std::shared_ptr<const TimePolicyStatus> terminal(TimePolicyPhase phase) const {
        auto value = std::make_shared<TimePolicyStatus>(); value->managed = managed; value->instance = instance; value->phase = phase;
        return value;
    }
    Impl(const std::filesystem::path& path, const domain::HardwareProfile& hardware)
        : managed(false), environment(hardware.inventory().environment), rtc_path(rtc(hardware)),
          stopped_status(terminal(TimePolicyPhase::stopped)), failed_status(terminal(TimePolicyPhase::failed)),
          unavailable_status(terminal(TimePolicyPhase::unavailable)) {
        const auto input = platform::read_regular_file(path, config::time_policy_max_bytes);
        if (!input.successful()) { throw std::invalid_argument("time_policy_file"); }
        const auto loaded = config::parse_time_policy(input.bytes, environment);
        if (!loaded.valid()) { throw std::invalid_argument("time_policy_invalid"); }
        configuration = loaded.document; fixture_enabled.store(configuration->settings().backend == config::TimeBackend::fixture);
        refresh(StoreOutcome::not_initialized);
    }
    explicit Impl(ManagedTimeOptions value)
        : managed(true), environment(value.hardware ? value.hardware->inventory().environment : domain::Environment::production),
          rtc_path(value.hardware ? rtc(*value.hardware) : std::filesystem::path{}), options(std::move(value)),
          stopped_status(terminal(TimePolicyPhase::stopped)), failed_status(terminal(TimePolicyPhase::failed)),
          unavailable_status(terminal(TimePolicyPhase::unavailable)) {
        const auto& settings = *options;
        if (!settings.hardware || !settings.repository || !settings.startup_admission || !parse_owner_id(settings.expected_store_id) ||
            !parse_owner_id(settings.expected_config_epoch) || (settings.observation_factory && environment != domain::Environment::lab)) { throw std::invalid_argument("time_owner_options"); }
        if (settings.bootstrap && (settings.bootstrap->bytes.size() > config::time_policy_max_bytes ||
            settings.bootstrap->enrollment.store_id != settings.expected_store_id || settings.bootstrap->enrollment.config_epoch != settings.expected_config_epoch)) {
            throw std::invalid_argument("time_owner_bootstrap");
        }
        if (settings.bootstrap && !settings.bootstrap->seed_file.empty()) {
            const auto& seed = settings.bootstrap->seed_file;
            if (!settings.bootstrap->bytes.empty() || !seed.is_absolute() || seed != seed.lexically_normal() || seed.native().find('\0') != std::string::npos) {
                throw std::invalid_argument("time_owner_bootstrap");
            }
        }
        status.store(terminal(TimePolicyPhase::starting));
    }
    bool matches(const std::shared_ptr<const StoredTimePolicy>& value) const {
        return value && value->metadata.version.store_id == options->expected_store_id &&
            value->metadata.version.config_epoch == options->expected_config_epoch && value->metadata.hardware_profile_digest == options->hardware->sha256();
    }
    void publish(std::shared_ptr<const TimePolicyStatus> value) {
        std::lock_guard lock(mutex); if (!stopping && !closing.load()) { status.store(std::move(value)); }
    }
    void refresh(StoreOutcome outcome) {
        auto value = std::make_shared<TimePolicyStatus>(); value->managed = managed; value->instance = instance; value->storage_outcome = outcome;
        value->applied_version = applied_version;
        if (configuration) { value->applied_sha256 = configuration->sha256(); }
        if (!managed) { value->phase = TimePolicyPhase::raw; }
        else {
            const auto current = options->repository->current();
            if (!matches(current)) { value->phase = TimePolicyPhase::unavailable; if (current) { value->storage_outcome = StoreOutcome::conflict; } }
            else {
                value->persisted_version = current->metadata.version;
                value->phase = !applied_version || recovery_required ? TimePolicyPhase::unavailable :
                    (applied_version == value->persisted_version ? TimePolicyPhase::ready : TimePolicyPhase::pending_restart);
            }
        }
        publish(std::move(value));
    }
    static std::int64_t milliseconds() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }
    void activate() {
        const auto& settings = configuration->settings();
        if (managed && options->observation_factory) { source = options->observation_factory(settings); }
        else if (settings.backend == config::TimeBackend::linux_clock) {
            auto observer = std::make_shared<platform::linux::LinuxTimeSource>(platform::linux::TimeSourceConfig{settings.chronyc, rtc_path, settings.monitor_port});
            source = [observer] { return observer->sample(); };
        } else {
            const auto start_ms = milliseconds();
            source = [this, start_ms, applied = Mode::sync, wall_offset = std::int64_t{}, boot_offset = std::int64_t{}]() mutable {
                const auto next = mode.load();
                if (next != applied) {
                    if (next == Mode::jump) { wall_offset += 60000; }
                    if (next == Mode::suspend) { boot_offset += 5000; wall_offset += 5000; }
                    applied = next;
                }
                const auto now = milliseconds();
                time::Observation observation{now, now + boot_offset, configuration->settings().fixture_utc_ms + now - start_ms + wall_offset,
                    next != Mode::invalid, false, false, {}, {}};
                if (next == Mode::sync || next == Mode::jump || next == Mode::suspend) {
                    observation.kernel_synchronized = true;
                    observation.ntp = time::Tracking{observation.utc_ms - 100, 2, 1.0, 0.1, true, true};
                }
                if (next == Mode::rtc || next == Mode::rtc_bad) { observation.rtc_utc_ms = observation.utc_ms; observation.rtc_voltage_ok = next == Mode::rtc; }
                return observation;
            };
        }
        if (!source) { throw std::runtime_error("time_source"); }
        coordinator = std::make_unique<time::Coordinator>(settings.policy, std::string(id_text(instance)));
        fixture_enabled.store(settings.backend == config::TimeBackend::fixture && !(managed && options->observation_factory));
    }
    void bootstrap() {
        if (!managed) { activate(); return; }
        Guard guard{closing, lifetime.get_token(), {}, options->startup_admission};
        storage::FileOperation operation{Clock::now() + 5s, lifetime.get_token(), Guard::admitted, &guard};
        auto result = options->repository->open(operation);
        if (result.outcome == StoreOutcome::not_initialized && options->bootstrap) {
            const auto& seed = *options->bootstrap;
            if (seed.seed_file.empty()) { result = options->repository->enroll(seed.bytes, seed.enrollment, operation); }
            else {
                const auto input = platform::read_regular_file(seed.seed_file, config::time_policy_max_bytes);
                if (input.successful()) { result = options->repository->enroll(input.bytes, seed.enrollment, operation); }
                else { refresh(StoreOutcome::invalid_input); return; }
            }
        }
        if (matches(result.current) && guard.valid() && Clock::now() < operation.deadline) {
            configuration = result.current->document; activate();
            if (guard.valid() && Clock::now() < operation.deadline) { applied_version = result.current->metadata.version; }
            else { coordinator.reset(); source = {}; configuration.reset(); fixture_enabled.store(false); }
        }
        refresh(result.outcome);
    }
    TimePolicyOutcome check(const TimeRequestContext& context) const noexcept {
        if (closing.load() || lifetime.stop_requested()) { return TimePolicyOutcome::stopped; }
        if (context.stop.stop_requested()) { return TimePolicyOutcome::cancelled; }
        if (Clock::now() >= context.deadline) { return TimePolicyOutcome::expired; }
        if (!context.admission || !context.admission->valid()) { return TimePolicyOutcome::denied; }
        if (closing.load()) { return TimePolicyOutcome::stopped; }
        if (context.stop.stop_requested()) { return TimePolicyOutcome::cancelled; }
        return Clock::now() >= context.deadline ? TimePolicyOutcome::expired : TimePolicyOutcome::accepted;
    }
    TimePolicyReply process(Job& job) {
        const auto allowed = check(job.context); if (allowed != TimePolicyOutcome::accepted) { return reply(allowed); }
        Guard guard{closing, lifetime.get_token(), job.context.stop, job.context.admission};
        storage::FileOperation operation{job.context.deadline, lifetime.get_token(), Guard::admitted, &guard};
        if (job.action == Action::reconcile) {
            auto result = options->repository->reconcile(operation);
            recovery_required = result.outcome != StoreOutcome::loaded || !matches(result.current); refresh(result.outcome);
            if (result.current && !matches(result.current)) { return reply(TimePolicyOutcome::conflict); }
            return {mapped(result.outcome), result.outcome, std::move(result.operation_version), {}};
        }
        const auto current = options->repository->current();
        if (recovery_required || !matches(current) || !configuration || !applied_version) { return reply(TimePolicyOutcome::unavailable); }
        if (job.action == Action::save) {
            const auto loaded = config::parse_time_policy(job.bytes, environment);
            if (!loaded.valid()) {
                if (loaded.error == config::TimePolicyError::capacity) { return reply(TimePolicyOutcome::capacity); }
                if (loaded.error == config::TimePolicyError::unsupported_version) { return reply(TimePolicyOutcome::unsupported); }
                return reply(loaded.error == config::TimePolicyError::hash_failed ? TimePolicyOutcome::failed : TimePolicyOutcome::invalid);
            }
            if (!same_source(configuration->settings(), loaded.document->settings())) { return reply(TimePolicyOutcome::unsupported); }
            job.mutation_entered = true;
            auto result = options->repository->save(job.bytes, *job.expected, job.operation_id, job.change, operation, &*applied_version);
            refresh(result.outcome);
            return {mapped(result.outcome), result.outcome, std::move(result.operation_version), {}};
        }
        if (current->metadata.version != *applied_version) { return reply(TimePolicyOutcome::unavailable); }
        if (job.expected && current->metadata.version != *job.expected) { return reply(TimePolicyOutcome::conflict); }
        if (sequence == std::numeric_limits<std::uint64_t>::max()) { return reply(TimePolicyOutcome::exhausted); }
        auto sampled = Clock::now();
        std::optional<storage::ConfigInventorySummary> inventory;
        if (job.storage_inventory) {
            const auto actual = options->repository->inspect_storage(current->metadata.version, operation);
            if (!actual.inventory) { refresh(actual.outcome); return reply(mapped(actual.outcome)); }
            inventory = storage::summarize_config_inventory(*actual.inventory);
            if (!inventory) { return reply(TimePolicyOutcome::unsupported); }
            sampled = inventory->sampled_at;
        }
        auto sample = pool.make(instance, sequence + 1, sampled, current->metadata, std::move(inventory));
        if (!sample) { return reply(TimePolicyOutcome::busy); }
        const auto final = check(job.context); if (final != TimePolicyOutcome::accepted) { return reply(final); }
        if (sample->inventory && Clock::now() >= sample->inventory->valid_until) { return reply(TimePolicyOutcome::expired); }
        ++sequence;
        return {TimePolicyOutcome::loaded, StoreOutcome::loaded, current->metadata.version, std::move(sample)};
    }
    std::unique_ptr<Job> pop() {
        std::lock_guard lock(mutex);
        if (stopping || !queued) { return {}; }
        auto job = std::move(queue[head]); head = (head + 1) % queue.size(); --queued; return job;
    }
    TimePolicyReply exception_reply(const Job& job, TimePolicyOutcome before_effect) noexcept {
        if (job.action != Action::inspect) {
            // A status allocation can fail after the durable call returned. Do
            // not acknowledge "capacity/no effect" once mutation was entered.
            recovery_required = true; publish(unavailable_status);
        }
        auto result = reply(job.mutation_entered ? TimePolicyOutcome::indeterminate : before_effect);
        if (job.mutation_entered) { result.storage_outcome = StoreOutcome::commit_indeterminate; }
        return result;
    }
    void finish(Job& job, TimePolicyReply result) noexcept {
        // Admission callbacks are external code and must run outside the queue lock.
        const bool admitted = job.context.admission && job.context.admission->valid();
        std::lock_guard lock(mutex);
        const bool cancelled = closing.load() || stopping || !admitted || job.context.stop.stop_requested() || Clock::now() >= job.context.deadline;
        if (cancelled) {
            const bool written = job.action == Action::save && (result.outcome == TimePolicyOutcome::saved || result.outcome == TimePolicyOutcome::no_change || result.outcome == TimePolicyOutcome::indeterminate);
            result.outcome = written ? TimePolicyOutcome::indeterminate :
                (closing.load() || stopping || job.context.stop.stop_requested() ? TimePolicyOutcome::cancelled :
                 (Clock::now() >= job.context.deadline ? TimePolicyOutcome::expired : TimePolicyOutcome::denied));
            result.catalog.reset();
            if (written) {
                result.storage_outcome = StoreOutcome::commit_indeterminate; recovery_required = true;
                if (!stopping && !closing.load()) { status.store(unavailable_status); }
            }
        }
        try { job.promise.set_value(std::move(result)); } catch (...) {}
        --outstanding;
    }
    void close(bool failed) noexcept {
        if (closing.exchange(true)) { return; }
        std::array<std::unique_ptr<Job>, 4> pending;
        {
            std::lock_guard lock(mutex); stopping = true;
            for (std::size_t i = 0; queued; ++i) { pending[i] = std::move(queue[head]); head = (head + 1) % queue.size(); --queued; --outstanding; }
            snapshot.store(nullptr); status.store(failed ? failed_status : stopped_status);
        }
        lifetime.request_stop(); wake.notify_all();
        for (auto& job : pending) { if (job) { try { job->promise.set_value(reply(failed ? TimePolicyOutcome::failed : TimePolicyOutcome::cancelled)); } catch (...) {} } }
    }
    void run() noexcept {
        try {
            bootstrap(); auto due = Clock::now();
            while (!closing.load()) {
                if (auto job = pop()) {
                    TimePolicyReply result;
                    try { result = process(*job); }
                    catch (const std::bad_alloc&) { result = exception_reply(*job, TimePolicyOutcome::capacity); }
                    catch (...) { result = exception_reply(*job, TimePolicyOutcome::failed); }
                    finish(*job, std::move(result));
                }
                if (coordinator && Clock::now() >= due) {
                    const auto observation = source();
                    if (closing.load()) { break; }
                    auto value = std::make_shared<const time::Snapshot>(coordinator->observe(observation));
                    { std::lock_guard lock(mutex); if (!stopping && !closing.load()) { snapshot.store(std::move(value)); } }
                    due = Clock::now() + 250ms;
                }
                std::unique_lock lock(mutex);
                if (coordinator) { wake.wait_until(lock, lifetime.get_token(), due, [&] { return stopping || queued; }); }
                else { wake.wait(lock, lifetime.get_token(), [&] { return stopping || queued; }); }
            }
        } catch (...) { close(!closing.load()); }
    }
    void start() {
        std::lock_guard control(lifecycle);
        { std::lock_guard lock(mutex); if (started || stopping) { throw std::logic_error("time_owner_lifecycle"); } started = true; }
        try { worker = std::jthread([this] { run(); }); }
        catch (...) { close(true); throw; }
    }
    void stop() noexcept {
        close(false);
        std::lock_guard control(lifecycle); if (worker.joinable()) { worker.join(); }
    }
    TimeSubmission submit(Action action, TimeRequestContext context, std::string_view bytes = {},
        const storage::ConfigVersion* expected = nullptr, std::string_view operation_id = {}, const storage::ChangeContext& change = {}, bool storage_inventory = false) {
        if (!managed) { return {TimePolicyOutcome::unsupported, {}}; }
        context.deadline = std::min(context.deadline, Clock::now() + (action == Action::inspect ? 500ms : 5000ms));
        const auto allowed = check(context); if (allowed != TimePolicyOutcome::accepted) { return {allowed, {}}; }
        { std::lock_guard lock(mutex); if (!started || stopping) { return {TimePolicyOutcome::stopped, {}}; } if (outstanding == queue.size()) { return {TimePolicyOutcome::busy, {}}; } }
        if (bytes.size() > config::time_policy_max_bytes || (expected && !valid_version(*expected)) ||
            (action == Action::save && (!expected || !parse_owner_id(operation_id) || !storage::valid_change_context(change)))) { return {TimePolicyOutcome::invalid, {}}; }
        try {
            auto job = std::make_unique<Job>(); job->action = action; job->context = std::move(context); job->bytes = bytes;
            job->storage_inventory = storage_inventory;
            if (expected) { job->expected = *expected; }
            job->operation_id = operation_id; job->change = change;
            auto completion = job->promise.get_future();
            std::lock_guard lock(mutex);
            if (stopping || closing.load() || !started) { return {TimePolicyOutcome::stopped, {}}; }
            if (outstanding == queue.size()) { return {TimePolicyOutcome::busy, {}}; }
            if (job->context.stop.stop_requested()) { return {TimePolicyOutcome::cancelled, {}}; }
            if (Clock::now() >= job->context.deadline) { return {TimePolicyOutcome::expired, {}}; }
            queue[tail] = std::move(job); tail = (tail + 1) % queue.size(); ++queued; ++outstanding; wake.notify_all();
            return {TimePolicyOutcome::accepted, std::move(completion)};
        } catch (const std::bad_alloc&) { return {TimePolicyOutcome::capacity, {}}; }
    }
};
TimeOwner::TimeOwner(const std::filesystem::path& path, const domain::HardwareProfile& hardware) : impl_(std::make_unique<Impl>(path, hardware)) {}
TimeOwner::TimeOwner(ManagedTimeOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
TimeOwner::~TimeOwner() { impl_->stop(); }
void TimeOwner::start() { impl_->start(); }
void TimeOwner::stop() noexcept { impl_->stop(); }
std::shared_ptr<const time::Snapshot> TimeOwner::view() const noexcept { return impl_->snapshot.load(); }
std::shared_ptr<const TimePolicyStatus> TimeOwner::policy_status() const noexcept { return impl_->status.load(); }
bool TimeOwner::fixture_command(std::string_view command) {
    if (!impl_->fixture_enabled.load() || impl_->lifetime.stop_requested()) { return false; }
    Impl::Mode mode;
    if (command == "sync") { mode = Impl::Mode::sync; } else if (command == "lost") { mode = Impl::Mode::lost; }
    else if (command == "jump") { mode = Impl::Mode::jump; } else if (command == "suspend") { mode = Impl::Mode::suspend; }
    else if (command == "invalid") { mode = Impl::Mode::invalid; } else if (command == "rtc") { mode = Impl::Mode::rtc; }
    else if (command == "rtc_bad") { mode = Impl::Mode::rtc_bad; } else { return false; }
    impl_->mode.store(mode); impl_->wake.notify_all(); return true;
}
TimeSubmission TimeOwner::save(std::string_view bytes, const storage::ConfigVersion& expected, std::string_view operation,
    const storage::ChangeContext& change, TimeRequestContext context) { return impl_->submit(Impl::Action::save, std::move(context), bytes, &expected, operation, change); }
TimeSubmission TimeOwner::reconcile(TimeRequestContext context) { return impl_->submit(Impl::Action::reconcile, std::move(context)); }
TimeSubmission TimeOwner::inspect_storage(TimeRequestContext context, std::optional<storage::ConfigVersion> expected, bool storage_inventory) {
    return impl_->submit(Impl::Action::inspect, std::move(context), {}, expected ? &*expected : nullptr, {}, {}, storage_inventory);
}
}  // namespace sbk::edge::manager::development
