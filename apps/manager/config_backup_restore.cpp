#include <sbk_edge/manager/config_backup_restore.hpp>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>

namespace sbk::edge::manager {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using Documents = std::array<std::string, 3>;
constexpr std::array<std::string_view, 3> names{"site.json", "network.json", "storage.json"};
constexpr std::array limits{config::site_document_max_bytes, config::network_document_max_bytes,
    config::storage_document_max_bytes};
constexpr auto ticket_lifetime = std::chrono::minutes(2);
constexpr int maximum_json_depth = 4;
constexpr std::size_t maximum_object_fields = 5;
constexpr std::size_t maximum_key_bytes = 32;

std::string sha256(std::string_view bytes) {
    std::array<unsigned char, 32> digest{};
    unsigned length{};
    if (EVP_Digest(bytes.data(), bytes.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 || length != digest.size()) {
        throw std::runtime_error("backup digest failed");
    }
    constexpr std::string_view hex = "0123456789abcdef";
    std::string out;
    out.reserve(digest.size() * 2);
    for (const auto byte : digest) {
        out.push_back(hex[byte >> 4]);
        out.push_back(hex[byte & 15]);
    }
    return out;
}

Json decode(std::string_view bytes) {
    std::array<std::set<std::string>, maximum_json_depth> keys;
    return Json::parse(bytes.begin(), bytes.end(), [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth < 0 || depth >= maximum_json_depth) { throw std::invalid_argument("backup depth"); }
        const auto level = static_cast<std::size_t>(depth);
        if (event == Json::parse_event_t::array_start) { throw std::invalid_argument("backup array"); }
        if (event == Json::parse_event_t::object_start) {
            if (depth + 1 == maximum_json_depth) { throw std::invalid_argument("backup object depth"); }
            keys[level + 1].clear();
        }
        if (event == Json::parse_event_t::key) {
            const auto& key = value.get_ref<const std::string&>();
            if (key.size() > maximum_key_bytes || keys[level].size() >= maximum_object_fields ||
                !keys[level].insert(key).second) { throw std::invalid_argument("invalid backup key set"); }
        }
        return true;
    });
}

bool shape(const Json& object, std::initializer_list<std::string_view> fields) {
    return object.is_object() && object.size() == fields.size() &&
        std::ranges::all_of(fields, [&](auto field) { return object.contains(field); });
}

Json version_json(const storage::ConfigVersion& version) {
    return {{"store_id", version.store_id}, {"binding_id", version.binding_id}, {"config_epoch", version.config_epoch},
        {"revision", version.revision}, {"generation_id", version.generation_id}};
}

auto inputs_for(const Documents& bytes) {
    return std::array<config::SiteConfigInput, 3>{{{names[0], bytes[0]}, {names[1], bytes[1]}, {names[2], bytes[2]}}};
}

bool readable(const OwnerView& view) {
    return view.authoritative() && view.status().readiness == ConfigReadiness::ready && view.version();
}
}  // namespace

class ConfigRestoreTicket final {
public:
    ConfigRestoreTicket(OwnerId session, OwnerId owner_instance, OwnerId operation, OwnerId trace,
        Clock::time_point deadline, storage::ConfigVersion expected, Documents documents, bool has_storage)
        : session_(session), owner_instance_(owner_instance), operation_(operation), trace_(trace), deadline_(deadline),
          expected_(std::move(expected)), documents_(std::move(documents)), has_storage_(has_storage) {}
private:
    const OwnerId session_, owner_instance_, operation_, trace_;
    const Clock::time_point deadline_;
    const storage::ConfigVersion expected_;
    const Documents documents_;
    const bool has_storage_;
    friend class ConfigBackupRestore;
};

ConfigBackupRestore::ConfigBackupRestore(ConfigOwner& owner, std::shared_ptr<const OwnerAuthority> authority,
    std::shared_ptr<const domain::HardwareProfile> hardware, OwnerId provisioned_board)
    : owner_(owner), authority_(std::move(authority)), hardware_(std::move(hardware)), board_(provisioned_board) {
    if (!authority_ || !hardware_) { throw std::invalid_argument("backup composition missing"); }
}

