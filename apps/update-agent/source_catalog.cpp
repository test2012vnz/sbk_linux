#include <sbk_edge/update/development/source_catalog.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
namespace mc = ipc::manager_config;
constexpr std::array<std::string_view, 3> components{"manager", "runtime", "connector"};
constexpr std::array<std::string_view, 3> startup_ids{"sbk.manager.run-config", "sbk.runtime.run-config", "sbk.connector.run-config"};
constexpr std::int64_t source_age_ms = 500;
void need(bool value) { if (!value) { throw std::invalid_argument("storage_source"); } }
template<class Bytes> bool present(const Bytes& bytes) { return std::any_of(bytes.begin(), bytes.end(), [](auto b) { return b != 0; }); }
template<class Bytes> std::string hex(const Bytes& bytes) {
    constexpr char digits[] = "0123456789abcdef"; std::string out; out.reserve(bytes.size() * 2);
    for (auto byte : bytes) { out += digits[byte >> 4U]; out += digits[byte & 15U]; } return out;
}
template<class Bytes> Bytes unhex(const Json& value) {
    need(value.is_string()); const auto& text = value.get_ref<const std::string&>(); Bytes out{}; need(text.size() == out.size() * 2);
    auto nibble = [](char c) -> unsigned { if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        need(c >= 'a' && c <= 'f'); return static_cast<unsigned>(c - 'a' + 10); };
    for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<std::uint8_t>(nibble(text[i * 2]) * 16 + nibble(text[i * 2 + 1])); }
    need(present(out)); return out;
}
Digest sha(std::string_view bytes) { const auto hash = config::OpenSslProfileHasher{}.digest(bytes); need(hash.has_value()); return unhex<Digest>(*hash); }
std::uint64_t number(const Json& value, std::uint64_t high) {
    need(value.is_number_integer() && value >= 0 && value <= high); return value.get<std::uint64_t>();
}
Json parse(std::string_view bytes) {
    need(!bytes.empty() && bytes.size() <= 16U * 1024U); std::vector<std::set<std::string>> keys; unsigned events{};
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        need(depth <= 12 && ++events <= 4096);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { need(!keys.empty() && keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); } return true;
    });
}
void startup_valid(const StartupInventory& source) {
    need(present(source.supervisor) && present(source.context.hardware) && present(source.context.config) && present(source.context.data) &&
        source.sampled_ms >= 0 && source.sampled_ms <= std::numeric_limits<std::int64_t>::max() / 4);
    need(source.archive_profile == "evn.legacy-v1" || source.archive_profile == "evn.2026-v1");
    std::set<std::uint32_t> pids;
    for (std::size_t i = 0; i < components.size(); ++i) {
        const auto& entry = source.services[i]; need(entry.component == components[i] && entry.pid > 0 && entry.pid <= INT32_MAX && pids.insert(entry.pid).second);
        need(entry.metadata.schema_id == startup_ids[i] && entry.metadata.schema_version >= 1 && entry.metadata.schema_version <= (i == 0 ? 2U : 1U));
        (void)unhex<Digest>(entry.metadata.sha256);
    }
}
std::uint32_t version(const std::string& text) {
    need(!text.empty() && text.size() <= 5);
    std::uint32_t value{}; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    need(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value > 0 && value <= 65535 && std::to_string(value) == text); return value;
}
std::vector<StoredFormat> formats(const mc::ConfigCatalog& source, mc::CatalogOwner kind) {
    need(source.owner == kind && present(source.producer) && source.sequence > 0 && source.sampled_ns >= 0 && source.current.revision > 0 &&
        present(source.current.store) && present(source.current.epoch) && present(source.current.generation) && present(source.content));
    need(source.generation_metadata_format >= 1 && source.generation_metadata_format <= 2 && source.store_metadata_format >= 1 && source.store_metadata_format <= 3);
    std::vector<StoredFormat> out{{"sbk.config.generation", source.generation_metadata_format}, {"sbk.config.store", source.store_metadata_format}};
    const auto document = [&](std::string_view name, std::string_view schema, std::uint32_t maximum) {
        const auto found = std::find_if(source.documents.begin(), source.documents.end(), [&](const auto& d) { return d.name == name; });
        need(found != source.documents.end() && found->schema_id == schema); const auto v = version(found->schema_version); need(v <= maximum);
        out.push_back({std::string(schema), v});
    };
    if (kind == mc::CatalogOwner::primary) {
        need(source.documents.size() == 2); document("site.json", "sbk.config.site", 1); document("network.json", "sbk.config.network", 2);
    } else if (kind == mc::CatalogOwner::polling) { need(source.documents.size() == 1); document("devices.json", "sbk.polling", 1); }
    else { need(source.documents.size() == 1); document("time.json", "sbk.config.time", 1); }
    if (source.inventory) {
        const auto& inventory = *source.inventory;
        need(present(inventory.digest) && inventory.binding_count >= 1 && inventory.binding_count <= 8 && inventory.generation_count >= 1 && inventory.generation_count <= 8 &&
            inventory.began_ns >= 0 && inventory.began_ns <= source.sampled_ns && inventory.valid_until_ns > source.sampled_ns &&
            inventory.valid_until_ns - inventory.began_ns <= 500'000'000 && inventory.formats.size() >= 6 && inventory.formats.size() <= 16);
        std::vector<StoredFormat> actual;
        std::string_view previous;
        for (const auto& row : inventory.formats) {
            need(!row.id.empty() && row.id.size() <= 64 && (previous.empty() || previous < row.id)); previous = row.id;
            if (row.observed) {
                need(row.observed->minimum > 0 && row.observed->minimum <= row.observed->maximum && row.observed->maximum <= 65535);
                actual.push_back({row.id, 0, SchemaRange{row.observed->minimum, row.observed->maximum}, false});
            } else { actual.push_back({row.id, 0, {}, true}); }
        }
        const auto find = [&](std::string_view id) -> const StoredFormat& {
            const auto found = std::find_if(actual.begin(), actual.end(), [&](const auto& row) { return row.id == id; });
            need(found != actual.end()); return *found;
        };
        for (const auto& active : out) {
            const auto& found = find(active.id);
            need(found.observed_range && found.observed_range->minimum <= active.version && found.observed_range->maximum >= active.version);
        }
        const auto& binding = find("sbk.config.binding");
        need(binding.observed_range && binding.observed_range->minimum == 1 && binding.observed_range->maximum == 1);
        const auto& operations = find("sbk.config.operations");
        need(operations.observed_range && operations.observed_range->minimum == operations.observed_range->maximum && operations.observed_range->maximum <= std::min(source.store_metadata_format, 2U));
        const auto& control = find("sbk.config.store");
        need(control.observed_range && control.observed_range->minimum == source.store_metadata_format && control.observed_range->maximum == source.store_metadata_format);
        for (auto id : {"sbk.config.reset", "sbk.config.reset-protocol"}) {
            const auto& record = find(id);
            need(source.store_metadata_format == 3 ? (record.observed_range && record.observed_range->minimum == 1 && record.observed_range->maximum == 1) : record.known_absent);
        }
        return actual;
    }
    return out;
}
ServiceContext context(const ManagerConfigCatalog& source, std::string_view profile) {
    const auto& site = source.owners[0].current; const auto& polling = source.owners[1].current; const auto& time = source.time_policy->current;
    Json configuration = Json::array({"sbk.edge.ota-service-config.v1", hex(site.epoch), hex(site.generation), site.revision,
        hex(polling.epoch), hex(polling.generation), polling.revision});
    configuration.push_back(Json::array({"sbk.edge.time-policy.v1", hex(time.store), hex(time.epoch), hex(time.generation), time.revision}));
    const auto& archive = *source.archive;
    const auto data = Json::array({"sbk.edge.ota-service-data.v1", archive.data_schema, hex(archive.station), archive.common_address, profile});
    return {source.owners[0].hardware, sha(configuration.dump()), sha(data.dump())};
}
}
std::optional<StorageCatalogSettings> parse_storage_catalog_settings(std::string_view bytes) noexcept {
    try {
        need(bytes.size() <= 8192); const auto value = parse(bytes);
        const auto schema = number(value.at("schema_version"), 3);
        need(value.is_object() && ((schema == 1 && value.size() == 4) || (schema >= 2 && value.size() == 5)));
        const auto path = [&](const Json& input) {
            const auto text = input.get<std::string>(); std::filesystem::path result(text);
            need(!text.empty() && text.size() <= 1024 && text.find('\0') == text.npos && result.is_absolute() && result.lexically_normal() == result); return result;
        };
        auto metadata = config::describe_startup(bytes, "sbk.update.catalog-config", static_cast<std::uint32_t>(schema)); need(metadata.has_value());
        StorageCatalogSettings settings{path(value.at("hardware")), path(value.at("endpoint")), path(value.at("keys")), std::move(*metadata)};
        if (schema >= 2) {
            const auto& startup = value.at("startup"); const auto& files = startup.at("files");
            need(startup.is_object() && startup.size() == (schema == 3 ? 3U : 2U) && files.is_object() && files.size() == components.size());
            StartupFilePaths paths{path(startup.at("root")), {}}; std::set<std::string> unique;
            for (std::size_t i = 0; i < components.size(); ++i) {
                paths.files[i] = files.at(components[i]).get<std::string>();
                need(deployment_relative_path(paths.files[i]) && unique.insert(paths.files[i]).second);
            }
            if (schema == 3) {
                const auto& publisher = startup.at("supervisor");
                need(publisher.is_object() && publisher.size() == 2);
                paths.supervisor = SupervisorPublicationPath{path(publisher.at("root")), publisher.at("path").get<std::string>()};
                need(deployment_relative_path(paths.supervisor->path) &&
                    (paths.supervisor->root != paths.root || !unique.contains(paths.supervisor->path)));
            }
            settings.startup = std::move(paths);
        }
        return settings;
    } catch (...) { return {}; }
}
namespace {
StartupInventory startup_document(const Json& value, const ServiceContext& parsed_context,
                                  const std::optional<Digest>& fallback_source_plan = {}) {
        need(number(value.at("schema_version"), 1) == 1 && value.at("maintenance").is_null());
        const auto& services = value.at("services"); need(services.is_object() && services.size() <= 8);
        StartupInventory out; out.supervisor = unhex<Identity>(value.at("supervisor_instance")); out.context = parsed_context;
        out.sampled_ms = static_cast<std::int64_t>(number(value.at("sampled_ms"), std::numeric_limits<std::int64_t>::max() / 4));
        for (std::size_t i = 0; i < components.size(); ++i) {
            const auto& service = services.at(components[i]); const auto& startup = service.at("startup"); const auto& health = service.at("health");
            const bool held_source = components[i] == std::string_view("manager") && fallback_source_plan &&
                health.at("state") == "degraded" && health.at("scope").contains("held_source_plan") &&
                unhex<Digest>(health.at("scope").at("held_source_plan")) == *fallback_source_plan;
            need(service.at("ready") == true && service.at("ready").is_boolean() && service.at("paused") == false &&
                 service.at("paused").is_boolean() && (health.at("state") == "healthy" || held_source));
            need(startup.is_object() && startup.size() == 3 && startup.contains("schema_id") && startup.contains("schema_version") && startup.contains("sha256"));
            out.services[i] = {std::string(components[i]), static_cast<std::uint32_t>(number(service.at("pid"), INT32_MAX)),
                {startup.at("schema_id").get<std::string>(), static_cast<std::uint32_t>(number(startup.at("schema_version"), 65535)), startup.at("sha256").get<std::string>()}};
        }
        out.archive_profile = services.at("connector").at("health").at("scope").at("archive_profile").get<std::string>();
        startup_valid(out); return out;
}
bool same_startup(const StartupInventory& a, const StartupInventory& b) {
    if (a.supervisor != b.supervisor || a.context != b.context || a.archive_profile != b.archive_profile) { return false; }
    for (std::size_t i = 0; i < a.services.size(); ++i) {
        if (a.services[i].component != b.services[i].component || a.services[i].pid != b.services[i].pid || a.services[i].metadata != b.services[i].metadata) { return false; }
    }
    return true;
}
std::uint64_t decimal(const Json& value) {
    need(value.is_string()); const auto& text = value.get_ref<const std::string&>(); need(!text.empty() && text.size() <= 20);
    std::uint64_t out{}; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
    need(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::to_string(out) == text); return out;
}
std::int64_t signed_decimal(const Json& value) {
    need(value.is_string()); const auto& text = value.get_ref<const std::string&>(); need(!text.empty() && text.size() <= 20);
    std::int64_t out{}; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), out);
    need(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::to_string(out) == text); return out;
}
void exact_fields(const Json& value, std::initializer_list<const char*> fields) {
    need(value.is_object() && value.size() == fields.size()); for (const auto* field : fields) { need(value.contains(field)); }
}
platform::linux::ExecutableFileIdentity parse_image(const Json& image) {
    exact_fields(image, {"device", "inode", "bytes", "uid", "gid", "mode", "links", "modified", "changed"});
    const auto& modified = image.at("modified"); const auto& changed = image.at("changed");
    need(modified.is_array() && modified.size() == 2 && changed.is_array() && changed.size() == 2);
    platform::linux::ExecutableFileIdentity result{decimal(image.at("device")), decimal(image.at("inode")), decimal(image.at("bytes")),
        static_cast<std::uint32_t>(number(image.at("uid"), UINT32_MAX)), static_cast<std::uint32_t>(number(image.at("gid"), UINT32_MAX)),
        static_cast<std::uint32_t>(number(image.at("mode"), UINT32_MAX)), static_cast<std::uint32_t>(number(image.at("links"), UINT32_MAX)),
        signed_decimal(modified[0]), signed_decimal(changed[0]), static_cast<std::uint32_t>(number(modified[1], 999999999)),
        static_cast<std::uint32_t>(number(changed[1], 999999999))};
    need(result.inode && result.bytes && result.links == 1); return result;
}
std::int64_t publication_until(const Json& value, const ClockPair& now, std::int64_t suspend) {
    constexpr auto limit = std::numeric_limits<std::int64_t>::max() / 4;
    const auto mono = static_cast<std::int64_t>(number(value.at("sampled_ms"), limit));
    const auto boot = static_cast<std::int64_t>(number(value.at("sampled_boottime_ms"), limit));
    need(now.monotonic_ms >= mono && now.monotonic_ms - mono < source_age_ms && now.monotonic_ms <= limit && now.boottime_ms >= 0 && now.boottime_ms <= limit);
    const auto delta = (boot - mono) - (now.boottime_ms - now.monotonic_ms);
    need(delta >= -suspend && delta <= suspend); return mono + source_age_ms;
}
}
std::optional<StartupInventory> parse_startup_inventory(std::string_view bytes) noexcept {
    try {
        const auto parsed_context = service_context(bytes); if (!parsed_context) { return {}; }
        return startup_document(parse(bytes), *parsed_context);
    } catch (...) { return {}; }
}
struct SupervisorStartupView::Impl {
    StartupInventory startup;
    std::array<SupervisedProcess, 3> processes;
    platform::linux::ProcessBirth publisher;
    std::uint64_t sequence{};
    std::int64_t until{};
    std::shared_ptr<const platform::linux::ProtectedPublication> publication;
    std::shared_ptr<const platform::linux::ObservedLinuxSystem> system;
    std::shared_ptr<const platform::linux::LiveProcessSet> live;
    mutable platform::linux::ReleaseFilesError fenced{platform::linux::ReleaseFilesError::none};
};
SupervisorStartupView::SupervisorStartupView(std::unique_ptr<Impl> value) : impl_(std::move(value)) {}
SupervisorStartupView::~SupervisorStartupView() = default;
const StartupInventory& SupervisorStartupView::startup() const noexcept { return impl_->startup; }
std::string_view SupervisorStartupView::publication_bytes() const noexcept { return impl_->publication->bytes(); }
std::span<const SupervisedProcess> SupervisorStartupView::processes() const noexcept { return impl_->processes; }
platform::linux::ProcessBirth SupervisorStartupView::publisher() const noexcept { return impl_->publisher; }
std::uint64_t SupervisorStartupView::sequence() const noexcept { return impl_->sequence; }
std::int64_t SupervisorStartupView::valid_until_ms() const noexcept { return impl_->until; }
bool SupervisorStartupView::same_context(const SupervisorStartupView& other) const noexcept {
    return same_startup(impl_->startup, other.impl_->startup) && impl_->processes == other.impl_->processes &&
        impl_->publisher == other.impl_->publisher && other.impl_->sequence >= impl_->sequence &&
        other.impl_->startup.sampled_ms >= impl_->startup.sampled_ms;
}
platform::linux::ReleaseFilesError SupervisorStartupView::check(const UpdateWindow& window) const noexcept {
    using Error = platform::linux::ReleaseFilesError; auto& p = *impl_;
    if (p.fenced != Error::none) { return p.fenced; }
    for (const auto error : {p.publication->check(window), p.system->check(window), p.live->check(window)}) {
        if (error != Error::none) { p.fenced = error; return error; }
    }
    const auto now = window.sample(); if (!now || now->monotonic_ms >= p.until) { p.fenced = Error::window_closed; }
    return p.fenced;
}
platform::linux::ReleaseFilesError SupervisorStartupView::match_current(const platform::linux::VerifiedReleaseFiles& current, const UpdateWindow& window) const noexcept {
    using Error = platform::linux::ReleaseFilesError;
    if (const auto error = check(window); error != Error::none) { return error; }
    if (current.role() != InstallationRole::current) { return Error::installation_pair; }
    for (const auto& process : impl_->processes) {
        if (const auto error = current.match_executable(process.component, process.image, window); error != Error::none) { return error; }
    }
    if (const auto error = current.match_executable("update-agent", impl_->system->facts().executable, window); error != Error::none) { return error; }
    return check(window);
}
SupervisorCapture capture_supervised_startup(const StartupFilePaths& paths,
    std::shared_ptr<const platform::linux::ObservedLinuxSystem> system, const UpdateWindow& window,
    std::optional<Digest> fallback_source_plan) noexcept {
    using Error = platform::linux::ReleaseFilesError;
    try {
        if (!paths.supervisor || !system) { return {Error::invalid_policy, {}}; }
        if (const auto error = system->check(window); error != Error::none) { return {error, {}}; }
        auto loaded = platform::linux::read_protected_publication({paths.supervisor->root, paths.supervisor->path, 0}, window);
        if (!loaded.publication) { return {loaded.error, {}}; }
        const auto bytes = loaded.publication->bytes(); const auto value = parse(bytes);
        const auto context = service_context(bytes); need(context.has_value());
        auto p = std::make_unique<SupervisorStartupView::Impl>(); p->startup = startup_document(value, *context, fallback_source_plan);
        p->publication = std::move(loaded.publication); p->system = std::move(system);
        const auto& proof = value.at("process_evidence");
        exact_fields(proof, {"version", "sequence", "pid", "birth", "boot", "namespaces", "sampled_ms", "sampled_boottime_ms"});
        need(number(proof.at("version"), 1) == 1); p->sequence = decimal(proof.at("sequence")); need(p->sequence > 0);
        p->publisher = {static_cast<std::uint32_t>(number(proof.at("pid"), INT32_MAX)), decimal(proof.at("birth"))};
        const auto& facts = p->system->facts(); need(unhex<Identity>(proof.at("boot")) == facts.boot);
        const auto& namespaces = proof.at("namespaces"); exact_fields(namespaces, {"time", "mnt", "pid"});
        const auto ns = [&](const char* name, std::uint64_t device, std::uint64_t inode) {
            const auto& scope = namespaces.at(name); exact_fields(scope, {"device", "inode"});
            need(decimal(scope.at("device")) == device && decimal(scope.at("inode")) == inode);
        };
        ns("time", facts.time_namespace_device, facts.time_namespace_inode); ns("mnt", facts.mount_namespace_device, facts.mount_namespace_inode);
        ns("pid", facts.pid_namespace_device, facts.pid_namespace_inode);
        const auto sampled = window.sample(); need(sampled.has_value());
        p->until = std::min({window.deadline_ms, p->system->valid_until_ms(), p->publication->valid_until_ms(), publication_until(proof, *sampled, window.suspend_ms)});
        std::array<platform::linux::ProcessBirth, 4> births; births[0] = p->publisher;
        for (std::size_t i = 0; i < components.size(); ++i) {
            const auto& evidence = value.at("services").at(components[i]).at("process_evidence");
            exact_fields(evidence, {"version", "pid", "birth", "uid", "gid", "cap_eff", "no_new_privileges", "image", "sampled_ms", "sampled_boottime_ms"});
            need(number(evidence.at("version"), 1) == 1 && evidence.at("cap_eff") == std::string(16, '0') &&
                evidence.at("no_new_privileges").is_boolean() && evidence.at("no_new_privileges") == true);
            SupervisedProcess process{std::string(components[i]),
                {static_cast<std::uint32_t>(number(evidence.at("pid"), INT32_MAX)), decimal(evidence.at("birth"))}, parse_image(evidence.at("image")),
                static_cast<std::uint32_t>(number(evidence.at("uid"), INT32_MAX)), static_cast<std::uint32_t>(number(evidence.at("gid"), INT32_MAX))};
            need(process.uid > 0 && process.gid > 0 && process.birth.pid == p->startup.services[i].pid);
            p->until = std::min(p->until, publication_until(evidence, *sampled, window.suspend_ms));
            births[i + 1] = process.birth; p->processes[i] = std::move(process);
        }
        auto live = platform::linux::pin_live_processes(births, window); if (!live.processes) { return {live.error, {}}; }
        p->live = std::move(live.processes); p->until = std::min(p->until, p->live->valid_until_ms());
        auto view = std::shared_ptr<const SupervisorStartupView>(new SupervisorStartupView(std::move(p)));
        const auto error = view->check(window); return {error, error == Error::none ? std::move(view) : nullptr};
    } catch (const std::bad_alloc&) { return {Error::capacity, {}}; } catch (...) { return {Error::invalid_document, {}}; }
}
std::optional<StorageSourceFacts> project_storage_sources(const ManagerConfigCatalog& source, const TrialJournalObservation& journal,
    const FileBackendStorageObservation& backend, const StartupInventory& startup) noexcept {
    try {
        startup_valid(startup); need(source.time_policy && source.archive && present(source.manager) && present(source.host_boot));
        need(journal.format_version == trial_journal_format_version && journal.snapshot && present(journal.record_sha256));
        need(backend.format_version == file_backend_storage_format_version && backend.revision >= 1 && backend.revision <= 4 &&
            present(backend.record_sha256) && present(backend.admission_sha256) && (backend.phase == BackendPhase::trial || backend.phase == BackendPhase::confirmed ||
            backend.phase == BackendPhase::rollback_pending || backend.phase == BackendPhase::rolled_back));
        need(mc::valid_archive_catalog(*source.archive, source.captured_ns) && source.archive->lineage && source.archive->data_schema == 1 && source.archive->lineage->format == 1);
        for (const auto& owner : source.owners) { need(owner.hardware == startup.context.hardware); }
        need(source.time_policy->hardware == startup.context.hardware && source.archive->hardware == startup.context.hardware && context(source, startup.archive_profile) == startup.context);
        StorageSourceFacts out;
        out.owners = {{"manager.site", "manager", "sbk.edge.site", 1, formats(source.owners[0], mc::CatalogOwner::primary)},
            {"manager.polling", "manager", "sbk.edge.polling", 1, formats(source.owners[1], mc::CatalogOwner::polling)},
            {"manager.time-policy", "manager", "sbk.config.time", 1, formats(*source.time_policy, mc::CatalogOwner::time_policy)},
            {"connector.archive", "connector", "sbk.edge.iec104-archive", source.archive->data_schema,
                {{"sbk.edge.iec104-archive", source.archive->data_schema}, {"sbk.edge.iec104-lineage", source.archive->lineage->format}}},
            {"update.state", "update-agent", "sbk.edge.update-state", 1,
                {{"sbk.edge.ota-trial", journal.format_version}, {"sbk.edge.file-backend", backend.format_version}, {"sbk.edge.file-backend-admission", 1}}}};
        for (const auto& entry : startup.services) { out.startup.push_back({entry.component, entry.metadata.schema_id, entry.metadata.schema_version}); }
        out.config_storage_inventory = source.owners[0].inventory && source.owners[1].inventory && source.time_policy->inventory;
        return out;
    } catch (...) { return {}; }
}
class StorageSourceCollector::Impl {
public:
    Impl(ManagerCatalogClient& m, TrialJournal& j, FileTrialBackend& b, platform::DurableFiles& c, LabAdmission a,
        Identity instance, Identity current_boot, config::StartupMetadata settings, std::optional<StartupFilePaths> paths) : manager(m), journal(j), backend(b), control(c), admitted(std::move(a)),
        updater(instance), boot(current_boot), configuration(std::move(settings)), startup_paths(std::move(paths)) {
        need(present(updater) && present(boot) && configuration.schema_id == "sbk.update.catalog-config" &&
            ((configuration.schema_version == 1 && !startup_paths) ||
             (configuration.schema_version == 2 && startup_paths && !startup_paths->supervisor) ||
             (configuration.schema_version == 3 && startup_paths && startup_paths->supervisor)));
        (void)unhex<Digest>(configuration.sha256);
    }
    StorageSourceResult capture(const StartupInventory* supplied, const UpdateWindow& window) {
        const auto reject = [](StorageSourceError error) { return StorageSourceResult{error, {}}; };
        if (window.stop.stop_requested()) { return reject(StorageSourceError::cancelled); }
        const auto began = window.sample(); if (!began || window.deadline_ms - window.issued.monotonic_ms > source_age_ms) { return reject(StorageSourceError::expired); }
        if (!supplied && (!startup_paths || !startup_paths->supervisor)) { return reject(StorageSourceError::startup); }
        StartupInventory startup;
        if (supplied) { startup_valid(*supplied); startup = *supplied; }
        if ((!startup_paths || !startup_paths->supervisor) &&
            (startup.sampled_ms > began->monotonic_ms || began->monotonic_ms - startup.sampled_ms >= source_age_ms)) { return reject(StorageSourceError::startup); }
        platform::linux::LinuxSystemResult system;
        platform::linux::StartupFilesResult persisted;
        SupervisorCapture supervised;
        if (startup_paths) {
            system = platform::linux::capture_linux_system(window);
            if (!system.system || system.system->facts().boot != boot) { return reject(StorageSourceError::platform); }
            if (startup_paths->supervisor) {
                supervised = capture_supervised_startup(*startup_paths, system.system, window);
                if (!supervised.view) { return {StorageSourceError::startup, {}, CatalogReadFailure::none, supervised.error, "supervisor_capture"}; }
                if (supplied && !same_startup(supervised.view->startup(), *supplied)) { return reject(StorageSourceError::context); }
                startup = supervised.view->startup();
            }
            std::array<platform::linux::StartupFileBinding, 3> bindings;
            for (std::size_t i = 0; i < bindings.size(); ++i) {
                bindings[i] = {startup.services[i].component, startup_paths->files[i], unhex<Digest>(startup.services[i].metadata.sha256)};
            }
            // Provisioner UID is bootstrap policy, never an input document field.
            persisted = platform::linux::capture_startup_files(startup_paths->root, 0, bindings, window);
            if (!persisted.files) { return {StorageSourceError::startup, {}, CatalogReadFailure::none, persisted.error, "startup_capture"}; }
        }
        const auto expected = journal.current(); if (!expected) { return reject(StorageSourceError::storage); }
        const auto before = journal.inspect(*expected, window); const auto backend_before = backend.inspect_storage(window);
        if (!before.observation || !backend_before) { return reject(StorageSourceError::storage); }
        const auto steady = std::chrono::steady_clock::now(); const auto remote_begin = window.sample();
        if (!remote_begin || remote_begin->monotonic_ms + 1 >= window.deadline_ms) { return reject(StorageSourceError::expired); }
        // Sample the steady baseline first and reserve the millisecond rounding
        // error. Local reads do not renew the original total capture deadline.
        const auto deadline = steady + std::chrono::milliseconds(window.deadline_ms - remote_begin->monotonic_ms - 1);
        auto remote = manager.capture(deadline, window.stop);
        if (!remote.catalog) { return {window.stop.stop_requested() ? StorageSourceError::cancelled : StorageSourceError::manager, {}, remote.failure}; }
        if (remote.catalog->host_boot != boot) { return reject(StorageSourceError::context); }
        if (system.system) {
            const auto& native = system.system->facts();
            if (remote.catalog->clock.mode != ipc::ClockMode::time_namespace ||
                remote.catalog->clock.namespace_device != native.time_namespace_device ||
                remote.catalog->clock.namespace_inode != native.time_namespace_inode) { return reject(StorageSourceError::context); }
        }
        if (!control.check_root().ok()) { return reject(StorageSourceError::storage); }
        const auto raw = control.read("admission.json", 4096);
        if (!raw.ok() || decode_lab_admission(raw.bytes) != admitted || !control.check_root().ok()) { return reject(StorageSourceError::conflict); }
        const auto after = journal.inspect(*expected, window); const auto backend_after = backend.inspect_storage(window);
        if (!after.observation || !backend_after) { return reject(StorageSourceError::storage); }
        if (before.observation->record_sha256 != after.observation->record_sha256 || backend_before->record_sha256 != backend_after->record_sha256 ||
            backend_after->admission_sha256 != sha(encode_lab_admission(admitted))) { return reject(StorageSourceError::conflict); }
        auto facts = project_storage_sources(*remote.catalog, *after.observation, *backend_after, startup);
        if (!facts || !facts->config_storage_inventory) { return reject(StorageSourceError::invalid); }
        facts->startup.push_back({"update-agent", configuration.schema_id, configuration.schema_version});
        facts->startup.push_back({"update-agent", "sbk.edge.file-backend-admission", 1});
        auto sampled = window.sample();
        const UpdateWindow span{window.clock, *began, window.deadline_ms, window.suspend_ms, window.stop};
        if (!sampled || !span.contains(*sampled)) { return reject(StorageSourceError::clock); }
        auto until = std::min({window.deadline_ms, remote.catalog->valid_until_ns / 1'000'000,
            startup.sampled_ms + source_age_ms, after.observation->valid_until_ms, backend_after->valid_until_ms});
        if (system.system && persisted.files) {
            if (system.system->check(window) != platform::linux::ReleaseFilesError::none) { return reject(StorageSourceError::platform); }
            if (const auto error = persisted.files->check(window); error != platform::linux::ReleaseFilesError::none) { return {StorageSourceError::startup, {}, CatalogReadFailure::none, error, "startup_recheck"}; }
            until = std::min({until, system.system->valid_until_ms(), persisted.files->valid_until_ms()});
            if (supervised.view) {
                auto after_supervisor = capture_supervised_startup(*startup_paths, system.system, window);
                if (!after_supervisor.view || !supervised.view->same_context(*after_supervisor.view)) { return reject(StorageSourceError::conflict); }
                if (const auto error = supervised.view->check(window); error != platform::linux::ReleaseFilesError::none) { return {StorageSourceError::startup, {}, CatalogReadFailure::none, error, "supervisor_recheck"}; }
                until = std::min({until, supervised.view->valid_until_ms(), after_supervisor.view->valid_until_ms()});
                supervised = std::move(after_supervisor); startup = supervised.view->startup();
            }
            sampled = window.sample();
            if (!sampled || !span.contains(*sampled)) { return reject(StorageSourceError::clock); }
        }
        if (sampled->monotonic_ms >= until) { return reject(StorageSourceError::expired); }
        if (sequence == std::numeric_limits<std::uint64_t>::max()) { return reject(StorageSourceError::capacity); }
        StorageSourceCapture result{updater, boot, ++sequence, startup, std::move(*remote.catalog), *after.observation, *backend_after,
            sha(raw.bytes), configuration, std::move(*facts), sampled->monotonic_ms, until};
        result.system = std::move(system.system); result.persisted_startup = std::move(persisted.files);
        result.supervisor = std::move(supervised.view);
        return {StorageSourceError{}, std::move(result)};
    }
    ManagerCatalogClient& manager;
    TrialJournal& journal;
    FileTrialBackend& backend;
    platform::DurableFiles& control;
    LabAdmission admitted;
    Identity updater{}, boot{};
    config::StartupMetadata configuration;
    std::optional<StartupFilePaths> startup_paths;
    std::uint64_t sequence{};
};
StorageSourceCollector::StorageSourceCollector(ManagerCatalogClient& manager, TrialJournal& journal, FileTrialBackend& backend,
    platform::DurableFiles& control, LabAdmission admitted, Identity updater, Identity boot, config::StartupMetadata configuration, std::optional<StartupFilePaths> paths)
    : impl_(std::make_unique<Impl>(manager, journal, backend, control, std::move(admitted), updater, boot, std::move(configuration), std::move(paths))) {}
StorageSourceCollector::~StorageSourceCollector() = default;
StorageSourceResult StorageSourceCollector::capture(const StartupInventory& startup, const UpdateWindow& window) noexcept {
    try { return impl_->capture(&startup, window); }
    catch (const std::bad_alloc&) { return {StorageSourceError::capacity, {}}; }
    catch (...) { return {StorageSourceError::invalid, {}}; }
}
StorageSourceResult StorageSourceCollector::capture_current(const UpdateWindow& window) noexcept {
    try { return impl_->capture(nullptr, window); }
    catch (const std::bad_alloc&) { return {StorageSourceError::capacity, {}}; }
    catch (...) { return {StorageSourceError::invalid, {}}; }
}
}
