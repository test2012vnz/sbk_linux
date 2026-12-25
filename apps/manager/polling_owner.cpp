#include <sbk_edge/manager/polling_owner.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <openssl/rand.h>
#include <sbk_edge/storage/config_reset.hpp>

#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace sbk::edge::manager {
namespace {
namespace mc = ipc::manager_config;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
ipc::Uuid identity() {
    ipc::Uuid value{};
    if (RAND_bytes(value.data(), static_cast<int>(value.size())) != 1 ||
        std::all_of(value.begin(), value.end(), [](auto byte) { return byte == 0; })) { throw std::runtime_error("polling_owner_entropy"); }
    return value;
}
std::string hex(const ipc::Uuid& value) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : value) { result.push_back(digits[byte >> 4U]); result.push_back(digits[byte & 15U]); }
    return result;
}
template<std::size_t N> std::array<std::uint8_t, N> unhex(std::string_view text) {
    if (text.size() != 2 * N) { throw std::runtime_error("polling_owner_identity"); }
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); }
        throw std::runtime_error("polling_owner_identity");
    };
    std::array<std::uint8_t, N> result{};
    for (std::size_t index = 0; index < N; ++index) {
        result[index] = static_cast<std::uint8_t>((digit(text[2 * index]) << 4U) | digit(text[2 * index + 1]));
    }
    return result;
}
mc::Version version(const storage::ConfigVersion& value) {
    return {unhex<16>(value.store_id), value.binding_id, unhex<16>(value.config_epoch), value.revision, unhex<16>(value.generation_id)};
}
Clock::time_point time_at(std::int64_t ns) { return Clock::time_point{std::chrono::nanoseconds{ns}}; }
storage::StoreResult outcome(storage::StoreOutcome value) { return {value, platform::FileError::none, {}, {}}; }
}

class PollingConfigOwner::Impl {
public:
    struct View {
        std::shared_ptr<const storage::FileConfigSnapshot> desired, confirmed;
        std::string desired_compact, confirmed_compact;

        const std::string& wire_document(bool last_good) const {
            const auto& compact = last_good ? confirmed_compact : desired_compact;
            return compact.empty() ? (last_good ? confirmed : desired)->files.front().bytes : compact;
        }
    };
    struct Slot {
        mc::DeliveryKey key;
        std::string principal;
        ipc::Uuid transport;
        mc::ApplyPhase phase{mc::ApplyPhase::pending};
        std::optional<mc::SubmitReceipt> last;
        std::shared_future<storage::StoreResult> confirmation;
        std::int64_t last_seen{};
    };
    const ipc::Uuid instance = identity();
    const OwnerId reset_session = *parse_owner_id(hex(instance));
    std::uint64_t catalog_sequence{}; // Only storage worker touches this counter.
    ConfigCatalogPool catalog_pool;
    std::unique_ptr<storage::FileConfigStore> store;
    std::shared_ptr<const domain::HardwareProfile> hardware;
    std::shared_ptr<const config::PollingProfileCatalog> catalog;
    const config::PollingFormat format;
    std::atomic<std::shared_ptr<const View>> view;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::function<void()>> jobs;
    std::optional<std::uint64_t> finish_generation; // Reserved control credit, guarded by mutex.
    bool stopping{};
    std::jthread worker;
    std::optional<Slot> slot;  // Accessed only by the IPC socket-owner thread.
    std::atomic<mc::ApplyPhase> live_phase{mc::ApplyPhase::pending};
    std::atomic_bool reset_fenced{};
    std::optional<storage::FileConfigCandidate> defaults;
    std::mutex reset_mutex;
    std::optional<ResetStepRequest> reset_request;
    std::future<storage::StoreResult> reset_result;
    std::uint64_t reset_sequence{};
    std::uint64_t reset_generation{}; // Guarded by reset_mutex.
    std::optional<ResetStepRequest> active_reset;
    bool quiesced{};

