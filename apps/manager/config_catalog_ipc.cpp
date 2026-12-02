#include <sbk_edge/manager/config_catalog_ipc.hpp>
#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace sbk::edge::manager {
namespace {
namespace mc = ipc::manager_config;
using Clock = std::chrono::steady_clock;
using ipc::ErrorCode;
constexpr std::size_t pending_limit = 4;
template<class T> bool nonzero(const T& value) { return std::any_of(value.begin(), value.end(), [](auto c) { return c != 0; }); }
template<class T> std::string hex(const T& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text; text.reserve(bytes.size() * 2);
    for (auto c : bytes) { text.push_back(digits[c >> 4U]); text.push_back(digits[c & 15U]); }
    return text;
}
template<std::size_t N> std::array<std::uint8_t, N> unhex(std::string_view text) {
    if (text.size() != N * 2) { throw std::invalid_argument("catalog_identity"); }
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); }
        throw std::invalid_argument("catalog_identity");
    };
    std::array<std::uint8_t, N> out{};
    for (std::size_t i = 0; i < N; ++i) { out[i] = static_cast<std::uint8_t>((digit(text[2*i]) << 4U) | digit(text[2*i+1])); }
    return out;
}
OwnerId owner_id(const ipc::Uuid& value) {
    const auto text = hex(value); OwnerId out{}; std::copy(text.begin(), text.end(), out.begin()); return out;
}
storage::ConfigVersion version(const mc::Version& v) { return {hex(v.store), v.binding, hex(v.epoch), v.revision, hex(v.generation)}; }
mc::Version version(const storage::ConfigVersion& v) { return {unhex<16>(v.store_id), v.binding_id, unhex<16>(v.config_epoch), v.revision, unhex<16>(v.generation_id)}; }
Clock::time_point time_at(std::int64_t ns) { return Clock::time_point{std::chrono::nanoseconds(ns)}; }
mc::Error error(OwnerOutcome outcome) {
    switch (outcome) {
    case OwnerOutcome::denied: return {ErrorCode::forbidden};
    case OwnerOutcome::busy: return {ErrorCode::busy};
    case OwnerOutcome::capacity: return {ErrorCode::resource_limit};
    case OwnerOutcome::conflict: return {ErrorCode::view_changed};
    case OwnerOutcome::cancelled: return {ErrorCode::deadline_expired};
    case OwnerOutcome::invalid: return {ErrorCode::bad_request};
    case OwnerOutcome::internal_error: return {ErrorCode::internal};
    default: return {ErrorCode::view_unavailable};
    }
}
mc::Error error(development::TimePolicyOutcome outcome) {
    using Outcome = development::TimePolicyOutcome;
    switch (outcome) {
    case Outcome::denied: return {ErrorCode::forbidden};
    case Outcome::busy: return {ErrorCode::busy};
    case Outcome::capacity: case Outcome::exhausted: return {ErrorCode::resource_limit};
    case Outcome::conflict: return {ErrorCode::view_changed};
    case Outcome::expired: case Outcome::cancelled: return {ErrorCode::deadline_expired};
    case Outcome::invalid: return {ErrorCode::bad_request};
    case Outcome::failed: return {ErrorCode::internal};
    default: return {ErrorCode::view_unavailable};
    }
}
bool time_ready(const std::shared_ptr<development::TimeOwner>& owner, const ConfigCatalogSample* sample = nullptr) {
    const auto state = owner->policy_status();
    return state->managed && state->phase == development::TimePolicyPhase::ready && state->applied_version &&
        state->applied_version == state->persisted_version && (!sample ||
            (state->instance == sample->instance && state->applied_version == sample->metadata.version));
}
class Adapter final : public mc::Handler {
    struct Cancellation {
        std::stop_source source;
        ~Cancellation() { source.request_stop(); }
    };
    struct Pending {
        std::string principal;
        ipc::Uuid transport{}, request{};
        mc::GetConfigCatalog query;
        AuthContext auth;
        std::int64_t received{}, deadline{};
        std::weak_ptr<ConfigOwner> primary;
        std::weak_ptr<PollingConfigOwner> polling;
        std::variant<std::monostate, OperationHandle, std::future<OwnerResult>, std::future<development::TimePolicyReply>> completion;
        std::weak_ptr<development::TimeOwner> time{};
        std::shared_ptr<const AdmissionLease> admission{};
        std::unique_ptr<Cancellation> cancellation{};
    };
public:
    explicit Adapter(ConfigCatalogIpcOptions options) : options_(std::move(options)), hardware_(unhex<32>(options_.hardware->sha256())) { pending_.reserve(pending_limit); }
    void tick(std::int64_t now) override {
        const auto real = Clock::now();
        std::erase_if(pending_, [&](const auto& p) { return now >= p.deadline || real >= time_at(p.deadline); });
        if (options_.fallback) { options_.fallback->tick(now); }
    }
    void closed() noexcept override { pending_.clear(); if (options_.fallback) { options_.fallback->closed(); } }
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx, const mc::Payload& payload) override {
        const auto* query = std::get_if<mc::GetConfigCatalog>(&payload);
        if (!query) { return options_.fallback ? options_.fallback->handle(ctx, payload) : mc::Payload{mc::Error{ErrorCode::unsupported_operation}}; }
        try { return capture(ctx, *query); }
        catch (const std::bad_alloc&) { erase(ctx); return mc::Error{ErrorCode::resource_limit}; }
        catch (...) { erase(ctx); return mc::Error{ErrorCode::internal}; }
    }