bool ConfigBackupRestore::authorized(const AuthContext& auth, const storage::ConfigVersion* target) const {
    AuthorizationScope scope{OwnerAction::save, target};
    scope.restore_site_storage = true;
    const auto grant = authority_->authorize(auth, scope);
    return grant && grant->lease && grant->lease->valid();
}

ConfigBackup ConfigBackupRestore::export_confirmed(const AuthContext& auth) const {
    try {
        if (!valid_owner_id(board_)) { return {BackupStatus::unavailable, {}}; }
        auto read = owner_.acquire_view(auth);
        if (!read.lease) { return {read.outcome == OwnerOutcome::denied ? BackupStatus::denied : BackupStatus::unavailable, {}}; }
        const auto& view = read.lease.view();
        if (!authorized(auth, view.version())) { return {BackupStatus::denied, {}}; }
        if (!readable(view) || !view.confirmed_version() || *view.confirmed_version() != *view.version()) {
            return {BackupStatus::unavailable, {}};
        }
        Json documents = Json::object();
        for (const auto& doc : view.documents()) {
            documents[doc.name] = {{"schema_id", doc.schema_id}, {"schema_version", doc.schema_version},
                {"sha256", sha256(doc.bytes)}, {"bytes", doc.bytes}};
        }
        auto packed = Json{{"schema_version", 1}, {"board_id", id_text(board_)}, {"hardware_sha256", hardware_->sha256()},
            {"source", version_json(*view.version())}, {"documents", std::move(documents)}}.dump();
        if (packed.size() > config_backup_max_bytes) { return {BackupStatus::capacity, {}}; }
        if (!authorized(auth, view.version())) { return {BackupStatus::denied, {}}; }
        return {BackupStatus::ready, std::move(packed)};
    } catch (const std::bad_alloc&) { return {BackupStatus::capacity, {}}; }
    catch (const std::exception&) { return {BackupStatus::unavailable, {}}; }
}