    Impl(std::unique_ptr<storage::FileConfigStore> backend, std::shared_ptr<const domain::HardwareProfile> hw,
        std::shared_ptr<const config::PollingProfileCatalog> profiles, std::optional<std::string> factory, bool held,
        config::PollingFormat selected)
        : store(std::move(backend)), hardware(std::move(hw)), catalog(std::move(profiles)), format(selected), reset_fenced(held) {
        if (!store || !hardware || !catalog) { throw std::invalid_argument("polling_owner_dependencies"); }
        (void)config::polling_device_limit(*hardware, format);
        if (held && format != config::PollingFormat::v1) { throw std::invalid_argument("polling_owner_v2_reset"); }
        if (factory) { defaults = validated(*factory); }
        std::promise<void> ready;
        auto initialized = ready.get_future();
        worker = std::jthread([this, factory = std::move(factory), ready = std::move(ready)]() mutable {
            try {
                const std::string binding(config::polling_binding(format));
                auto result = store->open(binding);
                if (result.outcome == storage::StoreOutcome::not_initialized && factory) {
                    const auto candidate = validated(*factory);
                    result = store->initialize_audited(binding, hex(identity()), hex(identity()), candidate, hex(identity()),
                        {hex(instance), storage::ChangeSource::provisioner, hex(identity())}, {Clock::now() + 5s, {}});
                }
                if (result.outcome != storage::StoreOutcome::loaded && result.outcome != storage::StoreOutcome::saved && result.outcome != storage::StoreOutcome::maintenance) {
                    throw std::runtime_error("polling_owner_open");
                }
                if (result.outcome == storage::StoreOutcome::maintenance) { reset_fenced.store(true); }
                else { publish(); }
                ready.set_value();
            } catch (...) { ready.set_exception(std::current_exception()); return; }
            for (;;) {
                std::function<void()> job;
                std::optional<std::uint64_t> finish;
                {
                    std::unique_lock lock(mutex);
                    wake.wait(lock, [&] { return stopping || !jobs.empty() || finish_generation.has_value(); });
                    if (!jobs.empty()) { job = std::move(jobs.front()); jobs.pop_front(); }
                    else if (finish_generation) { finish = finish_generation; finish_generation.reset(); }
                    else { return; }
                }
                if (job) { job(); }
                else { release_fence(*finish); }
            }
        });
        initialized.get();
    }
    ~Impl() {
        { std::lock_guard lock(mutex); stopping = true; }
        wake.notify_all();
        if (worker.joinable()) { worker.join(); }
    }
    const char* schema_version() const noexcept { return format == config::PollingFormat::v2_lab ? "2" : "1"; }
    std::string validate_snapshot(const storage::FileConfigSnapshot& snapshot) const {
        if (snapshot.version.binding_id != config::polling_binding(format) || snapshot.files.size() != 1 ||
            snapshot.files.front().name != "devices.json" || snapshot.files.front().schema_id != "sbk.polling" ||
            snapshot.files.front().schema_version != schema_version()) {
            throw std::runtime_error("polling_owner_schema");
        }
        const auto& stored = snapshot.files.front().bytes;
        if (format == config::PollingFormat::v1) {
            (void)validated(stored);
            return {};
        }
        // The store verifies its canonical, indented bytes and manifest before publication.
        return config::validate_stored_polling_v2(stored, *hardware, *catalog);
    }
    storage::FileConfigCandidate validated(std::string_view bytes) const {
        return {hardware->sha256(), {{"devices.json", "sbk.polling", schema_version(),
            config::validate_polling_document(bytes, *hardware, *catalog, format)}}};
    }
    void publish() {
        const auto current = store->current();
        if (store->state() != storage::StoreState::ready || !current || current->hardware_profile_digest != hardware->sha256()) {
            view.store(nullptr); throw std::runtime_error("polling_owner_not_authoritative");
        }
        auto desired_compact = validate_snapshot(*current);
        std::string confirmed_compact;
        std::shared_ptr<const storage::FileConfigSnapshot> confirmed;
        if (const auto retention = store->retention_view(); retention && retention->confirmed) {
            auto result = store->load_confirmed(current->version, *retention->confirmed, {Clock::now() + 5s, {}});
            if (!result.confirmed) { view.store(nullptr); throw std::runtime_error("polling_owner_confirmed"); }
            confirmed_compact = validate_snapshot(*result.confirmed);
            confirmed = std::move(result.confirmed);
        }
        view.store(std::make_shared<const View>(View{current, std::move(confirmed), std::move(desired_compact), std::move(confirmed_compact)}));
    }
    template<class Work> std::future<storage::StoreResult> enqueue(Work work) {
        auto promise = std::make_shared<std::promise<storage::StoreResult>>();
        auto result = promise->get_future();
        std::lock_guard lock(mutex);
        if (stopping || jobs.size() >= 4) { promise->set_value(outcome(storage::StoreOutcome::capacity)); return result; }
        jobs.emplace_back([this, promise, work = std::move(work)]() mutable {
            try { promise->set_value(work()); }
            catch (const std::invalid_argument&) { promise->set_value(outcome(storage::StoreOutcome::invalid_input)); }
            catch (...) { view.store(nullptr); promise->set_value(outcome(storage::StoreOutcome::recovery_required)); }
        });
        wake.notify_one();
        return result;
    }
    std::future<storage::StoreResult> save(std::string bytes, std::optional<storage::ConfigVersion> expected) {
        if (reset_fenced.load()) {
            std::promise<storage::StoreResult> rejected; rejected.set_value(outcome(storage::StoreOutcome::maintenance)); return rejected.get_future();
        }
        if (bytes.size() > config::polling_document_max_bytes) {
            std::promise<storage::StoreResult> rejected; rejected.set_value(outcome(storage::StoreOutcome::capacity)); return rejected.get_future();
        }
        return enqueue([this, bytes = std::move(bytes), expected = std::move(expected), deadline = Clock::now() + 5s] {
            if (reset_fenced.load()) { return outcome(storage::StoreOutcome::maintenance); }
            const auto candidate = validated(bytes);
            if (!expected) { return outcome(storage::StoreOutcome::conflict); }
            const auto operation = hex(identity());
            const storage::ChangeContext context{hex(instance), storage::ChangeSource::local_cli, hex(identity())};
            auto result = store->commit_audited(candidate, *expected, operation,
                context, {deadline, {}});
            if (result.outcome == storage::StoreOutcome::capacity && store->state() == storage::StoreState::ready) {
                const auto collected = store->collect_garbage();
                if (collected.outcome != storage::StoreOutcome::saved) { view.store(nullptr); return collected; }
                result = store->commit_audited(candidate, *expected, operation, context, {deadline, {}});
            }
            if (result.outcome == storage::StoreOutcome::saved || result.outcome == storage::StoreOutcome::no_change) { publish(); }
            else if (store->state() != storage::StoreState::ready) { view.store(nullptr); }
            return result;
        });
    }
    std::future<OwnerResult> inspect_storage(Clock::time_point requested, std::optional<storage::ConfigVersion> expected, bool storage_inventory) {
        auto promise = std::make_shared<std::promise<OwnerResult>>(); auto future = promise->get_future();
        const auto deadline = std::min(requested, Clock::now() + 5s);
        if (deadline <= Clock::now()) { OwnerResult r; r.action = OwnerAction::inspect_storage; r.outcome = OwnerOutcome::cancelled; promise->set_value(std::move(r)); return future; }
        {
            std::lock_guard lock(mutex);
            if (stopping || jobs.size() >= 4) { OwnerResult r; r.action = OwnerAction::inspect_storage; r.outcome = OwnerOutcome::busy; promise->set_value(std::move(r)); return future; }
            jobs.emplace_back([this, promise, deadline, expected = std::move(expected), storage_inventory] {
                OwnerResult result; result.action = OwnerAction::inspect_storage;
                try {
                    const auto stopped = [&] { std::lock_guard lock(mutex); return stopping; };
                    const auto inspect = [&] {
                        if (stopped() || Clock::now() >= deadline) { result.outcome = OwnerOutcome::cancelled; return; }
                        const auto published = view.load(); const auto snapshot = store->current(); const auto retained = store->retention_view();
                        if (reset_fenced.load() || store->state() != storage::StoreState::ready || !published || !snapshot || !retained ||
                            snapshot != published->desired || retained->active != snapshot->version || snapshot->hardware_profile_digest != hardware->sha256()) { result.outcome = OwnerOutcome::unavailable; return; }
                        if (expected && *expected != snapshot->version) { result.outcome = OwnerOutcome::conflict; return; }
                        if (catalog_sequence == UINT64_MAX) { result.outcome = OwnerOutcome::revision_exhausted; return; }
                        auto sampled = Clock::now();
                        std::optional<storage::ConfigInventorySummary> inventory;
                        if (storage_inventory) {
                            struct Guard { Impl& owner; } guard{*this};
                            const auto actual = store->inspect_storage(snapshot->version, {deadline, {}, [](const void* pointer) noexcept {
                                const auto& check = *static_cast<const Guard*>(pointer);
                                try { std::lock_guard lock(check.owner.mutex); return !check.owner.stopping && !check.owner.reset_fenced.load(); }
                                catch (...) { return false; }
                            }, &guard});
                            if (!actual.inventory) {
                                result.outcome = actual.outcome == storage::StoreOutcome::cancelled ? OwnerOutcome::cancelled : OwnerOutcome::unavailable;
                                result.store_outcome = actual.outcome; result.file_error = actual.file_error;
                                if (store->state() != storage::StoreState::ready) { view.store(nullptr); }
                                return;
                            }
                            inventory = storage::summarize_config_inventory(*actual.inventory);
                            if (!inventory) { result.outcome = OwnerOutcome::unsupported; return; }
                            sampled = inventory->sampled_at;
                        }
                        auto metadata = storage::describe_config_snapshot(*snapshot, retained->metadata_format);
                        if (!metadata) { result.outcome = OwnerOutcome::unavailable; return; }
                        auto sample = catalog_pool.make(reset_session, catalog_sequence + 1, sampled, std::move(*metadata), std::move(inventory));
                        if (!sample) { result.outcome = OwnerOutcome::busy; return; }
                        auto version = snapshot->version;
                        if (stopped() || Clock::now() >= deadline) { result.outcome = OwnerOutcome::cancelled; return; }
                        if (reset_fenced.load()) { result.outcome = OwnerOutcome::unavailable; return; }
                        if (sample->inventory && Clock::now() >= sample->inventory->valid_until) { result.outcome = OwnerOutcome::cancelled; return; }
                        ++catalog_sequence; result.catalog = std::move(sample); result.version = std::move(version);
                        result.outcome = OwnerOutcome::loaded; result.readiness = ConfigReadiness::ready; result.store_state = store->state();
                    };
                    inspect();
                } catch (const std::bad_alloc&) { result.catalog.reset(); result.outcome = OwnerOutcome::capacity; }
                catch (...) { result.catalog.reset(); result.outcome = OwnerOutcome::internal_error; }
                promise->set_value(std::move(result));
            });
        }
        wake.notify_one(); return future;
    }
    std::optional<mc::Payload> handle(const mc::RequestContext& context, const mc::Payload& payload) {
        if (reset_fenced.load()) { return mc::Error{ipc::ErrorCode::view_unavailable}; }
        const auto current = view.load();
        if (!current) { return mc::Error{ipc::ErrorCode::view_unavailable}; }
        if (const auto* request = std::get_if<mc::GetPollingConfig>(&payload)) {
            const auto desired_version = version(current->desired->version);
            if (!slot || slot->key.version != desired_version || slot->key.session.epoch != request->runtime ||
                slot->transport != context.transport_session || slot->principal != context.principal ||
                slot->phase == mc::ApplyPhase::unavailable) {
                const auto digest = mc::polling_document_digest(current->wire_document(false));
                if (!digest.value) { return mc::Error{ipc::ErrorCode::internal}; }
                slot = Slot{{{instance, request->runtime}, identity(), desired_version, *digest.value, context.now_ns + 30'000'000'000LL},
                    std::string(context.principal), context.transport_session, mc::ApplyPhase::pending, {}, {}, context.now_ns};
                live_phase.store(mc::ApplyPhase::pending);
            }
            slot->last_seen = context.now_ns;
            const auto selected = request->confirmed ? current->confirmed : current->desired;
            if (!selected) { return mc::Error{ipc::ErrorCode::view_unavailable}; }
            auto key = slot->key;
            key.version = version(selected->version);
            const auto& document = current->wire_document(request->confirmed);
            const auto digest = mc::polling_document_digest(document);
            if (!digest.value) { return mc::Error{ipc::ErrorCode::internal}; }
            key.digest = *digest.value;
            return mc::PollingConfig{key, unhex<32>(hardware->sha256()), document, slot->phase, request->confirmed};
        }
        const auto* request = std::get_if<mc::SubmitPollingReceipt>(&payload);
        if (!request || !slot || request->receipt.key != slot->key || slot->principal != context.principal ||
            slot->transport != context.transport_session || context.now_ns >= slot->key.deadline_ns ||
            slot->key.version != version(current->desired->version)) { return mc::Error{ipc::ErrorCode::bad_request}; }
        const auto& receipt = request->receipt;
        if (slot->last && receipt == *slot->last && !slot->confirmation.valid()) { return mc::PollingReceiptAck{receipt}; }
        if (receipt.outcome == mc::Outcome::accepted) {
            if (receipt.sequence != 1 || slot->phase != mc::ApplyPhase::pending) { return mc::Error{ipc::ErrorCode::bad_request}; }
            slot->phase = mc::ApplyPhase::applying; slot->last = receipt;
            live_phase.store(slot->phase);
            return mc::PollingReceiptAck{receipt};
        }
        if (receipt.sequence != 2 || slot->phase != mc::ApplyPhase::applying) { return mc::Error{ipc::ErrorCode::bad_request}; }
        if (receipt.outcome == mc::Outcome::failed) {
            slot->phase = mc::ApplyPhase::failed; slot->last = receipt;
            live_phase.store(slot->phase);
            return mc::PollingReceiptAck{receipt};
        }
        if (!slot->confirmation.valid()) {
            const auto expected = current->desired->version;
            const auto deadline = time_at(std::min(context.deadline_ns, slot->key.deadline_ns));
            slot->confirmation = enqueue([this, expected, deadline] {
                if (reset_fenced.load()) { return outcome(storage::StoreOutcome::maintenance); }
                auto result = store->mark_confirmed(expected, {deadline, {}});
                if (result.outcome == storage::StoreOutcome::saved || result.outcome == storage::StoreOutcome::no_change) { publish(); }
                else if (store->state() != storage::StoreState::ready) { view.store(nullptr); }
                return result;
            }).share();
        }
        if (slot->confirmation.wait_for(0ms) != std::future_status::ready) { return {}; }
        const auto result = slot->confirmation.get();
        slot->confirmation = {};
        if (result.outcome != storage::StoreOutcome::saved && result.outcome != storage::StoreOutcome::no_change) {
            slot->phase = mc::ApplyPhase::failed;
            live_phase.store(slot->phase);
            return mc::Error{ipc::ErrorCode::view_unavailable};
        }
        slot->phase = mc::ApplyPhase::applied; slot->last = receipt;
        live_phase.store(slot->phase);
        return mc::PollingReceiptAck{receipt};
    }
    storage::StoreResult reset_disk(const ResetStepRequest& request) {
        if (request.step == ResetStep::quiesce) { return outcome(storage::StoreOutcome::no_change); }
        if (!defaults) { return outcome(storage::StoreOutcome::invalid_input); }
        const storage::FileOperation operation_budget{Clock::now() + 3s, {}};
        const auto operation = std::string(id_text(request.operation));
        const auto digest = mc::polling_document_digest("sbk.polling.reset.v1:" + request.store_id + ':' + request.old_epoch + ':' + request.new_epoch);
        if (!digest.value) { return outcome(storage::StoreOutcome::recovery_required); }
        std::string catalog_hash;
        constexpr char digits[] = "0123456789abcdef";
        for (auto byte : *digest.value) { catalog_hash.push_back(digits[byte >> 4U]); catalog_hash.push_back(digits[byte & 15U]); }
        const auto state = store->reset_state();
        const auto* recorded = state && state->pending ? &*state->pending : state && state->completed ? &*state->completed : nullptr;
        if (recorded && recorded->operation_id == operation) {
            if (recorded->target.config_epoch != request.new_epoch || recorded->catalog_digest != catalog_hash) { return outcome(storage::StoreOutcome::conflict); }
        } else {
            if (request.step == ResetStep::verify || (state && state->pending) || !store->current()) { return outcome(storage::StoreOutcome::conflict); }
            const auto collected = store->collect_garbage();
            if (collected.outcome != storage::StoreOutcome::saved) { view.store(nullptr); return collected; }
            storage::ConfigResetPlan plan{store->current()->version, operation,
                {std::string(id_text(request.manager_instance)), storage::ChangeSource::service, operation},
                request.new_epoch, *defaults, catalog_hash, {"polling-v1"}, {"config_store"}};
            const auto prepared = store->prepare_reset(std::move(plan), operation_budget);
            if (prepared.outcome != storage::ResetOutcome::pending && prepared.outcome != storage::ResetOutcome::completed) {
                view.store(nullptr); return outcome(storage::StoreOutcome::recovery_required);
            }
        }
        view.store(nullptr);
        for (unsigned index = 0; index < 12; ++index) {
            const auto advanced = store->advance_reset(operation, nullptr, operation_budget);
            if (advanced.outcome == storage::ResetOutcome::completed) {
                const auto retention = store->retention_view();
                const auto current = store->current();
                if (!current || !retention || retention->confirmed || current->version.config_epoch != request.new_epoch) {
                    return outcome(storage::StoreOutcome::recovery_required);
                }
                return outcome(storage::StoreOutcome::saved);
            }
            if (advanced.outcome != storage::ResetOutcome::pending) { return outcome(storage::StoreOutcome::recovery_required); }
        }
        return outcome(storage::StoreOutcome::maintenance);
    }
    std::optional<ResetStepReceipt> reset_step(const ResetStepRequest& request) {
        if (request.participant != "polling_store" || request.session != reset_session || !valid_owner_id(request.operation) ||
            !valid_owner_id(request.manager_instance) || !valid_owner_id(request.attempt) || !parse_owner_id(request.new_epoch) ||
            !parse_owner_id(request.old_epoch) || !parse_owner_id(request.store_id) ||
            (request.step != ResetStep::quiesce && request.step != ResetStep::purge && request.step != ResetStep::verify)) { return {}; }
        std::lock_guard lock(reset_mutex);
        const auto same_key = [&](const ResetStepRequest& prior) {
            return prior.operation == request.operation && prior.attempt == request.attempt &&
                prior.store_id == request.store_id && prior.old_epoch == request.old_epoch && prior.new_epoch == request.new_epoch &&
                prior.manager_instance == request.manager_instance;
        };
        if (request.step != ResetStep::quiesce && (!quiesced || !active_reset || !same_key(*active_reset))) { return {}; }
        if (reset_result.valid() && reset_request && (!same_key(*reset_request) || reset_request->step != request.step)) {
            if (reset_result.wait_for(0ms) != std::future_status::ready) { return {}; }
            (void)reset_result.get(); reset_request.reset();
        }
        if (!reset_result.valid()) {
            if (request.step != ResetStep::quiesce && !reset_fenced.load()) { return {}; }
            if (request.step == ResetStep::quiesce) {
                if (reset_generation == UINT64_MAX) { return {}; }
                ++reset_generation; active_reset = request; quiesced = false;
            }
            reset_fenced.store(true);
            reset_request = request;
            reset_result = enqueue([this, request] { return reset_disk(request); });
            return {};
        }
        if (reset_result.wait_for(0ms) != std::future_status::ready) { return {}; }
        const auto result = reset_result.get();
        reset_request.reset();
        if (result.outcome == storage::StoreOutcome::capacity || result.outcome == storage::StoreOutcome::maintenance) { return {}; }
        if (reset_sequence == UINT64_MAX) { return {}; }
        ResetStepReceipt receipt;
        static_cast<ResetStepRequest&>(receipt) = request;
        receipt.sequence = ++reset_sequence;
        receipt.outcome = result.outcome == storage::StoreOutcome::saved || result.outcome == storage::StoreOutcome::no_change
            ? ResetStepOutcome::done : ResetStepOutcome::failed;
        if (request.step == ResetStep::quiesce && receipt.outcome == ResetStepOutcome::done) { quiesced = true; }
        return receipt;
    }
    void release_fence(std::uint64_t generation) noexcept {
        try {
            { std::lock_guard lock(reset_mutex); if (generation != reset_generation) { return; } }
            if (const auto reset = store->reset_state(); reset && reset->pending) { return; }
            publish(); // Disk work is outside the reset state lock.
            std::lock_guard lock(reset_mutex);
            if (generation != reset_generation) { return; }
            live_phase.store(mc::ApplyPhase::unavailable); reset_fenced.store(false); quiesced = false; active_reset.reset();
        } catch (...) { view.store(nullptr); } // Keep the fence until recovery.
    }
    void finish(ResetDisposition disposition) noexcept {
        if (disposition == ResetDisposition::pending) { return; }
        std::lock_guard reset_lock(reset_mutex);
        std::lock_guard queue_lock(mutex);
        finish_generation = reset_generation;
        wake.notify_one();
    }
};

PollingConfigOwner::PollingConfigOwner(std::unique_ptr<storage::FileConfigStore> store,
    std::shared_ptr<const domain::HardwareProfile> hardware, std::shared_ptr<const config::PollingProfileCatalog> catalog,
    std::optional<std::string> factory, bool maintenance_fenced, config::PollingFormat format)
    : impl_(std::make_unique<Impl>(std::move(store), std::move(hardware), std::move(catalog), std::move(factory), maintenance_fenced, format)) {}
PollingConfigOwner::~PollingConfigOwner() = default;
std::future<OwnerResult> PollingConfigOwner::inspect_storage(Clock::time_point deadline, std::optional<storage::ConfigVersion> expected, bool storage_inventory) {
    return impl_->inspect_storage(deadline, std::move(expected), storage_inventory);
}
std::future<storage::StoreResult> PollingConfigOwner::save(std::string bytes, std::optional<storage::ConfigVersion> expected) {
    return impl_->save(std::move(bytes), std::move(expected));
}
std::shared_ptr<const storage::FileConfigSnapshot> PollingConfigOwner::current() const noexcept {
    if (impl_->reset_fenced.load()) { return {}; }
    const auto view = impl_->view.load(); return view ? view->desired : nullptr;
}
mc::ApplyPhase PollingConfigOwner::phase() const noexcept { return impl_->live_phase.load(); }
std::optional<mc::Payload> PollingConfigOwner::handle(const mc::RequestContext& context, const mc::Payload& payload) {
    return impl_->handle(context, payload);
}
void PollingConfigOwner::tick(std::int64_t now) {
    const auto current = impl_->view.load();
    if (impl_->reset_fenced.load() || !current || (impl_->slot && impl_->slot->key.version != version(current->desired->version))) {
        impl_->slot.reset(); impl_->live_phase.store(mc::ApplyPhase::unavailable); return;
    }
    if (impl_->slot && now >= impl_->slot->key.deadline_ns &&
        (impl_->slot->phase == mc::ApplyPhase::pending || impl_->slot->phase == mc::ApplyPhase::applying)) {
        impl_->slot->phase = mc::ApplyPhase::failed;
    }
    if (impl_->slot && impl_->slot->phase == mc::ApplyPhase::applied && now - impl_->slot->last_seen > 1'500'000'000LL) {
        impl_->slot->phase = mc::ApplyPhase::unavailable;
    }
    if (impl_->slot) { impl_->live_phase.store(impl_->slot->phase); }
}
void PollingConfigOwner::closed() noexcept { impl_->slot.reset(); }
OwnerId PollingConfigOwner::session_epoch() const noexcept { return impl_->reset_session; }
std::optional<ResetStepReceipt> PollingConfigOwner::step(const ResetStepRequest& request) const {
    if (impl_->format != config::PollingFormat::v1) { return std::nullopt; }
    return impl_->reset_step(request);
}
void PollingConfigOwner::finish_attempt(ResetDisposition disposition) const noexcept {
    impl_->finish(disposition);
}
}  // namespace sbk::edge::manager
