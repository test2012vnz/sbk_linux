#include <sbk_edge/manager/time_policy_store.hpp>
#include <algorithm>
#include <chrono>
#include <new>
#include <stdexcept>
#include <utility>

namespace sbk::edge::manager {
namespace {
using storage::StoreOutcome;
using storage::StoreState;
using config::TimePolicyError;
using Clock = std::chrono::steady_clock;
bool identity(std::string_view text) {
    return text.size() == 32 && text.find_first_not_of('0') != text.npos && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
bool version(const storage::ConfigVersion& value) {
    return value.binding_id == time_policy_binding && value.revision && identity(value.store_id) && identity(value.config_epoch) && identity(value.generation_id);
}
bool admitted(const storage::FileOperation& operation) noexcept {
    if (operation.stop.stop_requested() || Clock::now() >= operation.deadline) { return false; }
    if (operation.admitted && !operation.admitted(operation.admission_context)) { return false; }
    return !operation.stop.stop_requested() && Clock::now() < operation.deadline;
}
bool success(StoreOutcome outcome) { return outcome == StoreOutcome::loaded || outcome == StoreOutcome::saved || outcome == StoreOutcome::no_change; }
StoreOutcome parser_outcome(TimePolicyError error) {
    if (error == TimePolicyError::capacity || error == TimePolicyError::size_limit) { return StoreOutcome::capacity; }
    if (error == TimePolicyError::unsupported_version) { return StoreOutcome::unsupported; }
    if (error == TimePolicyError::hash_failed) { return StoreOutcome::io_failed; }
    return StoreOutcome::invalid_input;
}
storage::StoreLimits checked(storage::StoreLimits value) {
    const auto maximum = time_policy_store_limits();
    if (value.document_bytes > maximum.document_bytes || value.generation_bytes > maximum.generation_bytes ||
        value.manifest_bytes != maximum.manifest_bytes || value.record_bytes != maximum.record_bytes ||
        value.journal_bytes != maximum.journal_bytes || value.retained_generations > maximum.retained_generations ||
        value.operation_records > maximum.operation_records || value.quota_bytes > maximum.quota_bytes ||
        value.free_space_floor_bytes > maximum.free_space_floor_bytes) { throw std::invalid_argument("time_policy_store_limits"); }
    return value; // FileConfigStore also checks nonzero and its own hard limits.
}
TimePolicyStoreResult failure(StoreOutcome outcome, TimePolicyError error = TimePolicyError::none) {
    return {outcome, platform::FileError::none, {}, {}, error};
}
}  // namespace
storage::StoreLimits time_policy_store_limits() noexcept {
    storage::StoreLimits value;
    value.document_bytes = config::time_policy_max_bytes; value.generation_bytes = config::time_policy_max_bytes;
    value.manifest_bytes = 8192; value.record_bytes = 4096; value.journal_bytes = 64U * 1024U;
    value.retained_generations = 4; value.operation_records = 32; value.quota_bytes = 1024U * 1024U;
    value.free_space_floor_bytes = 16U * 1024U * 1024U;
    return value;
}
class TimePolicyStore::Impl {
public:
    enum class State { unopened, empty, ready, blocked };
    Impl(std::unique_ptr<platform::DurableFiles> files, std::shared_ptr<const domain::HardwareProfile> profile,
        storage::StoreLimits limits, std::unique_ptr<storage::GenerationIdSource> ids)
        : hardware(std::move(profile)), limits_(checked(limits)), store(std::move(files), limits_, std::move(ids)) {}
    const std::shared_ptr<const domain::HardwareProfile> hardware;
    const storage::StoreLimits limits_;
    storage::FileConfigStore store;
    State state{State::unopened};
    StoreOutcome blocked_reason{StoreOutcome::recovery_required};
    std::shared_ptr<const StoredTimePolicy> view;
    std::shared_ptr<const storage::FileConfigSnapshot> verified_snapshot;

