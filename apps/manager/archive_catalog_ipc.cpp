#include <sbk_edge/manager/archive_catalog_ipc.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <algorithm>
#include <chrono>
#include <new>
#include <stdexcept>
#include <utility>

namespace sbk::edge::manager {
namespace {
namespace mc = ipc::manager_config;
using ipc::ErrorCode;
template<class T> bool nonzero(const T& value) { return std::any_of(value.begin(), value.end(), [](auto byte) { return byte != 0; }); }
bool principal(std::string_view value) {
    return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}
struct Contribution {
    mc::ArchiveCatalogData original;
    ipc::Uuid transport{};
    std::int64_t effective_until{};
};
class Adapter final : public mc::Handler {
public:
    explicit Adapter(ArchiveCatalogIpcOptions options) : options_(std::move(options)) {
        if (!nonzero(options_.hardware) || !nonzero(options_.station) || options_.common_address == 0 || options_.common_address >= 65535 ||
            !principal(options_.publisher) || !options_.authorize_publisher || !options_.authorize_reader) { throw std::invalid_argument("archive_catalog_options"); }
    }
    void tick(std::int64_t now) override {
        if (!observe(now)) { visible_ = false; }
        if (last_ && now >= last_->effective_until) { visible_ = false; }
        if (options_.fallback) { options_.fallback->tick(now); }
    }
    void closed() noexcept override {
        last_.reset(); last_now_.reset(); visible_ = false; clock_failed_ = false;
        if (options_.fallback) { options_.fallback->closed(); }
    }
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx, const mc::Payload& payload) override {
        const auto* query = std::get_if<mc::ArchiveCatalogQuery>(&payload);
        if (!query) { return options_.fallback ? options_.fallback->handle(ctx, payload) : mc::Payload{mc::Error{ErrorCode::unsupported_operation}}; }
        try {
            if (!principal(ctx.principal) || !nonzero(ctx.transport_session) || !nonzero(ctx.request_id) || ctx.now_ns < 0) { return mc::Error{ErrorCode::bad_request}; }
            const auto now = read_clock();
            if (!observe(now) || ctx.now_ns > now) { visible_ = false; clock_failed_ = true; return mc::Error{ErrorCode::clock_domain_mismatch}; }
            if (ctx.deadline_ns <= now) { return mc::Error{ErrorCode::deadline_expired}; }
            if (ctx.deadline_ns - ctx.now_ns > ipc::limits::max_ttl_ns) { return mc::Error{ErrorCode::bad_request}; }
            if (const auto* data = std::get_if<mc::ArchiveCatalogData>(&query->action)) { return publish(ctx, *data, now); }
            return read(ctx, std::get<mc::GetArchiveCatalog>(query->action), now);
        } catch (const std::bad_alloc&) { visible_ = false; return mc::Error{ErrorCode::resource_limit}; }
        catch (...) { visible_ = false; return mc::Error{ErrorCode::internal}; }
    }
private:
    ArchiveCatalogIpcOptions options_;
    std::optional<Contribution> last_;
    std::optional<std::int64_t> last_now_;
    bool visible_{}, clock_failed_{};
    std::int64_t read_clock() const {
        return options_.monotonic_now ? options_.monotonic_now() :
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    bool observe(std::int64_t now) {
        if (now < 0 || (last_now_ && now < *last_now_)) { clock_failed_ = true; }
        if (clock_failed_) { return false; }
        last_now_ = now; return true;
    }
    bool allowed_publisher() {
        if (!options_.authorize_publisher(options_.publisher)) { visible_ = false; return false; }
        return true;
    }
    mc::Payload publish(const mc::RequestContext& ctx, const mc::ArchiveCatalogData& data, std::int64_t now) {
        if (ctx.principal != options_.publisher) { return mc::Error{ErrorCode::forbidden}; }
        if (!allowed_publisher()) { return mc::Error{ErrorCode::forbidden}; }
        if (data.valid_until_ns <= now) { return mc::Error{ErrorCode::deadline_expired}; }
        if (!mc::valid_archive_catalog(data, now)) { return mc::Error{ErrorCode::bad_request}; }
        if (data.hardware != options_.hardware || data.station != options_.station || data.common_address != options_.common_address) {
            visible_ = false; return mc::Error{ErrorCode::view_changed};
        }
        bool duplicate{};
        if (last_) {
            const auto& previous = last_->original;
            if ((last_->transport != ctx.transport_session || data.producer != previous.producer) && now < last_->effective_until) { return mc::Error{ErrorCode::busy}; }
            if (data.producer == previous.producer) {
                if (data.sequence < previous.sequence || data.sampled_ns < previous.sampled_ns) { return mc::Error{ErrorCode::view_changed}; }
                if (data.sequence == previous.sequence) {
                    if (data != previous) { return mc::Error{ErrorCode::view_changed}; } duplicate = true;
                } else if (data.sampled_ns <= previous.sampled_ns || data.lineage != previous.lineage) {
                    visible_ = false; return mc::Error{ErrorCode::view_changed};
                }
            } else if (data.sampled_ns <= previous.sampled_ns) { return mc::Error{ErrorCode::view_changed}; }
        }
        // Policy callbacks and the original window are checked again immediately
        // before committing the fixed-size contribution; no callback after it.
        if (!allowed_publisher()) { return mc::Error{ErrorCode::forbidden}; }
        now = read_clock();
        if (!observe(now)) { visible_ = false; return mc::Error{ErrorCode::clock_domain_mismatch}; }
        if (ctx.deadline_ns <= now || data.valid_until_ns <= now) { return mc::Error{ErrorCode::deadline_expired}; }
        if (!duplicate) {
            last_ = Contribution{data, ctx.transport_session, std::min(data.valid_until_ns, ctx.deadline_ns)}; visible_ = true;
        }
        return mc::ArchiveCatalogReply{mc::ArchiveCatalogAck{data.producer, data.sequence}};
    }
    mc::Payload read(const mc::RequestContext& ctx, const mc::GetArchiveCatalog& query, std::int64_t now) {
        if (!options_.authorize_reader(ctx.principal)) { return mc::Error{ErrorCode::forbidden}; }
        if (!allowed_publisher() || !visible_ || !last_ || now >= last_->effective_until) { return mc::Error{ErrorCode::view_unavailable}; }
        const auto& data = last_->original;
        if ((query.expected_producer && *query.expected_producer != data.producer) ||
            (query.expected_branch && (!data.lineage || *query.expected_branch != data.lineage->branch))) { return mc::Error{ErrorCode::view_changed}; }
        auto projected = data; projected.valid_until_ns = last_->effective_until;
        if (!options_.authorize_reader(ctx.principal)) { return mc::Error{ErrorCode::forbidden}; }
        if (!allowed_publisher()) { return mc::Error{ErrorCode::view_unavailable}; }
        now = read_clock();
        if (!observe(now)) { visible_ = false; return mc::Error{ErrorCode::clock_domain_mismatch}; }
        if (ctx.deadline_ns <= now) { return mc::Error{ErrorCode::deadline_expired}; }
        if (!visible_ || now >= projected.valid_until_ns) { return mc::Error{ErrorCode::view_unavailable}; }
        return mc::ArchiveCatalogReply{std::move(projected)};
    }
};
}
std::shared_ptr<ipc::manager_config::Handler> make_archive_catalog_ipc_adapter(ArchiveCatalogIpcOptions options) {
    return std::make_shared<Adapter>(std::move(options));
}
}