ConfigRestorePreview ConfigBackupRestore::preview(const AuthContext& auth, std::string_view bytes,
    OwnerId operation, OwnerId trace) const {
    ConfigRestorePreview result;
    const auto reject = [&](BackupStatus status) {
        if (status == BackupStatus::denied) { result = {}; }
        result.status = status;
        return result;
    };
    try {
        if (!valid_owner_id(board_)) { return result; }
        auto read = owner_.acquire_view(auth);
        if (!read.lease) { return reject(read.outcome == OwnerOutcome::denied ? BackupStatus::denied : BackupStatus::unavailable); }
        const auto& view = read.lease.view();
        if (!authorized(auth, view.version())) { return reject(BackupStatus::denied); }
        if (!readable(view) || view.status().source_maintenance || view.status().apply_phase == ApplyPhase::applying) { return result; }
        if (!valid_owner_id(operation) || !valid_owner_id(trace)) { return reject(BackupStatus::invalid); }
        if (bytes.size() > config_backup_max_bytes) { return reject(BackupStatus::capacity); }
        result.expected = *view.version();
        const auto packed = decode(bytes);
        if (!shape(packed, {"schema_version", "board_id", "hardware_sha256", "source", "documents"}) ||
            !packed.at("schema_version").is_number_integer()) { return reject(BackupStatus::invalid); }
        if (packed.at("schema_version") != 1) { return reject(BackupStatus::unsupported); }
        if (packed.at("board_id") != id_text(board_) || packed.at("hardware_sha256") != hardware_->sha256()) {
            return reject(BackupStatus::wrong_board);
        }
        const auto& source = packed.at("source");
        if (!shape(source, {"store_id", "binding_id", "config_epoch", "revision", "generation_id"}) ||
            !source.at("revision").is_number_unsigned() || source.at("revision") == 0 ||
            !source.at("generation_id").is_string() || !parse_owner_id(source.at("generation_id").get_ref<const std::string&>())) {
            return reject(BackupStatus::invalid);
        }
        const auto& live = *view.version();
        if (source.at("store_id") != live.store_id || source.at("binding_id") != live.binding_id ||
            source.at("config_epoch") != live.config_epoch) { return reject(BackupStatus::wrong_store); }
        const auto& documents = packed.at("documents");
        const auto has_storage = documents.contains(names[2]);
        if (!(has_storage ? shape(documents, {names[0], names[1], names[2]}) : shape(documents, {names[0], names[1]}))) {
            return reject(BackupStatus::invalid);
        }
        Documents contents;
        const auto count = has_storage ? names.size() : names.size() - 1;
        for (std::size_t i = 0; i < count; ++i) {
            const auto& item = documents.at(names[i]);
            if (!shape(item, {"schema_id", "schema_version", "sha256", "bytes"}) || !item.at("bytes").is_string()) {
                return reject(BackupStatus::invalid);
            }
            const auto& document = item.at("bytes").get_ref<const std::string&>();
            if (document.size() > limits[i]) { return reject(BackupStatus::capacity); }
            if (item.at("sha256") != sha256(document)) { return reject(BackupStatus::integrity_error); }
            contents[i] = document;
        }
        const auto inputs = inputs_for(contents);
        const auto checked = loader_.load(std::span{inputs}.first(count), hardware_);
        if (!checked.valid()) {
            if (checked.outcome == config::SiteConfigOutcome::unsupported) { return reject(BackupStatus::unsupported); }
            if (checked.outcome == config::SiteConfigOutcome::capacity) { return reject(BackupStatus::capacity); }
            return reject(BackupStatus::invalid);
        }
        for (const auto& doc : checked.bundle->documents()) {
            const auto& metadata = documents.at(doc.name);
            if (metadata.at("schema_id") != doc.schema_id || metadata.at("schema_version") != doc.schema_version) {
                return reject(BackupStatus::unsupported);
            }
            const auto current = std::ranges::find(view.documents(), doc.name, &config::SiteConfigDocument::name);
            const bool changed = current == view.documents().end() || *current != doc;
            if (doc.name == names[0]) { result.site_changed = changed; }
            if (doc.name == names[1]) { result.network_changed = changed; }
            if (doc.name == names[2]) { result.storage_changed = changed; }
        }
        if (result.network_changed) { return reject(BackupStatus::network_changed); }
        if (!has_storage && std::ranges::find(view.documents(), names[2], &config::SiteConfigDocument::name) != view.documents().end()) {
            return reject(BackupStatus::storage_missing);
        }
        if (view.site()->site_id && view.site()->site_id != checked.bundle->site().site_id) { return reject(BackupStatus::conflict); }
        if (!authorized(auth, &live)) { return reject(BackupStatus::denied); }
        result.ticket = std::make_shared<ConfigRestoreTicket>(auth.session, view.status().instance, operation, trace,
            Clock::now() + ticket_lifetime, live, std::move(contents), has_storage);
        return reject(BackupStatus::ready);
    } catch (const std::bad_alloc&) { return reject(BackupStatus::capacity); }
    catch (const Json::exception&) { return reject(BackupStatus::invalid); }
    catch (const std::invalid_argument&) { return reject(BackupStatus::invalid); }
    catch (const std::exception&) { return reject(BackupStatus::unavailable); }
}

Submission ConfigBackupRestore::restore(const AuthContext& auth, const ConfigRestoreTicket& ticket, Clock::time_point deadline) const {
    if (auth.session != ticket.session_) { return {OwnerOutcome::denied, {}}; }
    if (ticket.deadline_ <= Clock::now()) { return {OwnerOutcome::cancelled, {}}; }
    if (owner_.diagnostics().instance != ticket.owner_instance_) { return {OwnerOutcome::conflict, {}}; }
    const auto inputs = inputs_for(ticket.documents_);
    OwnerRequest request;
    request.action = OwnerAction::save;
    request.auth = auth;
    request.operation_id = ticket.operation_;
    request.trace_id = ticket.trace_;
    request.deadline = std::min(ticket.deadline_, deadline);
    request.expected = &ticket.expected_;
    request.documents = std::span{inputs}.first(ticket.has_storage_ ? inputs.size() : inputs.size() - 1);
    request.restore_site_storage = true;
    return owner_.submit(request);
}

}  // namespace sbk::edge::manager