private:
    ConfigCatalogIpcOptions options_;
    ipc::ProfileHash hardware_;
    std::vector<Pending> pending_;
    void erase(const mc::RequestContext& ctx) {
        std::erase_if(pending_, [&](const auto& p) { return p.transport == ctx.transport_session && p.request == ctx.request_id; });
    }
    std::optional<mc::Payload> capture(const mc::RequestContext& ctx, const mc::GetConfigCatalog& query) {
        if (ctx.principal.empty() || ctx.principal.size() > 64 || !nonzero(ctx.transport_session) || !nonzero(ctx.request_id) || ctx.now_ns < 0 ||
            ctx.deadline_ns <= 0 || ctx.deadline_ns - ctx.now_ns > ipc::limits::max_ttl_ns ||
            (query.owner != mc::CatalogOwner::primary && query.owner != mc::CatalogOwner::polling && query.owner != mc::CatalogOwner::time_policy) ||
            (query.owner == mc::CatalogOwner::time_policy && query.expected && query.expected->binding != time_policy_binding)) { return mc::Error{ErrorCode::bad_request}; }
        if (ctx.now_ns >= ctx.deadline_ns || Clock::now() >= time_at(ctx.deadline_ns)) { erase(ctx); return mc::Error{ErrorCode::deadline_expired}; }
        const auto auth = options_.authorize(ctx.principal, query.owner);
        if (!auth || !valid_owner_id(auth->session)) { erase(ctx); return mc::Error{ErrorCode::forbidden}; }
        if (query.owner == mc::CatalogOwner::time_policy && !options_.time) { erase(ctx); return mc::Error{ErrorCode::unsupported_operation}; }
        std::shared_ptr<const AdmissionLease> time_admission;
        if (query.owner == mc::CatalogOwner::time_policy) {
            time_admission = options_.authorize_time(ctx.principal);
            if (!time_admission || !time_admission->valid()) { erase(ctx); return mc::Error{ErrorCode::forbidden}; }
        }
        auto it = std::find_if(pending_.begin(), pending_.end(), [&](const auto& p) { return p.transport == ctx.transport_session && p.request == ctx.request_id; });
        if (it != pending_.end() && (it->principal != ctx.principal || it->query.owner != query.owner || it->query.expected != query.expected ||
            it->query.storage_inventory != query.storage_inventory ||
            it->deadline != ctx.deadline_ns || it->auth.session != auth->session)) { return mc::Error{ErrorCode::bad_request}; }
        const auto primary = query.owner == mc::CatalogOwner::primary ? options_.primary() : nullptr;
        const auto polling = query.owner == mc::CatalogOwner::polling ? options_.polling() : nullptr;
        const auto time = query.owner == mc::CatalogOwner::time_policy ? options_.time() : nullptr;
        if (it == pending_.end()) {
            if (!primary && !polling && !time) { return mc::Error{ErrorCode::view_unavailable}; }
            if (pending_.size() == pending_limit) { return mc::Error{ErrorCode::busy}; }
            Pending next{std::string(ctx.principal), ctx.transport_session, ctx.request_id, query, *auth, ctx.now_ns, ctx.deadline_ns, primary, polling, {}};
            const auto expected = query.expected ? std::optional(version(*query.expected)) : std::nullopt;
            if (primary) {
                OwnerRequest request; request.action = OwnerAction::inspect_storage; request.auth = *auth;
                request.storage_inventory = query.storage_inventory;
                request.operation_id = owner_id(ctx.request_id); request.trace_id = request.operation_id;
                request.deadline = time_at(ctx.deadline_ns); request.expected = expected ? &*expected : nullptr;
                auto submitted = primary->submit(request);
                if (submitted.outcome != OwnerOutcome::accepted) { return error(submitted.outcome); }
                next.completion = std::move(submitted.handle);
            } else if (polling) { next.completion = polling->inspect_storage(time_at(ctx.deadline_ns), expected, query.storage_inventory); }
            else {
                next.admission = std::move(time_admission);
                if (!time_ready(time)) { return mc::Error{ErrorCode::view_unavailable}; }
                next.time = time; next.cancellation = std::make_unique<Cancellation>();
                auto submitted = time->inspect_storage({time_at(ctx.deadline_ns), next.cancellation->source.get_token(), next.admission}, expected, query.storage_inventory);
                if (submitted.outcome != development::TimePolicyOutcome::accepted) { return error(submitted.outcome); }
                next.completion = std::move(submitted.completion);
            }
            pending_.push_back(std::move(next)); it = std::prev(pending_.end());
        }
        const auto finish = [&](mc::Payload reply) -> std::optional<mc::Payload> { pending_.erase(it); return reply; };
        if ((primary && it->primary.lock() != primary) || (polling && it->polling.lock() != polling) ||
            (time && it->time.lock() != time) || (!primary && !polling && !time)) {
            return finish(mc::Error{ErrorCode::view_changed});
        }
        std::shared_ptr<const ConfigCatalogSample> sample;
        std::optional<storage::ConfigVersion> actual;
        if (time) {
            if (!it->admission || !it->admission->valid()) { return finish(mc::Error{ErrorCode::forbidden}); }
            if (!time_ready(time)) { return finish(mc::Error{ErrorCode::view_unavailable}); }
            auto* future = std::get_if<std::future<development::TimePolicyReply>>(&it->completion);
            if (!future || !future->valid()) { return finish(mc::Error{ErrorCode::internal}); }
            if (future->wait_for(std::chrono::seconds(0)) != std::future_status::ready) { return {}; }
            auto ready = future->get();
            if (ready.outcome != development::TimePolicyOutcome::loaded) { return finish(error(ready.outcome)); }
            sample = std::move(ready.catalog); actual = std::move(ready.operation_version);
        } else {
            std::optional<OwnerResult> ready;
            if (const auto* handle = std::get_if<OperationHandle>(&it->completion)) {
                if (const auto* result = handle->result()) { ready = *result; }
            } else if (auto* future = std::get_if<std::future<OwnerResult>>(&it->completion); future && future->wait_for(std::chrono::seconds(0)) == std::future_status::ready) { ready = future->get(); }
            if (!ready) { return {}; }
            if (ready->outcome != OwnerOutcome::loaded) { return finish(error(ready->outcome)); }
            if (ready->action != OwnerAction::inspect_storage) { return finish(mc::Error{ErrorCode::view_unavailable}); }
            sample = std::move(ready->catalog); actual = std::move(ready->version);
        }
        const auto& s = sample;
        if (!s || actual != s->metadata.version || (time && !time_ready(time, s.get())) ||
            (polling && s->instance != polling->session_epoch()) || (primary && primary->diagnostics().lifecycle != OwnerLifecycle::running)) {
            return finish(mc::Error{ErrorCode::view_unavailable});
        }
        const auto sampled = std::chrono::duration_cast<std::chrono::nanoseconds>(s->sampled_at.time_since_epoch()).count();
        if (sampled < it->received || sampled > std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count() ||
            unhex<32>(s->metadata.hardware_profile_digest) != hardware_) { return finish(mc::Error{ErrorCode::view_unavailable}); }
        mc::ConfigCatalog result{query.owner, unhex<16>(id_text(s->instance)), s->sequence, sampled, version(s->metadata.version), hardware_,
            unhex<32>(s->metadata.content_digest), s->metadata.generation_metadata_format, s->metadata.store_metadata_format, {}};
        result.documents.reserve(s->metadata.documents.size());
        for (const auto& d : s->metadata.documents) { result.documents.push_back({d.name, d.schema_id, d.schema_version}); }
        if (query.storage_inventory != s->inventory.has_value()) { return finish(mc::Error{ErrorCode::view_unavailable}); }
        if (s->inventory) {
            const auto& actual_inventory = *s->inventory;
            const auto began = std::chrono::duration_cast<std::chrono::nanoseconds>(actual_inventory.began_at.time_since_epoch()).count();
            const auto expires = std::chrono::duration_cast<std::chrono::nanoseconds>(actual_inventory.valid_until.time_since_epoch()).count();
            if (began < it->received || actual_inventory.sampled_at != s->sampled_at || Clock::now() >= actual_inventory.valid_until ||
                actual_inventory.valid_until > time_at(it->deadline)) { return finish(mc::Error{ErrorCode::deadline_expired}); }
            result.inventory = mc::ConfigStorageInventory{unhex<32>(actual_inventory.inventory_sha256), actual_inventory.binding_count,
                actual_inventory.generation_count, began, expires, {}};
            for (const auto& format : actual_inventory.formats) {
                mc::ConfigStorageFormat row{format.id, {}};
                if (format.observed) { row.observed = mc::ConfigStorageRange{format.observed->minimum, format.observed->maximum}; }
                result.inventory->formats.push_back(std::move(row));
            }
        }
        const auto final_auth = options_.authorize(ctx.principal, query.owner);
        if (!final_auth || final_auth->session != it->auth.session) { return finish(mc::Error{ErrorCode::forbidden}); }
        if (time) {
            const auto final_lease = options_.authorize_time(ctx.principal);
            if (!final_lease || !final_lease->valid() || !it->admission->valid()) { return finish(mc::Error{ErrorCode::forbidden}); }
        }
        if ((primary && options_.primary() != primary) || (polling && options_.polling() != polling) ||
            (time && options_.time() != time)) { return finish(mc::Error{ErrorCode::view_changed}); }
        if (time && !time_ready(time, s.get())) { return finish(mc::Error{ErrorCode::view_unavailable}); }
        if (primary && primary->diagnostics().lifecycle != OwnerLifecycle::running) { return finish(mc::Error{ErrorCode::view_unavailable}); }
        if (Clock::now() >= time_at(it->deadline)) { return finish(mc::Error{ErrorCode::deadline_expired}); }
        if (result.inventory && Clock::now() >= time_at(result.inventory->valid_until_ns)) { return finish(mc::Error{ErrorCode::deadline_expired}); }
        // Point-in-time metadata only: prepare/admission must recheck live CAS,
        // reset/producer generations and acquire its own physical generation pin.
        return finish(std::move(result));
    }
};
}
std::shared_ptr<mc::Handler> make_config_catalog_ipc_adapter(ConfigCatalogIpcOptions options) {
    if (!options.primary || !options.polling || !options.authorize || !options.hardware ||
        static_cast<bool>(options.time) != static_cast<bool>(options.authorize_time)) { throw std::invalid_argument("catalog_ipc_options"); }
    return std::make_shared<Adapter>(std::move(options));
}
}
