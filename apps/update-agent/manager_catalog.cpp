#include <sbk_edge/update/development/manager_catalog.hpp>
#include <sbk_edge/ipc/time.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace sbk::edge::update::development {
namespace {
namespace mc = ipc::manager_config;
using Clock = std::chrono::steady_clock;
constexpr std::int64_t catalog_age_ns = 500'000'000;
constexpr auto capture_window = std::chrono::milliseconds(500);
CatalogReadResult fail(CatalogReadFailure why, std::string_view source = {}) { return {{}, why, source}; }
CatalogReadFailure failure(const ipc::Result<mc::Message>& response) {
    if (response.error) {
        switch (*response.error) {
        case ipc::CodecError::deadline_expired: return CatalogReadFailure::expired;
        case ipc::CodecError::clock_unavailable: case ipc::CodecError::clock_discontinuity: case ipc::CodecError::clock_mismatch: return CatalogReadFailure::clock;
        case ipc::CodecError::allocation_failed: case ipc::CodecError::resource_limit: return CatalogReadFailure::capacity;
        default: return CatalogReadFailure::unavailable;
        }
    }
    const auto* error = response.value ? std::get_if<mc::Error>(&response.value->payload) : nullptr;
    if (error) {
        if (error->code == ipc::ErrorCode::forbidden) { return CatalogReadFailure::forbidden; }
        if (error->code == ipc::ErrorCode::view_changed) { return CatalogReadFailure::conflict; }
        if (error->code == ipc::ErrorCode::deadline_expired) { return CatalogReadFailure::expired; }
    }
    return CatalogReadFailure::unavailable;
}
}
class ManagerCatalogClient::Impl {
public:
    Impl(mc::ClientOptions options, ipc::ProfileHash expected, CatalogRequirements required) : hardware(expected), source(options.clock ? options.clock : std::make_shared<platform::linux::LinuxHostClock>()), requirements(required) {
        if (std::all_of(hardware.begin(), hardware.end(), [](auto c) { return c == 0; })) { throw std::invalid_argument("catalog_hardware"); }
        options.clock = source; options.offer_config_catalog = true;
        options.offer_archive_catalog = requirements.archive;
        options.offer_time_policy_catalog = requirements.time_policy;
        options.offer_storage_inventory = requirements.storage_inventory;
        if (requirements.storage_inventory && std::find(options.required_features.begin(), options.required_features.end(), mc::storage_inventory_v1) == options.required_features.end()) {
            options.required_features.emplace_back(mc::storage_inventory_v1);
        }
        if (requirements.archive && std::find(options.required_features.begin(), options.required_features.end(), mc::archive_catalog_v1) == options.required_features.end()) {
            options.required_features.emplace_back(mc::archive_catalog_v1);
        }
        if (requirements.time_policy && std::find(options.required_features.begin(), options.required_features.end(), mc::time_policy_catalog_v1) == options.required_features.end()) {
            options.required_features.emplace_back(mc::time_policy_catalog_v1);
        }
        if (std::find(options.required_features.begin(), options.required_features.end(), mc::config_catalog_read_v1) == options.required_features.end()) {
            options.required_features.emplace_back(mc::config_catalog_read_v1);
        }
        client = std::make_unique<mc::Client>(std::move(options));
    }
    CatalogReadResult capture(Clock::time_point requested, std::stop_token cancel) {
        if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
        if (stopped || clock_failed) { return fail(CatalogReadFailure::clock); }
        const auto deadline = std::min(requested, Clock::now() + capture_window);
        if (deadline <= Clock::now()) { return fail(CatalogReadFailure::expired); }
        if (!sample_clock()) { return fail(CatalogReadFailure::clock); }
        ManagerConfigCatalog result;
        const std::array sources{mc::CatalogOwner::primary, mc::CatalogOwner::polling};
        for (std::size_t i = 0; i < sources.size(); ++i) {
            if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
            auto response = client->call(mc::GetConfigCatalog{sources[i], {}, requirements.storage_inventory}, deadline);
            if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
            if (!sample_clock()) { return fail(CatalogReadFailure::clock); }
            const auto* catalog = response.value ? std::get_if<mc::ConfigCatalog>(&response.value->payload) : nullptr;
            if (!catalog) { return fail(failure(response), i == 0 ? "site" : "polling"); }
            if (catalog->inventory.has_value() != requirements.storage_inventory) { return fail(CatalogReadFailure::unverified); }
            const auto& h = response.value->header;
            if (!h.server_instance || h.host_boot != identity->boot || h.clock != identity_clock() || catalog->owner != sources[i] || catalog->hardware != hardware) { return fail(CatalogReadFailure::invalid); }
            if (i == 0) { result.manager = *h.server_instance; result.host_boot = h.host_boot; result.clock = h.clock; }
            else if (result.manager != *h.server_instance || result.host_boot != h.host_boot || result.clock != h.clock) { return fail(CatalogReadFailure::conflict); }
            if (progress[i] && progress[i]->producer == catalog->producer && progress[i]->sequence >= catalog->sequence) { return fail(CatalogReadFailure::progress); }
            progress[i] = Progress{catalog->producer, catalog->sequence};
            result.owners[i] = std::move(std::get<mc::ConfigCatalog>(response.value->payload));
        }
        if (requirements.time_policy) {
            if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
            auto response = client->call(mc::GetConfigCatalog{mc::CatalogOwner::time_policy, {}, requirements.storage_inventory}, deadline);
            if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
            if (!sample_clock()) { return fail(CatalogReadFailure::clock); }
            const auto* catalog = response.value ? std::get_if<mc::ConfigCatalog>(&response.value->payload) : nullptr;
            if (!catalog) { return fail(failure(response), "time_policy"); }
            if (catalog->inventory.has_value() != requirements.storage_inventory) { return fail(CatalogReadFailure::unverified); }
            const auto& header = response.value->header;
            if (header.server_instance != result.manager || header.host_boot != result.host_boot || header.clock != result.clock) { return fail(CatalogReadFailure::conflict); }
            if (catalog->owner != mc::CatalogOwner::time_policy || catalog->hardware != hardware) { return fail(CatalogReadFailure::invalid); }
            if (time_progress && time_progress->producer == catalog->producer &&
                (time_progress->sequence >= catalog->sequence || time_progress->sampled_ns > catalog->sampled_ns)) { return fail(CatalogReadFailure::progress); }
            time_progress = Progress{catalog->producer, catalog->sequence, catalog->sampled_ns};
            result.time_policy = std::move(std::get<mc::ConfigCatalog>(response.value->payload));
        }
        if (requirements.archive) {
            if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
            auto response = client->call(mc::ArchiveCatalogQuery{mc::GetArchiveCatalog{}}, deadline);
            if (cancel.stop_requested()) { return fail(CatalogReadFailure::cancelled); }
            const auto now = sample_clock(); if (!now) { return fail(CatalogReadFailure::clock); }
            const auto* reply = response.value ? std::get_if<mc::ArchiveCatalogReply>(&response.value->payload) : nullptr;
            const auto* archive = reply ? std::get_if<mc::ArchiveCatalogData>(&reply->result) : nullptr;
            if (!archive) { return fail(failure(response), "archive"); }
            const auto& header = response.value->header;
            if (header.server_instance != result.manager || header.host_boot != result.host_boot || header.clock != result.clock) { return fail(CatalogReadFailure::conflict); }
            if (archive->hardware != hardware || !mc::valid_archive_catalog(*archive, *now)) { return fail(CatalogReadFailure::invalid); }
            if (!archive->lineage) { return fail(CatalogReadFailure::unverified); }
            if (archive_progress && archive_progress->producer == archive->producer) {
                if (archive->sequence < archive_progress->sequence || archive->sampled_ns < archive_progress->sampled_ns ||
                    (archive->sequence == archive_progress->sequence && (*archive != *archive_progress || archive_manager != result.manager)) ||
                    (archive->sequence > archive_progress->sequence && (archive->sampled_ns <= archive_progress->sampled_ns || archive->lineage != archive_progress->lineage))) {
                    return fail(CatalogReadFailure::progress);
                }
            }
            archive_progress = *archive; archive_manager = result.manager; result.archive = *archive;
        }
        const auto now = sample_clock(); if (!now) { return fail(CatalogReadFailure::clock); }
        auto earliest = std::min(result.owners[0].sampled_ns, result.owners[1].sampled_ns);
        if (result.time_policy) { earliest = std::min(earliest, result.time_policy->sampled_ns); }
        if (earliest < 0 || *now < earliest || earliest > std::numeric_limits<std::int64_t>::max() - catalog_age_ns) { return fail(CatalogReadFailure::invalid); }
        result.captured_ns = *now;
        result.valid_until_ns = std::min(earliest + catalog_age_ns, std::chrono::duration_cast<std::chrono::nanoseconds>(deadline.time_since_epoch()).count());
        if (result.archive) { result.valid_until_ns = std::min(result.valid_until_ns, result.archive->valid_until_ns); }
        for (const auto& owner : result.owners) { if (owner.inventory) { result.valid_until_ns = std::min(result.valid_until_ns, owner.inventory->valid_until_ns); } }
        if (result.time_policy && result.time_policy->inventory) { result.valid_until_ns = std::min(result.valid_until_ns, result.time_policy->inventory->valid_until_ns); }
        if (Clock::now() >= deadline || *now >= result.valid_until_ns) { return fail(CatalogReadFailure::expired); }
        return {std::move(result), CatalogReadFailure::none};
    }
    void stop() noexcept { stopped = true; client->stop(); }
private:
    struct Progress { ipc::Uuid producer; std::uint64_t sequence; std::int64_t sampled_ns{}; };
    ipc::ProfileHash hardware;
    std::shared_ptr<const platform::linux::HostClockSource> source;
    std::unique_ptr<mc::Client> client;
    ipc::ClockGuard guard;
    std::optional<platform::linux::HostClockSample> identity;
    std::array<std::optional<Progress>, 2> progress;
    std::optional<Progress> time_progress;
    std::optional<mc::ArchiveCatalogData> archive_progress;
    ipc::Uuid archive_manager{};
    const CatalogRequirements requirements;
    bool clock_failed{}, stopped{};
    ipc::ClockIdentity identity_clock() const { return {ipc::ClockMode::time_namespace, identity->namespace_device, identity->namespace_inode}; }
    std::optional<std::int64_t> sample_clock() {
        if (clock_failed) { return {}; }
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            const auto s = source->sample();
            if (!s || !s->namespace_inode || s->boot == ipc::Uuid{}) { continue; }
            if (identity && (s->boot != identity->boot || s->namespace_device != identity->namespace_device || s->namespace_inode != identity->namespace_inode ||
                s->monotonic_before_ns < identity->monotonic_after_ns)) { clock_failed = true; return {}; }
            if (guard.observe({s->monotonic_before_ns, s->boottime_ns, s->monotonic_after_ns})) { continue; }
            identity = *s; return s->monotonic_after_ns;
        }
        clock_failed = true; return {};
    }
};
ManagerCatalogClient::ManagerCatalogClient(mc::ClientOptions options, ipc::ProfileHash hardware, bool archive) : ManagerCatalogClient(std::move(options), hardware, CatalogRequirements{archive, false}) {}
ManagerCatalogClient::ManagerCatalogClient(mc::ClientOptions options, ipc::ProfileHash hardware, CatalogRequirements requirements) : impl_(std::make_unique<Impl>(std::move(options), hardware, requirements)) {}
ManagerCatalogClient::~ManagerCatalogClient() = default;
CatalogReadResult ManagerCatalogClient::capture(Clock::time_point deadline, std::stop_token cancel) noexcept {
    try { return impl_->capture(deadline, cancel); }
    catch (const std::bad_alloc&) { return fail(CatalogReadFailure::capacity); }
    catch (...) { return fail(CatalogReadFailure::invalid); }
}
void ManagerCatalogClient::stop() noexcept { impl_->stop(); }
std::string_view catalog_failure_name(CatalogReadFailure f) noexcept {
    switch (f) {
    case CatalogReadFailure::none: return "none"; case CatalogReadFailure::unavailable: return "unavailable";
    case CatalogReadFailure::forbidden: return "forbidden"; case CatalogReadFailure::conflict: return "conflict";
    case CatalogReadFailure::expired: return "expired"; case CatalogReadFailure::invalid: return "invalid";
    case CatalogReadFailure::clock: return "clock"; case CatalogReadFailure::progress: return "progress";
    case CatalogReadFailure::capacity: return "capacity"; case CatalogReadFailure::cancelled: return "cancelled";
    case CatalogReadFailure::unverified: return "unverified";
    }
    return "invalid";
}
}