    void block(StoreOutcome reason) noexcept { state = State::blocked; blocked_reason = reason; view.reset(); verified_snapshot.reset(); }
    StoreOutcome unavailable() const noexcept {
        return state == State::empty ? StoreOutcome::not_initialized : state == State::blocked ? blocked_reason : StoreOutcome::recovery_required;
    }
    config::TimePolicyLoadResult parse(std::string_view bytes) const noexcept {
        if (bytes.size() > std::min(limits_.document_bytes, limits_.generation_bytes)) { return {{}, TimePolicyError::size_limit}; }
        return config::parse_time_policy(bytes, hardware->inventory().environment);
    }
    storage::FileConfigCandidate candidate(const config::TimePolicyDocument& document) const {
        return {hardware->sha256(), {{"time.json", std::string(config::time_policy_schema_id), std::string(config::time_policy_schema_version), document.bytes()}}};
    }
    TimePolicyStoreResult complete(storage::StoreResult result, const storage::FileOperation& operation, bool mutation) {
        TimePolicyStoreResult output{result.outcome, result.file_error, std::move(result.version), {}, TimePolicyError::none};
        if (result.outcome == StoreOutcome::not_initialized) {
            state = State::empty; view.reset(); verified_snapshot.reset(); return output;
        }
        if (!success(result.outcome)) {
            if (store.state() != StoreState::ready || result.file_error != platform::FileError::none ||
                result.outcome == StoreOutcome::commit_indeterminate || result.outcome == StoreOutcome::recovery_required ||
                result.outcome == StoreOutcome::unsupported || result.outcome == StoreOutcome::maintenance) {
                block(result.outcome == StoreOutcome::unsupported || result.outcome == StoreOutcome::maintenance ? result.outcome : StoreOutcome::recovery_required);
            }
            return output;
        }
        const auto reject = [&](StoreOutcome why, TimePolicyError error = TimePolicyError::none) {
            block(why == StoreOutcome::cancelled ? StoreOutcome::recovery_required : why);
            output.outcome = mutation ? StoreOutcome::commit_indeterminate : why;
            output.policy_error = error; return output;
        };
        if (store.state() != StoreState::ready || !result.snapshot) { return reject(StoreOutcome::recovery_required); }
        const auto retained = store.retention_view();
        const auto& snapshot = *result.snapshot;
        if (!retained || retained->active != snapshot.version || snapshot.version.binding_id != time_policy_binding ||
            snapshot.hardware_profile_digest != hardware->sha256() || snapshot.files.size() != 1) { return reject(StoreOutcome::unsupported); }
        const auto& file = snapshot.files.front();
        if (file.name != "time.json" || file.schema_id != config::time_policy_schema_id || file.schema_version != config::time_policy_schema_version ||
            snapshot.metadata_format < 2 || !snapshot.change_context || !storage::valid_change_context(*snapshot.change_context) ||
            retained->metadata_format < 2 || !retained->format_context || !storage::valid_change_context(*retained->format_context)) { return reject(StoreOutcome::unsupported); }
        auto prepared = view;
        if (verified_snapshot != result.snapshot || !prepared || prepared->metadata.store_metadata_format != retained->metadata_format) {
            auto parsed = parse(file.bytes);
            if (!parsed.valid()) {
                return reject(parsed.error == TimePolicyError::unsupported_version ? StoreOutcome::unsupported : StoreOutcome::recovery_required, parsed.error);
            }
            auto metadata = storage::describe_config_snapshot(snapshot, retained->metadata_format);
            if (!metadata) { return reject(StoreOutcome::unsupported); }
            prepared = std::make_shared<const StoredTimePolicy>(StoredTimePolicy{std::move(*metadata), std::move(parsed.document)});
        }
        if (!admitted(operation)) { return reject(StoreOutcome::cancelled); }
        view = std::move(prepared); verified_snapshot = std::move(result.snapshot); state = State::ready;
        output.current = view; return output;
    }
    template<class Action> TimePolicyStoreResult execute(Action&& action, const storage::FileOperation& operation, bool mutation) noexcept {
        try { return complete(action(), operation, mutation); }
        catch (const std::bad_alloc&) {
            block(StoreOutcome::recovery_required);
            return failure(mutation ? StoreOutcome::commit_indeterminate : StoreOutcome::capacity, TimePolicyError::capacity);
        } catch (...) {
            block(StoreOutcome::recovery_required);
            auto result = failure(mutation ? StoreOutcome::commit_indeterminate : StoreOutcome::recovery_required);
            result.file_error = platform::FileError::io; return result;
        }
    }
    TimePolicyStoreResult open(storage::FileOperation operation) noexcept {
        if (!admitted(operation)) { return failure(StoreOutcome::cancelled); }
        return execute([&] { return store.open(std::string(time_policy_binding)); }, operation, false);
    }
    TimePolicyStoreResult enroll(std::string_view bytes, const TimePolicyEnrollment& enrollment, storage::FileOperation operation) noexcept {
        try {
            if (!admitted(operation)) { return failure(StoreOutcome::cancelled); }
            if (state != State::empty && state != State::ready) { return failure(unavailable()); }
            if (!identity(enrollment.store_id) || !identity(enrollment.config_epoch) || !identity(enrollment.operation_id) ||
                enrollment.context.source != storage::ChangeSource::provisioner || !storage::valid_change_context(enrollment.context)) { return failure(StoreOutcome::invalid_input); }
            const auto parsed = parse(bytes);
            if (!parsed.valid()) { return failure(parser_outcome(parsed.error), parsed.error); }
            auto input = candidate(*parsed.document); auto ids = enrollment; auto binding = std::string(time_policy_binding);
            return execute([&] { return store.initialize_audited(std::move(binding), std::move(ids.store_id), std::move(ids.config_epoch),
                std::move(input), std::move(ids.operation_id), std::move(ids.context), operation); }, operation, true);
        } catch (const std::bad_alloc&) { return failure(StoreOutcome::capacity, TimePolicyError::capacity); }
        catch (...) { return failure(StoreOutcome::invalid_input); }
    }
    TimePolicyStoreResult save(std::string_view bytes, const storage::ConfigVersion& expected, std::string_view operation_id,
        const storage::ChangeContext& context, storage::FileOperation operation, const storage::ConfigVersion* applied) noexcept {
        try {
            if (!admitted(operation)) { return failure(StoreOutcome::cancelled); }
            if (state != State::ready) { return failure(unavailable()); }
            if (!version(expected) || !identity(operation_id) || !storage::valid_change_context(context)) { return failure(StoreOutcome::invalid_input); }
            const auto parsed = parse(bytes);
            if (!parsed.valid()) { return failure(parser_outcome(parsed.error), parsed.error); }
            const auto input = candidate(*parsed.document);
            const auto id = std::string(operation_id);
            return execute([&] {
                auto result = store.commit_audited(input, expected, id, context, operation);
                if (result.outcome != StoreOutcome::capacity || store.state() != StoreState::ready) { return result; }
                auto collected = store.collect_unreferenced_generations(expected, applied, operation);
                if (collected.outcome != StoreOutcome::saved) { return collected; }
                return store.commit_audited(input, expected, id, context, operation);
            }, operation, true);
        } catch (const std::bad_alloc&) { return failure(StoreOutcome::capacity, TimePolicyError::capacity); }
        catch (...) { return failure(StoreOutcome::invalid_input); }
    }
};
TimePolicyStore::TimePolicyStore(std::unique_ptr<platform::DurableFiles> files, std::shared_ptr<const domain::HardwareProfile> hardware,
    storage::StoreLimits limits, std::unique_ptr<storage::GenerationIdSource> ids) {
    if (!hardware) { throw std::invalid_argument("time_policy_hardware"); }
    impl_ = std::make_unique<Impl>(std::move(files), std::move(hardware), limits, std::move(ids));
}
TimePolicyStore::~TimePolicyStore() = default;
TimePolicyStoreResult TimePolicyStore::open(storage::FileOperation operation) noexcept { return impl_->open(operation); }
TimePolicyStoreResult TimePolicyStore::reconcile(storage::FileOperation operation) noexcept { return impl_->open(operation); }
TimePolicyStoreResult TimePolicyStore::enroll(std::string_view bytes, const TimePolicyEnrollment& enrollment, storage::FileOperation operation) noexcept {
    return impl_->enroll(bytes, enrollment, operation);
}
TimePolicyStoreResult TimePolicyStore::save(std::string_view bytes, const storage::ConfigVersion& expected, std::string_view operation_id,
    const storage::ChangeContext& context, storage::FileOperation operation, const storage::ConfigVersion* applied) noexcept {
    return impl_->save(bytes, expected, operation_id, context, operation, applied);
}
std::shared_ptr<const StoredTimePolicy> TimePolicyStore::current() const noexcept { return impl_->view; }
storage::ConfigInventoryResult TimePolicyStore::inspect_storage(const storage::ConfigVersion& expected, storage::FileOperation operation) noexcept {
    try {
        auto& p = *impl_;
        if (!admitted(operation)) { return {StoreOutcome::cancelled, platform::FileError::none, {}}; }
        if (p.state != Impl::State::ready || !p.view || !p.verified_snapshot) { return {p.unavailable(), platform::FileError::none, {}}; }
        if (expected != p.view->metadata.version || p.verified_snapshot->version != expected) { return {StoreOutcome::conflict, platform::FileError::none, {}}; }
        auto result = p.store.inspect_storage(expected, operation);
        if (p.store.state() != StoreState::ready) { p.block(result.outcome); }
        return result;
    } catch (const std::bad_alloc&) { return {StoreOutcome::capacity, platform::FileError::none, {}}; }
      catch (...) { impl_->block(StoreOutcome::recovery_required); return {}; }
}
}  // namespace sbk::edge::manager
