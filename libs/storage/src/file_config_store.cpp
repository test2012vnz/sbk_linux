#include <sbk_edge/storage/file_config_store.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include <sbk_edge/storage/config_catalog.hpp>
#include <sbk_edge/storage/storage_inventory.hpp>
#include <sbk_edge/storage/config_branch.hpp>
#include "config_reset_codec.hpp"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace sbk::edge::storage {
namespace {
using Json = nlohmann::json;
using platform::FileError;
using platform::FileResult;
constexpr std::size_t max_entries = 256;
constexpr std::size_t max_bindings = 8;
constexpr auto catalog = file_config_document_names;
struct Fault { StoreOutcome outcome; FileError error{FileError::none}; };
[[noreturn]] void invalid(StoreOutcome outcome = StoreOutcome::invalid_input) { throw Fault{outcome}; }
void io_check(FileResult r) {
    if (!r.ok()) { throw Fault{r.error == FileError::no_space || r.error == FileError::limit ? StoreOutcome::capacity : StoreOutcome::io_failed, r.error}; }
}
bool hex(std::string_view s, std::size_t length) {
    return s.size() == length && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool id(std::string_view s) { return hex(s, 32) && s.find_first_not_of('0') != s.npos; }
bool binding_id(std::string_view s) {
    if (s.empty() || s.size() > 64 || !((s.front() >= 'a' && s.front() <= 'z') || (s.front() >= '0' && s.front() <= '9'))) { return false; }
    return std::all_of(s.begin(), s.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; });
}
bool schema_name(std::string_view s) {
    return !s.empty() && s.size() <= 128 && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    });
}
std::string digest(std::string_view bytes) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> out{};
    unsigned count = 0;
    if (::EVP_Digest(bytes.data(), bytes.size(), out.data(), &count, EVP_sha256(), nullptr) != 1 || count != 32) { throw Fault{StoreOutcome::io_failed}; }
    constexpr char alphabet[] = "0123456789abcdef";
    std::string result(64, '0');
    for (std::size_t i = 0; i < 32; ++i) { result[2 * i] = alphabet[out[i] >> 4]; result[2 * i + 1] = alphabet[out[i] & 15]; }
    return result;
}
class RandomIds final : public GenerationIdSource {
public:
    std::optional<std::string> next() override {
        std::array<unsigned char, 16> bytes{};
        if (::RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1) { return {}; }
        constexpr char alphabet[] = "0123456789abcdef";
        std::string result(32, '0');
        for (std::size_t i = 0; i < bytes.size(); ++i) { result[2 * i] = alphabet[bytes[i] >> 4]; result[2 * i + 1] = alphabet[bytes[i] & 15]; }
        if (!id(result)) { return {}; }
        return result;
    }
};
Json parse(std::string_view text) {
    if (text.find('\0') != text.npos) { invalid(); }
    std::size_t events = 0;
    std::vector<std::set<std::string>> keys;
    auto callback = [&](int depth, Json::parse_event_t event, Json& value) {
        if (depth > 32 || ++events > 131072) { invalid(); }
        if (value.is_string() && value.get_ref<const std::string&>().size() > 4096) { invalid(); }
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key && (keys.empty() || !keys.back().insert(value.get<std::string>()).second)) { invalid(); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    };
    try { return Json::parse(text.begin(), text.end(), callback); }
    catch (const Json::exception&) { invalid(); }
}
std::string dump(const Json& j) { return j.dump(2) + '\n'; }
void exact(const Json& j, std::initializer_list<std::string_view> names) {
    if (!j.is_object() || j.size() != names.size()) { invalid(); }
    for (auto name : names) { if (!j.contains(std::string(name))) { invalid(); } }
}
std::string str(const Json& j, const char* key) {
    if (!j.at(key).is_string()) { invalid(); }
    return j.at(key).get<std::string>();
}
std::uint64_t revision(const Json& value) {
    if (!value.is_string()) { invalid(); }
    const auto& text = value.get_ref<const std::string&>();
    if (text.empty() || text.size() > 20 || text.front() == '0') { invalid(); }
    std::uint64_t number{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error != std::errc{} || end != text.data() + text.size() || number == 0) { invalid(); }
    return number;
}
unsigned check_format(const Json& j, std::string_view name, unsigned maximum = 1) {
    if (str(j, "format") != name || !j.at("format_version").is_number_unsigned()) { invalid(); }
    if (j.at("format_version") < 1 || j.at("format_version") > maximum) { invalid(StoreOutcome::unsupported); }
    return j.at("format_version").get<unsigned>();
}
const char* source_name(ChangeSource source) {
    switch (source) {
    case ChangeSource::local_cli: return "local_cli";
    case ChangeSource::web: return "web";
    case ChangeSource::cloud: return "cloud";
    case ChangeSource::provisioner: return "provisioner";
    case ChangeSource::service: return "service";
    }
    invalid();
}
Json encode_context(const ChangeContext& c) {
    if (!valid_change_context(c)) { invalid(); }
    return {{"actor_id", c.actor_id}, {"source", source_name(c.source)}, {"trace_id", c.trace_id}};
}
ChangeContext context(const Json& j) {
    exact(j, {"actor_id", "source", "trace_id"});
    const auto source = str(j, "source");
    std::optional<ChangeSource> kind;
    for (auto s : {ChangeSource::local_cli, ChangeSource::web, ChangeSource::cloud, ChangeSource::provisioner, ChangeSource::service}) {
        if (source == source_name(s)) { kind = s; break; }
    }
    if (!kind) { invalid(); }
    ChangeContext c{str(j, "actor_id"), *kind, str(j, "trace_id")};
    if (!valid_change_context(c)) { invalid(); }
    return c;
}
bool cancelled(const FileOperation& op) {
    return op.stop.stop_requested() || std::chrono::steady_clock::now() >= op.deadline ||
           (op.admitted && !op.admitted(op.admission_context));
}
void check_admission(const FileOperation& op) {
    if (cancelled(op) || op.stop.stop_requested() || std::chrono::steady_clock::now() >= op.deadline) {
        throw Fault{StoreOutcome::cancelled};
    }
}
bool temp_name(std::string_view s, std::string_view prefix) {
    return s.size() == prefix.size() + 37 && s.starts_with(prefix) && s[prefix.size()] == '.' &&
           id(s.substr(prefix.size() + 1, 32)) && s.ends_with(".tmp");
}
struct Ref {
    std::uint64_t revision{};
    std::string generation;
    std::string manifest_digest;
    bool operator==(const Ref&) const = default;
};
Json encode(const Ref& r) { return {{"revision", std::to_string(r.revision)}, {"generation_id", r.generation}, {"manifest_sha256", r.manifest_digest}}; }
Ref ref(const Json& j) {
    exact(j, {"revision", "generation_id", "manifest_sha256"});
    Ref r{revision(j.at("revision")), str(j, "generation_id"), str(j, "manifest_sha256")};
    if (!id(r.generation) || !hex(r.manifest_digest, 64)) { invalid(); }
    return r;
}
struct Binding { std::string name; Ref active; std::optional<Ref> confirmed; std::vector<Ref> pins; };
template<class Visit> void visit_additional_refs(const Binding& b, Visit visit) {
    if (b.confirmed && *b.confirmed != b.active) { visit(*b.confirmed); }
    for (const auto& pin : b.pins) {
        if (pin != b.active && (!b.confirmed || pin != *b.confirmed)) { visit(pin); }
    }
}
struct Entry {
    std::string operation, request, binding;
    std::optional<Ref> old;
    Ref next;
    std::string phase;
    std::optional<ChangeContext> context{};
    bool operator==(const Entry&) const = default;
};
}

bool valid_change_context(const ChangeContext& c) noexcept {
    const bool known = c.source == ChangeSource::local_cli || c.source == ChangeSource::web || c.source == ChangeSource::cloud ||
                       c.source == ChangeSource::provisioner || c.source == ChangeSource::service;
    return known && id(c.actor_id) && id(c.trace_id);
}

struct FileConfigStore::Impl {
    std::unique_ptr<platform::DurableFiles> fs;
    StoreLimits limits;
    std::unique_ptr<GenerationIdSource> ids;
    StoreState state{StoreState::closed};
    std::shared_ptr<const FileConfigSnapshot> current;
    std::shared_ptr<const StoreRetentionView> retained;
    unsigned format{1};
    std::optional<ChangeContext> format_context;
    std::string last_reset_id;
    std::shared_ptr<const ConfigResetState> reset;
    bool reset_verified{};
    std::vector<std::string> reset_atomic_temps;
    std::string store_id;
    std::string epoch;
    std::string selected;
    Binding binding;
    std::vector<Entry> journal;

    StoreResult result(StoreOutcome outcome, FileError error = FileError::none, std::optional<ConfigVersion> version = {}) const {
        if (!version && current) { version = current->version; }
        return {outcome, error, std::move(version), current};
    }
    ConfigVersion version(const Ref& r, std::string_view name) const { return {store_id, std::string(name), epoch, r.revision, r.generation}; }
    Json control(unsigned f, const std::optional<ChangeContext>& c) const {
        Json j{{"format", "sbk.config.store"}, {"format_version", f}, {"store_id", store_id}, {"config_epoch", epoch}};
        if (f >= 2) { if (!c) { invalid(); } j["format_context"] = encode_context(*c); }
        if (f == 3) { if (!id(last_reset_id)) { invalid(); } j["reset_protocol"] = 1; j["last_reset_id"] = last_reset_id; }
        return j;
    }
    std::pair<unsigned, std::optional<ChangeContext>> control_format(const Json& j) const {
        const auto f = check_format(j, "sbk.config.store", 3);
        if (f == 1) { exact(j, {"format", "format_version", "store_id", "config_epoch"}); return {f, {}}; }
        if (f == 2) { exact(j, {"format", "format_version", "store_id", "config_epoch", "format_context"}); }
        else {
            exact(j, {"format", "format_version", "store_id", "config_epoch", "format_context", "reset_protocol", "last_reset_id"});
            if (!j.at("reset_protocol").is_number_unsigned() || j.at("reset_protocol") != 1 || !id(str(j, "last_reset_id"))) { invalid(); }
        }
        return {f, context(j.at("format_context"))};
    }
    std::shared_ptr<const StoreRetentionView> retention_view(const Binding& b, unsigned f,
                                                           const std::optional<ChangeContext>& c) const {
        StoreRetentionView view{f, c, version(b.active, b.name), {}, {}};
        if (b.confirmed) { view.confirmed = version(*b.confirmed, b.name); }
        for (const auto& p : b.pins) { view.pins.push_back(version(p, b.name)); }
        return std::make_shared<const StoreRetentionView>(std::move(view));
    }
    std::string next_id() {
        auto value = ids->next();
        if (!value || !id(*value)) { throw Fault{StoreOutcome::io_failed}; }
        return *value;
    }
    std::string read(std::string_view path, std::size_t limit) {
        auto r = fs->read(path, limit); io_check(r); return std::move(r.bytes);
    }
    Json read_json(std::string_view path, std::size_t limit) { return parse(read(path, limit)); }
    std::vector<platform::FileEntry> entries(std::string_view path) {
        auto r = fs->list(path, max_entries); io_check(r); return std::move(r.entries);
    }
    struct Atomic { FileError error{FileError::none}; bool attempted{}; };
    Atomic atomic_bytes(std::string_view path, std::string_view bytes, std::size_t cap, bool* attempted,
                        const FileOperation& op) {
        if (bytes.size() > cap) { return {FileError::limit, false}; }
        std::string temp;
        FileResult r{FileError::exists};
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            temp = std::string(path) + '.' + next_id() + ".tmp";
            r = fs->write_new(temp, bytes);
            if (r.error != FileError::exists) { break; }
        }
        if (!r.ok()) { return {r.error, false}; }
        if (cancelled(op)) {
            io_check(fs->remove_file(temp));
            throw Fault{StoreOutcome::cancelled};
        }
        if (attempted) { *attempted = true; }
        r = fs->replace_file(temp, path);
        if (!r.ok()) { return {r.error, true}; }
        const auto slash = path.rfind('/');
        r = fs->sync_directory(slash == path.npos ? std::string_view{} : path.substr(0, slash));
        return {r.error, true};
    }
    Atomic atomic(std::string_view path, const Json& value, std::size_t cap, bool* attempted = nullptr,
                  const FileOperation& op = {}) {
        return atomic_bytes(path, dump(value), cap, attempted, op);
    }
    Json encode_binding_at(const Binding& b, std::string_view binding_epoch) const {
        Json pins = Json::array(); for (const auto& p : b.pins) { pins.push_back(encode(p)); }
        return {{"format", "sbk.config.binding"}, {"format_version", 1}, {"store_id", store_id}, {"config_epoch", binding_epoch},
                {"binding_id", b.name}, {"active", encode(b.active)}, {"confirmed", b.confirmed ? encode(*b.confirmed) : Json(nullptr)}, {"pins", pins}};
    }
    Json encode_binding(const Binding& b) const { return encode_binding_at(b, epoch); }
    Binding decode_binding(const Json& j, std::string_view name) const {
        if (!binding_id(name)) { invalid(); }
        exact(j, {"format", "format_version", "store_id", "config_epoch", "binding_id", "active", "confirmed", "pins"});
        check_format(j, "sbk.config.binding");
        if (str(j, "store_id") != store_id || str(j, "config_epoch") != epoch || str(j, "binding_id") != name ||
            !j.at("pins").is_array() || j.at("pins").size() > limits.retained_generations) { invalid(); }
        Binding b{std::string(name), ref(j.at("active")), {}, {}};
        if (!j.at("confirmed").is_null()) { b.confirmed = ref(j.at("confirmed")); }
        std::set<std::string> seen;
        for (const auto& p : j.at("pins")) { auto r = ref(p); if (!seen.insert(r.generation).second) { invalid(); } b.pins.push_back(std::move(r)); }
        return b;
    }
    Binding load_binding(std::string_view name) {
        return decode_binding(read_json("bindings/" + std::string(name) + ".json", limits.record_bytes), name);
    }
    Json encode_journal() const {
        Json rows = Json::array();
        for (const auto& e : journal) {
            rows.push_back({{"operation_id", e.operation}, {"request_digest", e.request}, {"binding_id", e.binding},
                            {"old", e.old ? encode(*e.old) : Json(nullptr)}, {"next", encode(e.next)}, {"phase", e.phase}});
            if (format >= 2) { rows.back()["change_context"] = e.context ? encode_context(*e.context) : Json(nullptr); }
        }
        return {{"format", "sbk.config.operations"}, {"format_version", std::min(format, 2U)}, {"store_id", store_id}, {"config_epoch", epoch}, {"entries_sha256", digest(dump(rows))}, {"entries", rows}};
    }
    struct DecodedJournal { unsigned metadata_format; std::vector<Entry> entries; };
    DecodedJournal decode_journal(const Json& j) const {
        const auto journal_format = check_format(j, "sbk.config.operations", std::min(format, 2U));
        exact(j, {"format", "format_version", "store_id", "config_epoch", "entries_sha256", "entries"});
        if (str(j, "store_id") != store_id || str(j, "config_epoch") != epoch || !j.at("entries").is_array() ||
            j.at("entries").size() > limits.operation_records || str(j, "entries_sha256") != digest(dump(j.at("entries")))) { invalid(); }
        std::vector<Entry> loaded; std::set<std::string> seen; unsigned pending = 0;
        for (const auto& item : j.at("entries")) {
            if (journal_format == 1) { exact(item, {"operation_id", "request_digest", "binding_id", "old", "next", "phase"}); }
            else { exact(item, {"operation_id", "request_digest", "binding_id", "old", "next", "phase", "change_context"}); }
            Entry e{str(item, "operation_id"), str(item, "request_digest"), str(item, "binding_id"), {}, ref(item.at("next")), str(item, "phase")};
            if (journal_format == 2 && !item.at("change_context").is_null()) { e.context = context(item.at("change_context")); }
            if (format >= 2 && !e.context && e.phase == "intent") { invalid(); }
            if (!id(e.operation) || !hex(e.request, 64) || !binding_id(e.binding) || !seen.insert(e.operation).second ||
                (e.phase != "intent" && e.phase != "saved" && e.phase != "not_committed")) { invalid(); }
            if (!item.at("old").is_null()) { e.old = ref(item.at("old")); }
            if (e.old && (e.old->revision == UINT64_MAX || e.next.revision != e.old->revision + 1)) { invalid(); }
            if (!e.old && e.next.revision != 1) { invalid(); }
            if (e.phase == "intent" && ++pending > 1) { invalid(); }
            loaded.push_back(std::move(e));
        }
        if (pending && loaded.back().phase != "intent") { invalid(); }
        return {journal_format, std::move(loaded)};
    }
    void load_journal() {
        journal = decode_journal(read_json("operations.json", limits.journal_bytes)).entries;
    }
    void write_journal(const FileOperation& op = {}) {
        const auto r = atomic("operations.json", encode_journal(), limits.journal_bytes, nullptr, op);
        io_check({r.error});
    }
    using FileHashes = std::array<std::string, catalog.size()>;
    struct NormalizedCandidate { FileConfigCandidate candidate; std::string content_hash; FileHashes hashes; };
    NormalizedCandidate normalize(FileConfigCandidate c, std::optional<FileHashes> verified = {}) {
        if (!hex(c.hardware_profile_digest, 64) || c.files.empty() || c.files.size() > catalog.size()) { invalid(); }
        if (!verified) { std::sort(c.files.begin(), c.files.end(), [](const auto& a, const auto& b) { return a.name < b.name; }); }
        std::size_t bytes = 0; std::string previous;
        Json content{{"hardware_profile_digest", c.hardware_profile_digest}, {"files", Json::array()}};
        FileHashes hashes;
        for (std::size_t i = 0; i < c.files.size(); ++i) {
            auto& f = c.files[i];
            if (f.name <= previous || std::find(catalog.begin(), catalog.end(), f.name) == catalog.end() ||
                !schema_name(f.schema_id) || !schema_name(f.schema_version) || f.bytes.size() > limits.document_bytes) { invalid(); }
            previous = f.name;
            const auto j = parse(f.bytes);
            if (!j.is_object()) { invalid(); }
            auto canonical = dump(j);
            if (verified) { if (canonical != f.bytes) { invalid(); } }
            else { f.bytes = std::move(canonical); }
            if (f.bytes.size() > limits.document_bytes || f.bytes.size() > limits.generation_bytes - bytes) { invalid(); }
            bytes += f.bytes.size();
            hashes[i] = verified ? std::move((*verified)[i]) : digest(f.bytes);
            content["files"].push_back({{"name", f.name}, {"schema_id", f.schema_id}, {"schema_version", f.schema_version}, {"sha256", hashes[i]}});
        }
        return {std::move(c), digest(dump(content)), std::move(hashes)};
    }
    struct ManifestIdentity { std::string_view operation, request; };
    std::shared_ptr<const FileConfigSnapshot> load_snapshot(const Ref& r, std::string_view name,
        std::string_view snapshot_epoch = {}, unsigned snapshot_format = 0, bool check_journal = true,
        std::optional<ManifestIdentity> expected_identity = {}, const FileOperation& op = {},
        std::optional<std::string_view> supplied_manifest = {}) {
        check_admission(op);
        if (snapshot_epoch.empty()) { snapshot_epoch = epoch; }
        if (!snapshot_format) { snapshot_format = std::min(format, 2U); }
        const auto path = "generations/" + r.generation + '/';
        const auto loaded_bytes = supplied_manifest ? std::string{} : read(path + "manifest.json", limits.manifest_bytes);
        const auto bytes = supplied_manifest.value_or(loaded_bytes);
        if (digest(bytes) != r.manifest_digest) { invalid(); }
        const auto j = parse(bytes);
        const auto manifest_format = check_format(j, "sbk.config.generation", snapshot_format);
        std::optional<ChangeContext> change;
        if (manifest_format == 1) {
            exact(j, {"format", "format_version", "store_id", "config_epoch", "revision", "generation_id", "operation_id", "request_digest", "hardware_profile_digest", "content_digest", "files"});
        } else {
            exact(j, {"format", "format_version", "store_id", "config_epoch", "revision", "generation_id", "operation_id", "request_digest", "hardware_profile_digest", "content_digest", "files", "change_context"});
            change = context(j.at("change_context"));
        }
        const auto operation = str(j, "operation_id"), request = str(j, "request_digest");
        if (str(j, "store_id") != store_id || str(j, "config_epoch") != snapshot_epoch || revision(j.at("revision")) != r.revision ||
            str(j, "generation_id") != r.generation || !id(operation) || !hex(request, 64) ||
            !j.at("files").is_array() || j.at("files").empty() || j.at("files").size() > catalog.size()) { invalid(); }
        if (expected_identity && (expected_identity->operation != operation || expected_identity->request != request)) { invalid(); }
        for (const auto& e : journal) {
            if (check_journal && e.binding == name && e.next == r && (e.operation != operation || e.request != request || e.context != change)) { invalid(); }
        }
        FileConfigCandidate c{str(j, "hardware_profile_digest"), {}};
        FileHashes hashes;
        std::set<std::string> expected{"manifest.json"};
        for (const auto& item : j.at("files")) {
            check_admission(op);
            exact(item, {"name", "schema_id", "schema_version", "bytes", "sha256"});
            auto file = ConfigFile{str(item, "name"), str(item, "schema_id"), str(item, "schema_version"), {}};
            if (std::find(catalog.begin(), catalog.end(), file.name) == catalog.end() || !expected.insert(file.name).second ||
                !item.at("bytes").is_number_unsigned() || item.at("bytes").get<std::uint64_t>() > limits.document_bytes || !hex(str(item, "sha256"), 64)) { invalid(); }
            file.bytes = read(path + file.name, limits.document_bytes);
            if (file.bytes.size() != item.at("bytes").get<std::uint64_t>()) { invalid(); }
            auto& hash = hashes[c.files.size()];
            hash = digest(file.bytes);
            if (hash != str(item, "sha256")) { invalid(); }
            c.files.push_back(std::move(file));
        }
        for (const auto& e : entries(path.substr(0, path.size() - 1))) { if (e.directory || !expected.erase(e.name)) { invalid(); } }
        if (!expected.empty()) { invalid(); }
        // Require canonical bytes and order, not merely equivalent JSON.
        auto normalized = normalize(std::move(c), std::move(hashes));
        if (normalized.content_hash != str(j, "content_digest")) { invalid(); }
        check_admission(op);
        return std::make_shared<const FileConfigSnapshot>(FileConfigSnapshot{{store_id, std::string(name), std::string(snapshot_epoch), r.revision, r.generation}, std::move(normalized.candidate.hardware_profile_digest), std::move(normalized.content_hash), std::move(normalized.candidate.files), manifest_format, std::move(change)});
    }
    ConfigStorageInventory inspect_inventory(const FileOperation& op) {
        struct FileWitness { std::string path, sha256; std::size_t limit; };
        struct DirectoryWitness { std::string path; std::size_t limit; std::vector<platform::FileEntry> entries; };
        std::vector<FileWitness> observed_files;
        std::vector<DirectoryWitness> observed_directories;
        const auto read_observed = [&](std::string path, std::size_t limit) {
            check_admission(op);
            auto bytes = read(path, limit);
            observed_files.push_back({std::move(path), digest(bytes), limit});
            check_admission(op);
            return bytes;
        };
        const auto listing = [&](std::string_view path, std::size_t limit) {
            check_admission(op);
            auto listed = fs->list(path, limit); io_check(listed);
            std::sort(listed.entries.begin(), listed.entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
            for (std::size_t i = 1; i < listed.entries.size(); ++i) {
                if (listed.entries[i-1].name == listed.entries[i].name) { invalid(StoreOutcome::recovery_required); }
            }
            check_admission(op);
            return std::move(listed.entries);
        };
        const auto list_observed = [&](std::string path, std::size_t limit) {
            auto listed = listing(path, limit);
            observed_directories.push_back({std::move(path), limit, listed});
            return listed;
        };
        check_admission(op); io_check(fs->check_root());
        const auto root = list_observed({}, 8);
        std::set<std::string> required{"owner.lock", "store.json", "operations.json", "bindings", "generations", "staging"};
        bool has_reset = false;
        for (const auto& entry : root) {
            const bool directory = entry.name == "bindings" || entry.name == "generations" || entry.name == "staging";
            if (entry.name == "reset-state.json") {
                if (entry.directory) { invalid(StoreOutcome::recovery_required); }
                has_reset = true; continue;
            }
            if (temp_name(entry.name, "store.json") || temp_name(entry.name, "operations.json") || temp_name(entry.name, "reset-state.json")) {
                if (entry.directory) { invalid(StoreOutcome::recovery_required); }
                throw Fault{StoreOutcome::maintenance};
            }
            if (!required.erase(entry.name) || entry.directory != directory) { invalid(StoreOutcome::recovery_required); }
            if (entry.name == "owner.lock" && entry.bytes != 0) { invalid(StoreOutcome::recovery_required); }
        }
        if (!required.empty()) { invalid(StoreOutcome::recovery_required); }
        // Reserved lock paths are deliberately unreadable through DurableFiles.
        // check_root pins its identity; the before/after listings require size0.
        if (!list_observed("staging", 1).empty()) { throw Fault{StoreOutcome::maintenance}; }

        ConfigStorageInventory inventory;
        inventory.active = current->version;
        const auto control_bytes = read_observed("store.json", limits.record_bytes);
        const auto control_record = parse(control_bytes);
        const auto [disk_format, disk_context] = control_format(control_record);
        if (disk_format != format || disk_context != format_context || control_record != control(format, format_context)) {
            invalid(StoreOutcome::recovery_required);
        }
        inventory.control = {"sbk.config.store", disk_format, digest(control_bytes)};
        if (has_reset) {
            const auto reset_bytes = read_observed("reset-state.json", std::min(limits.record_bytes, reset_record_bytes));
            const auto loaded = reset_detail::decode(reset_bytes);
            if (loaded.pending) { throw Fault{StoreOutcome::maintenance}; }
            if (!reset || loaded != *reset) { invalid(StoreOutcome::recovery_required); }
            inventory.reset = ConfigControlMetadata{"sbk.config.reset", 1, digest(reset_bytes)};
        } else if (reset) { invalid(StoreOutcome::recovery_required); }
        reset_linkage(control_record);
        if (disk_format == 3) { inventory.reset_protocol = 1; }

        const auto journal_bytes = read_observed("operations.json", limits.journal_bytes);
        const auto decoded = decode_journal(parse(journal_bytes));
        if (decoded.entries != journal) { invalid(StoreOutcome::recovery_required); }
        if (!decoded.entries.empty() && decoded.entries.back().phase == "intent") { throw Fault{StoreOutcome::maintenance}; }
        inventory.operations = {"sbk.config.operations", decoded.metadata_format, digest(journal_bytes)};

        std::map<std::string, Ref> referenced;
        std::set<std::string> binding_names;
        Json binding_facts = Json::array();
        const auto bindings = list_observed("bindings", max_bindings);
        if (bindings.empty()) { invalid(StoreOutcome::recovery_required); }
        for (const auto& entry : bindings) {
            if (entry.directory || !entry.name.ends_with(".json")) {
                const auto marker = entry.name.find(".json.");
                if (!entry.directory && marker != entry.name.npos && binding_id(entry.name.substr(0, marker)) &&
                    temp_name(entry.name, entry.name.substr(0, marker + 5))) { throw Fault{StoreOutcome::maintenance}; }
                invalid(StoreOutcome::recovery_required);
            }
            const auto name = entry.name.substr(0, entry.name.size() - 5);
            const auto bytes = read_observed("bindings/" + entry.name, limits.record_bytes);
            const auto loaded = decode_binding(parse(bytes), name);
            if (name == selected && encode_binding(loaded) != encode_binding(binding)) { invalid(StoreOutcome::recovery_required); }
            binding_names.insert(name);
            const auto retain = [&](const Ref& r) {
                const auto [position, inserted] = referenced.emplace(r.generation, r);
                if (!inserted && position->second != r) { invalid(StoreOutcome::recovery_required); }
            };
            retain(loaded.active); visit_additional_refs(loaded, retain);
            ConfigBindingMetadata metadata{name, digest(bytes), 1, version(loaded.active, name), {}, {}};
            if (loaded.confirmed) { metadata.confirmed = version(*loaded.confirmed, name); }
            for (const auto& pin : loaded.pins) { metadata.pins.push_back(version(pin, name)); }
            binding_facts.push_back({{"binding_id", name}, {"raw_sha256", metadata.raw_sha256}});
            inventory.bindings.push_back(std::move(metadata));
        }
        if (!binding_names.contains(selected)) { invalid(StoreOutcome::recovery_required); }
        for (const auto& entry : decoded.entries) {
            if (!binding_names.contains(entry.binding)) { invalid(StoreOutcome::recovery_required); }
        }

        const auto generations = list_observed("generations", limits.retained_generations);
        if (generations.empty()) { invalid(StoreOutcome::recovery_required); }
        Json generation_facts = Json::array();
        for (const auto& entry : generations) {
            if (!entry.directory || !id(entry.name)) { invalid(StoreOutcome::recovery_required); }
            const auto path = "generations/" + entry.name;
            (void)list_observed(path, catalog.size() + 1);
            const auto manifest_bytes = read_observed(path + "/manifest.json", limits.manifest_bytes);
            const auto manifest = parse(manifest_bytes);
            const Ref observed{revision(manifest.at("revision")), entry.name, digest(manifest_bytes)};
            const auto reference = referenced.find(entry.name);
            if (reference != referenced.end()) {
                if (reference->second != observed) { invalid(StoreOutcome::recovery_required); }
                referenced.erase(reference);
            }
            // One generation's payload is checked and released at a time. The
            // supplied manifest is the exact raw object already hashed above.
            const auto snapshot = load_snapshot(observed, selected, {}, 0, false, {}, op, manifest_bytes);
            for (const auto& record : decoded.entries) {
                if (record.next.generation == entry.name && (record.next != observed || record.operation != str(manifest, "operation_id") ||
                    record.request != str(manifest, "request_digest") || record.context != snapshot->change_context)) { invalid(StoreOutcome::recovery_required); }
                if (record.old && record.old->generation == entry.name && *record.old != observed) { invalid(StoreOutcome::recovery_required); }
            }
            if (entry.name == current->version.generation_id && (snapshot->version != current->version ||
                snapshot->hardware_profile_digest != current->hardware_profile_digest || snapshot->content_digest != current->content_digest ||
                snapshot->metadata_format != current->metadata_format || snapshot->change_context != current->change_context || snapshot->files != current->files)) {
                invalid(StoreOutcome::recovery_required);
            }
            ConfigGenerationMetadata metadata{entry.name, observed.revision, snapshot->metadata_format,
                observed.manifest_digest, snapshot->hardware_profile_digest, snapshot->content_digest, {}};
            for (const auto& file : snapshot->files) { metadata.documents.push_back({file.name, file.schema_id, file.schema_version}); }
            // load_snapshot verified these exact document hashes and canonical
            // bytes. Recheck them before accepting the completed observation.
            for (const auto& file : manifest.at("files")) {
                observed_files.push_back({path + '/' + str(file, "name"), str(file, "sha256"), limits.document_bytes});
            }
            generation_facts.push_back({{"generation_id", entry.name}, {"manifest_sha256", observed.manifest_digest}});
            inventory.generations.push_back(std::move(metadata));
        }
        if (!referenced.empty()) { invalid(StoreOutcome::recovery_required); }

        const Json identity{{"version", 1}, {"store_id", store_id}, {"config_epoch", epoch}, {"selected_binding", selected},
            {"store_sha256", inventory.control.raw_sha256}, {"operations_sha256", inventory.operations.raw_sha256},
            {"reset_sha256", inventory.reset ? Json(inventory.reset->raw_sha256) : Json(nullptr)},
            {"bindings", std::move(binding_facts)}, {"generations", std::move(generation_facts)}};
        inventory.inventory_sha256 = digest(dump(identity));
        for (const auto& observed : observed_files) {
            check_admission(op);
            if (digest(read(observed.path, observed.limit)) != observed.sha256) { invalid(StoreOutcome::recovery_required); }
        }
        for (const auto& observed : observed_directories) {
            const auto actual = listing(observed.path, observed.limit);
            if (actual.size() != observed.entries.size() || !std::equal(actual.begin(), actual.end(), observed.entries.begin(), [](const auto& a, const auto& b) {
                return a.name == b.name && a.directory == b.directory && a.bytes == b.bytes;
            })) { invalid(StoreOutcome::recovery_required); }
        }
        io_check(fs->check_root()); check_admission(op);
        return inventory;
    }
    std::uint64_t usage(std::string_view path = {}, unsigned depth = 0) {
        if (depth > 2) { invalid(StoreOutcome::recovery_required); }
        std::uint64_t total = 0;
        auto listed = fs->list(path, depth == 2 ? catalog.size() + 1 : max_entries); io_check(listed);
        for (const auto& e : listed.entries) {
            if (depth == 1) {
                if (path == "bindings") { if (e.directory) { invalid(StoreOutcome::recovery_required); } }
                else if (!e.directory || !id(e.name)) { invalid(StoreOutcome::recovery_required); }
            }
            if (depth == 2 && (e.directory || (e.name != "manifest.json" && std::find(catalog.begin(), catalog.end(), e.name) == catalog.end()))) {
                invalid(StoreOutcome::recovery_required);
            }
            const auto child = path.empty() ? e.name : std::string(path) + '/' + e.name;
            const auto size = e.directory ? usage(child, depth + 1) : e.bytes;
            if (size > limits.quota_bytes || total > limits.quota_bytes - size) { throw Fault{StoreOutcome::capacity}; }
            total += size;
        }
        return total;
    }
    void require_space(std::size_t candidate_bytes, std::uint64_t used) {
        const auto estimate = static_cast<std::uint64_t>(candidate_bytes) + limits.manifest_bytes + 4 * limits.journal_bytes;
        if (estimate > limits.quota_bytes || used > limits.quota_bytes - estimate) { throw Fault{StoreOutcome::capacity}; }
        const auto space = fs->space(); io_check(space);
        if (space.available_bytes < limits.free_space_floor_bytes || space.available_bytes - limits.free_space_floor_bytes < estimate) { throw Fault{StoreOutcome::capacity}; }
    }
    void remove_generation(const std::string& parent, std::string_view generation, const FileOperation& op = {}) {
        const auto path = parent + '/' + std::string(generation);
        const auto files = entries(path);
        for (const auto& file : files) {
            if (file.directory || (file.name != "manifest.json" && std::find(catalog.begin(), catalog.end(), file.name) == catalog.end())) {
                invalid(StoreOutcome::recovery_required);
            }
        }
        for (const auto& file : files) { check_admission(op); io_check(fs->remove_file(path + '/' + file.name)); }
        io_check(fs->sync_directory(path));
        check_admission(op);
        io_check(fs->remove_directory(path)); io_check(fs->sync_directory(parent));
    }
    void capacity(std::size_t candidate_bytes, std::string_view retry_operation) {
        auto staging = entries("staging");
        // The caller has already ruled out a live intent or an operation replay.
        const auto orphan = std::find_if(staging.begin(), staging.end(), [&](const auto& e) { return e.name == retry_operation; });
        if (orphan != staging.end()) {
            if (!orphan->directory) { invalid(StoreOutcome::recovery_required); }
            remove_generation("staging", orphan->name);
            staging.erase(orphan);
        }
        const auto generation_count = entries("generations").size() + staging.size();
        if (generation_count >= limits.retained_generations) { throw Fault{StoreOutcome::capacity}; }
        require_space(candidate_bytes, usage());
    }
    void root_layout(bool pending_allowed = false) {
        reset_verified = false;
        bool has_reset = false;
        std::vector<std::string> reset_temps;
        for (const auto& e : entries({})) {
            if (e.name == "reset-state.json") { if (e.directory) { invalid(); } has_reset = true; continue; }
            if (temp_name(e.name, "reset-state.json")) { if (e.directory) { invalid(); } reset_temps.push_back(e.name); continue; }
            const bool dir = e.name == "bindings" || e.name == "generations" || e.name == "staging";
            const bool file = e.name == "owner.lock" || e.name == "store.json" || e.name == "operations.json" ||
                              temp_name(e.name, "store.json") || temp_name(e.name, "operations.json");
            if ((dir && !e.directory) || (file && e.directory) || (!dir && !file)) { invalid(); }
        }
        std::shared_ptr<const ConfigResetState> loaded;
        if (has_reset) {
            try { loaded = std::make_shared<const ConfigResetState>(reset_detail::decode(read("reset-state.json", std::min(limits.record_bytes, reset_record_bytes)))); }
            catch (const reset_detail::CodecError& e) { invalid(e.unsupported ? StoreOutcome::unsupported : StoreOutcome::recovery_required); }
        }
        reset = std::move(loaded); reset_atomic_temps = std::move(reset_temps);
        if (reset && reset->pending && !pending_allowed) { throw Fault{StoreOutcome::maintenance}; }
    }
    void reconcile_reset_temps() {
        // Called only after validating the target and control linkage. Never promote a temp.
        if (!reset_atomic_temps.empty()) {
            io_check(fs->sync_directory({}));
            for (const auto& name : reset_atomic_temps) { io_check(fs->remove_file(name)); }
            io_check(fs->sync_directory({}));
        }
        reset_atomic_temps.clear();
    }
    void reset_linkage(const Json& control_record) const {
        const auto f = control_record.at("format_version").get<unsigned>();
        const auto disk_epoch = str(control_record, "config_epoch");
        const auto disk_store = str(control_record, "store_id");
        const auto last = f == 3 ? str(control_record, "last_reset_id") : std::string{};
        if (!reset) { if (f == 3) { invalid(StoreOutcome::recovery_required); } return; }
        const auto matches = [&](const ConfigResetRecord& r) { return r.target.store_id == disk_store && r.target.config_epoch == disk_epoch && last == r.operation_id && f == 3; };
        if (reset->pending) {
            const auto& r = *reset->pending;
            if (matches(r)) { return; }
            const bool old_control = r.phase == ResetPhase::prepared && disk_store == r.expected.store_id && disk_epoch == r.expected.config_epoch;
            if (!old_control || (f != 2 && f != 3) || (f == 2 && reset->completed) ||
                (f == 3 && (!reset->completed || !matches(*reset->completed)))) { invalid(StoreOutcome::recovery_required); }
        } else if (!reset->completed || !matches(*reset->completed)) { invalid(StoreOutcome::recovery_required); }
    }
    void verify_current(bool repair_reset_temps = true) {
        try {
            root_layout();
            const auto control = read_json("store.json", limits.record_bytes);
            const auto [disk_format, disk_context] = control_format(control);
            reset_linkage(control);
            if (repair_reset_temps) { reconcile_reset_temps(); }
            else if (!reset_atomic_temps.empty()) { throw Fault{StoreOutcome::maintenance}; }
            if (disk_format != format || disk_context != format_context || str(control, "store_id") != store_id || str(control, "config_epoch") != epoch ||
                (disk_format == 3 && str(control, "last_reset_id") != last_reset_id) ||
                encode_binding(load_binding(selected)) != encode_binding(binding)) { invalid(StoreOutcome::recovery_required); }
            reset_verified = true;
        } catch (const Fault& f) {
            state = StoreState::recovery_required;
            throw Fault{f.outcome == StoreOutcome::maintenance || f.outcome == StoreOutcome::unsupported ? f.outcome : StoreOutcome::recovery_required, f.error};
        } catch (...) { state = StoreState::recovery_required; throw Fault{StoreOutcome::recovery_required, FileError::io}; }
    }
    struct RecoveredSnapshot {
        Ref active;
        std::shared_ptr<const FileConfigSnapshot> snapshot;
    };
    std::optional<RecoveredSnapshot> recover_journal() {
        // load_journal accepts at most one intent, at the end of the journal.
        if (journal.empty() || journal.back().phase != "intent") { return {}; }
        auto& e = journal.back();
        auto b = load_binding(e.binding);
        std::shared_ptr<const FileConfigSnapshot> snapshot;
        if (b.active == e.next) {
            snapshot = load_snapshot(e.next, e.binding, {}, 0, true, ManifestIdentity{e.operation, e.request});
            io_check(fs->sync_directory("bindings"));
            e.phase = "saved";
        } else if (e.old && b.active == *e.old) {
            snapshot = load_snapshot(*e.old, e.binding);
            e.phase = "not_committed";
        } else { invalid(); }
        write_journal();
        return RecoveredSnapshot{std::move(b.active), std::move(snapshot)};
    }
    StoreResult open(std::string name) {
        if (!binding_id(name)) { return result(StoreOutcome::invalid_input); }
        reset_verified = false;
        selected = std::move(name); current.reset(); retained.reset(); journal.clear(); binding = {}; store_id.clear(); epoch.clear(); format = 1; format_context.reset(); last_reset_id.clear(); reset.reset(); state = StoreState::recovery_required;
        try {
            io_check(fs->check_root());
            const auto root = entries({});
            if (root.size() == 1 && root.front().name == "owner.lock") { state = StoreState::closed; return result(StoreOutcome::not_initialized); }
            root_layout(true);
            const auto control = read_json("store.json", limits.record_bytes);
            auto [loaded_format, loaded_context] = control_format(control);
            format = loaded_format; format_context = std::move(loaded_context);
            store_id = str(control, "store_id"); epoch = str(control, "config_epoch");
            last_reset_id = format == 3 ? str(control, "last_reset_id") : std::string{};
            if (!id(store_id) || !id(epoch)) { invalid(); }
            reset_linkage(control);
            reconcile_reset_temps();
            if (reset && reset->pending) {
                io_check(fs->sync_directory({}));
                reset_verified = true;
                return result(StoreOutcome::maintenance);
            }
            load_journal();
            auto recovered = recover_journal();
            binding = load_binding(selected);
            std::shared_ptr<const FileConfigSnapshot> loaded;
            if (recovered && recovered->snapshot->version.binding_id == selected) {
                const auto& verified = recovered->snapshot->version;
                if (verified.store_id != store_id || verified.config_epoch != epoch || recovered->active != binding.active) {
                    invalid(StoreOutcome::recovery_required);
                }
                loaded = std::move(recovered->snapshot);
            } else { loaded = load_snapshot(binding.active, selected); }
            visit_additional_refs(binding, [&](const Ref& ref) { (void)load_snapshot(ref, selected); });
            auto prepared_retention = retention_view(binding, format, format_context);
            StoreResult loaded_result{StoreOutcome::loaded, FileError::none, loaded->version, loaded};
            io_check(fs->sync_directory("bindings"));
            io_check(fs->sync_directory({}));
            current = std::move(loaded);
            retained = std::move(prepared_retention);
            state = StoreState::ready;
            reset_verified = true;
            return loaded_result;
        } catch (const Fault& f) { return result(f.outcome == StoreOutcome::unsupported || f.outcome == StoreOutcome::maintenance ? f.outcome : StoreOutcome::recovery_required, f.error); }
          catch (...) { return result(StoreOutcome::recovery_required); }
    }
    StoreResult write(FileConfigCandidate candidate, const std::optional<ConfigVersion>& expected, std::string operation_id, FileOperation op, bool initial,
                      std::optional<ChangeContext> change = {}) {
        bool binding_attempted = false;
        bool durable = false;
        bool intent_attempted = false;
        std::shared_ptr<const FileConfigSnapshot> prepared;
        std::optional<ConfigVersion> target;
        StoreResult committed_result;
        StoreResult uncertain_result;
        try {
            if (!id(operation_id)) { invalid(); }
            if (change && !valid_change_context(*change)) { invalid(); }
            if ((format >= 2) != change.has_value()) { return result(StoreOutcome::unsupported); }
            if (cancelled(op)) { return result(StoreOutcome::cancelled); }
            io_check(fs->check_root());
            auto [c, content_hash, hashes] = normalize(std::move(candidate));
            if (!initial || current) { verify_current(); }
            Json request{{"content_digest", content_hash}, {"binding_id", selected}, {"initial", initial}};
            if (expected) { request["expected"] = {{"store_id", expected->store_id}, {"config_epoch", expected->config_epoch}, {"revision", std::to_string(expected->revision)}, {"generation_id", expected->generation_id}, {"binding_id", expected->binding_id}}; }
            if (change) {
                request["request_format"] = 2; request["operation_id"] = operation_id;
                request["change_context"] = encode_context(*change);
                if (!expected) { request["expected"] = nullptr; }
            }
            const auto request_hash = digest(dump(request));
            for (const auto& e : journal) {
                if (e.operation != operation_id) { continue; }
                if (e.request != request_hash) { return result(StoreOutcome::conflict); }
                if (e.phase == "saved") { return result(StoreOutcome::saved, FileError::none, version(e.next, e.binding)); }
                if (e.phase == "not_committed") { return result(StoreOutcome::not_committed); }
                return result(StoreOutcome::commit_indeterminate);
            }
            if (!initial) {
                if (state != StoreState::ready) { return result(StoreOutcome::recovery_required); }
                if (!expected || *expected != current->version) { return result(StoreOutcome::conflict); }
                if (current->content_digest == content_hash) { return result(StoreOutcome::no_change); }
                if (current->version.revision == UINT64_MAX) { return result(StoreOutcome::revision_exhausted); }
            }
            std::size_t size = 0; for (const auto& f : c.files) { size += f.bytes.size(); }
            capacity(size, operation_id);
            if (cancelled(op)) { return result(StoreOutcome::cancelled); }
            const auto stage = "staging/" + operation_id;
            io_check(fs->create_directory(stage));
            std::string gen;
            const auto existing = entries("generations");
            for (unsigned attempt = 0; attempt < 8; ++attempt) {
                gen = next_id();
                if (std::none_of(existing.begin(), existing.end(), [&](const auto& e) { return e.name == gen; })) { break; }
                gen.clear();
            }
            if (gen.empty()) { throw Fault{StoreOutcome::capacity}; }
            Ref next{initial ? 1 : current->version.revision + 1, gen, {}};
            Json manifest{{"format", "sbk.config.generation"}, {"format_version", std::min(format, 2U)}, {"store_id", store_id}, {"config_epoch", epoch},
                          {"revision", std::to_string(next.revision)}, {"generation_id", gen}, {"operation_id", operation_id}, {"request_digest", request_hash},
                          {"hardware_profile_digest", c.hardware_profile_digest}, {"content_digest", content_hash}, {"files", Json::array()}};
            if (change) { manifest["change_context"] = encode_context(*change); }
            for (std::size_t i = 0; i < c.files.size(); ++i) {
                const auto& f = c.files[i];
                io_check(fs->write_new(stage + '/' + f.name, f.bytes));
                manifest["files"].push_back({{"name", f.name}, {"schema_id", f.schema_id}, {"schema_version", f.schema_version}, {"bytes", f.bytes.size()}, {"sha256", hashes[i]}});
            }
            const auto manifest_bytes = dump(manifest);
            if (manifest_bytes.size() > limits.manifest_bytes) { throw Fault{StoreOutcome::capacity}; }
            next.manifest_digest = digest(manifest_bytes);
            io_check(fs->write_new(stage + "/manifest.json", manifest_bytes));
            io_check(fs->sync_directory(stage));
            io_check(fs->publish_directory(stage, "generations/" + gen));
            io_check(fs->sync_directory("staging")); io_check(fs->sync_directory("generations"));
            target = version(next, selected);
            prepared = std::make_shared<const FileConfigSnapshot>(FileConfigSnapshot{*target, std::move(c.hardware_profile_digest), std::move(content_hash), std::move(c.files), std::min(format, 2U), change});
            committed_result = {StoreOutcome::saved, FileError::none, target, prepared};
            uncertain_result = {StoreOutcome::commit_indeterminate, FileError::none, target, current};
            auto updated = binding;
            updated.name = selected; updated.active = next;
            auto prepared_retention = retention_view(updated, format, format_context);
            const auto binding_json = encode_binding(updated);
            // Allocate and validate journal/binding bytes before the commit point.
            if (dump(binding_json).size() > limits.record_bytes) { throw Fault{StoreOutcome::capacity}; }
            if (cancelled(op)) { return result(StoreOutcome::cancelled); }
            if (!initial) { verify_current(); }
            if (journal.size() == limits.operation_records) { journal.erase(journal.begin()); }
            journal.push_back({operation_id, request_hash, selected, initial ? std::optional<Ref>{} : std::optional<Ref>{binding.active}, next, "intent", change});
            intent_attempted = true; write_journal();
            Atomic publish;
            try {
                if (cancelled(op)) { throw Fault{StoreOutcome::cancelled}; }
                publish = atomic("bindings/" + selected + ".json", binding_json, limits.record_bytes,
                    &binding_attempted, op.admitted ? op : FileOperation{});
            } catch (const Fault& fault) {
                if (fault.outcome != StoreOutcome::cancelled || binding_attempted) { throw; }
                journal.back().phase = "not_committed"; write_journal();
                return result(StoreOutcome::cancelled);
            }
            io_check({publish.error});
            durable = true;
            current = std::move(prepared); retained = std::move(prepared_retention); binding = std::move(updated); state = StoreState::ready;
            journal.back().phase = "saved";
            write_journal();
            return committed_result;
        } catch (const Fault& f) {
            if (durable) { state = StoreState::reconcile_required; committed_result.file_error = f.error; return committed_result; }
            if (binding_attempted) { state = StoreState::reconcile_required; uncertain_result.file_error = f.error; return uncertain_result; }
            if (intent_attempted) { state = StoreState::reconcile_required; journal.back().phase = "not_committed"; }
            if (f.outcome == StoreOutcome::recovery_required || f.outcome == StoreOutcome::maintenance || f.error == FileError::unsafe) {
                state = StoreState::recovery_required; return result(f.outcome == StoreOutcome::maintenance ? f.outcome : StoreOutcome::recovery_required, f.error);
            }
            return result(f.outcome == StoreOutcome::invalid_input || f.outcome == StoreOutcome::unsupported || f.outcome == StoreOutcome::capacity ? f.outcome : StoreOutcome::not_committed, f.error);
        } catch (...) {
            state = (binding_attempted || intent_attempted || durable) ? StoreState::reconcile_required : state;
            if (durable) { committed_result.file_error = FileError::io; return committed_result; }
            if (binding_attempted) { uncertain_result.file_error = FileError::io; return uncertain_result; }
            return result(StoreOutcome::not_committed, FileError::io);
        }
    }
    StoreResult retention(const ConfigVersion& v, int action, const FileOperation& op = {}) {
        if (state != StoreState::ready || !current) { return result(StoreOutcome::recovery_required); }
        if (v.store_id != store_id || v.binding_id != selected || v.config_epoch != epoch || !id(v.generation_id)) { return result(StoreOutcome::conflict); }
        bool attempted = false;
        try {
            io_check(fs->check_root());
            verify_current();
            check_admission(op);
            auto updated = binding;
            if (action == 0) {
                if (v != current->version) { return result(StoreOutcome::conflict); }
                if (updated.confirmed && *updated.confirmed == binding.active) { return result(StoreOutcome::no_change); }
                updated.confirmed = binding.active;
            } else {
                auto found = std::find_if(updated.pins.begin(), updated.pins.end(), [&](const auto& p) { return p.generation == v.generation_id; });
                if (action < 0) {
                    if (found == updated.pins.end()) { return result(StoreOutcome::no_change); }
                    if (found->revision != v.revision) { return result(StoreOutcome::conflict); }
                    updated.pins.erase(found);
                } else {
                    if (found != updated.pins.end()) { return result(found->revision == v.revision ? StoreOutcome::no_change : StoreOutcome::conflict); }
                    if (updated.pins.size() >= limits.retained_generations) { return result(StoreOutcome::capacity); }
                    const auto bytes = read("generations/" + v.generation_id + "/manifest.json", limits.manifest_bytes);
                    Ref r{v.revision, v.generation_id, digest(bytes)};
                    (void)load_snapshot(r, selected); updated.pins.push_back(std::move(r));
                }
            }
            auto prepared_retention = retention_view(updated, format, format_context);
            auto committed = result(StoreOutcome::saved);
            const auto r = atomic("bindings/" + selected + ".json", encode_binding(updated), limits.record_bytes, &attempted, op);
            io_check({r.error}); binding = std::move(updated); retained = std::move(prepared_retention);
            return committed;
        } catch (const Fault& f) {
            if (attempted) { state = StoreState::reconcile_required; return result(StoreOutcome::commit_indeterminate, f.error); }
            if (f.error == FileError::unsafe) { state = StoreState::recovery_required; return result(StoreOutcome::recovery_required, f.error); }
            return result(f.outcome, f.error);
        }
          catch (...) { state = attempted ? StoreState::reconcile_required : StoreState::recovery_required; return result(attempted ? StoreOutcome::commit_indeterminate : StoreOutcome::io_failed, FileError::io); }
    }
    ConfigResetResult reset_result(ResetOutcome outcome, FileError error = FileError::none) const {
        return {outcome, error, reset, state == StoreState::ready ? current : nullptr};
    }
    ConfigResetResult reset_fault(const Fault& f, bool irreversible) {
        if (f.outcome == StoreOutcome::cancelled) { return reset_result(ResetOutcome::cancelled); }
        if (irreversible) {
            state = StoreState::reconcile_required; current.reset(); retained.reset();
            const auto outcome = f.outcome == StoreOutcome::unsupported ? ResetOutcome::unsupported :
                f.outcome == StoreOutcome::invalid_input || f.outcome == StoreOutcome::recovery_required || f.error == FileError::unsafe ?
                ResetOutcome::recovery_required : ResetOutcome::indeterminate;
            return reset_result(outcome, f.error);
        }
        if (f.outcome == StoreOutcome::invalid_input) { return reset_result(ResetOutcome::invalid, f.error); }
        if (f.outcome == StoreOutcome::unsupported) { return reset_result(ResetOutcome::unsupported, f.error); }
        if (f.outcome == StoreOutcome::capacity) { return reset_result(ResetOutcome::capacity, f.error); }
        if (f.outcome == StoreOutcome::recovery_required || f.error == FileError::unsafe) {
            state = StoreState::recovery_required; return reset_result(ResetOutcome::recovery_required, f.error);
        }
        return reset_result(ResetOutcome::not_started, f.error);
    }
    void persist_reset(ConfigResetState next, bool& attempted, const FileOperation& op) {
        const auto bytes = reset_detail::encode(next);
        if (bytes.size() > limits.record_bytes) { throw Fault{StoreOutcome::capacity}; }
        auto prepared = std::make_shared<const ConfigResetState>(std::move(next));
        bool tried = false;
        const auto fence = [&](bool committed) {
            attempted = true;
            // On an uncertain terminal marker retain pending until a disk reconcile.
            // A first/next intent still needs an in-memory gate even if rename failed.
            if (committed || (prepared->pending && (!reset || !reset->pending))) { reset = std::move(prepared); }
            reset_verified = committed;
            current.reset(); retained.reset(); state = StoreState::reconcile_required;
        };
        Atomic r;
        try { r = atomic_bytes("reset-state.json", bytes, limits.record_bytes, &tried, op); }
        catch (...) { if (tried) { fence(false); } throw; }
        if (tried) { fence(r.error == FileError::none); }
        io_check({r.error});
    }
    Ref factory_ref(const ConfigResetRecord& r) const { return {1, r.target.generation_id, r.manifest_digest}; }
    std::shared_ptr<const FileConfigSnapshot> factory_snapshot(const ConfigResetRecord& r) {
        auto snapshot = load_snapshot(factory_ref(r), r.target.binding_id, r.target.config_epoch, 2, false,
            ManifestIdentity{r.operation_id, r.request_digest});
        if (snapshot->hardware_profile_digest != r.hardware_digest || snapshot->content_digest != r.defaults_digest ||
            snapshot->change_context != r.context || snapshot->metadata_format != 2) { invalid(); }
        return snapshot;
    }
    ConfigResetResult prepare(ConfigResetPlan plan, FileOperation op) {
        bool attempted = false;
        try {
            const auto request = reset_detail::fingerprint(plan.operation_id, plan.context, plan.expected);
            if (reset) {
                const auto* known = reset->pending && reset->pending->operation_id == plan.operation_id ? &*reset->pending :
                    reset->completed && reset->completed->operation_id == plan.operation_id ? &*reset->completed : nullptr;
                if (known) {
                    if (known->request_digest != request) { return reset_result(ResetOutcome::conflict); }
                    if (!reset_verified) { return reset_result(ResetOutcome::recovery_required); }
                    if (known->phase != ResetPhase::completed) { return reset_result(ResetOutcome::pending); }
                    if (state != StoreState::ready) { return reset_result(ResetOutcome::recovery_required); }
                    verify_current(); return reset_result(ResetOutcome::completed);
                }
                if (reset->pending) { return reset_result(ResetOutcome::conflict); }
            }
            if (state != StoreState::ready || !current) { return reset_result(ResetOutcome::recovery_required); }
            if (format < 2) { return reset_result(ResetOutcome::unsupported); }
            if (cancelled(op)) { return reset_result(ResetOutcome::cancelled); }
            verify_current();
            if (plan.expected != current->version) { return reset_result(ResetOutcome::conflict); }
            if (!id(plan.new_epoch) || plan.new_epoch == epoch || !hex(plan.catalog_digest, 64) || plan.bindings.empty() ||
                plan.bindings.size() > max_bindings || plan.participants.empty() || plan.participants.size() > reset_inventory_limit) { invalid(); }
            std::sort(plan.bindings.begin(), plan.bindings.end()); std::sort(plan.participants.begin(), plan.participants.end());
            if (std::adjacent_find(plan.bindings.begin(), plan.bindings.end()) != plan.bindings.end() ||
                std::adjacent_find(plan.participants.begin(), plan.participants.end()) != plan.participants.end()) { invalid(); }
            for (const auto& name : plan.bindings) { if (!binding_id(name)) { invalid(); } }
            for (const auto& name : plan.participants) { if (!reset_detail::valid_name(name)) { invalid(); } }
            if (!std::binary_search(plan.participants.begin(), plan.participants.end(), "config_store")) { invalid(); }
            std::vector<std::string> actual;
            for (const auto& e : entries("bindings")) {
                if (e.directory) { invalid(); }
                if (!e.name.ends_with(".json")) {
                    const auto dot = e.name.find(".json.");
                    if (dot == e.name.npos || !binding_id(e.name.substr(0, dot)) || !temp_name(e.name, e.name.substr(0, dot + 5))) { invalid(); }
                    continue;
                }
                const auto name = e.name.substr(0, e.name.size() - 5); const auto b = load_binding(name);
                (void)load_snapshot(b.active, name);
                visit_additional_refs(b, [&](const Ref& ref) { (void)load_snapshot(ref, name); });
                actual.push_back(name);
            }
            std::sort(actual.begin(), actual.end());
            if (actual != plan.bindings) { return reset_result(ResetOutcome::conflict); }
            auto [candidate, content, hashes] = normalize(std::move(plan.defaults));
            if (candidate.hardware_profile_digest != current->hardware_profile_digest) { invalid(); }
            std::size_t size = 0; for (const auto& file : candidate.files) { size += file.bytes.size(); }
            capacity(size, plan.operation_id);
            ConfigResetRecord record;
            record.operation_id = plan.operation_id; record.request_digest = request; record.context = plan.context;
            record.expected = plan.expected; record.target = {store_id, selected, plan.new_epoch, 1, {}};
            const auto existing = entries("generations");
            for (unsigned i = 0; i < 8; ++i) {
                const auto gen = next_id();
                if (std::none_of(existing.begin(), existing.end(), [&](const auto& e) { return e.name == gen; })) { record.target.generation_id = gen; break; }
            }
            if (record.target.generation_id.empty()) { throw Fault{StoreOutcome::capacity}; }
            record.hardware_digest = candidate.hardware_profile_digest; record.defaults_digest = content;
            record.catalog_digest = plan.catalog_digest; record.bindings = plan.bindings;
            record.binding_digest = reset_detail::binding_digest(record.bindings);
            for (const auto& name : plan.participants) { record.participants.push_back({name, false, {}, 0}); }
            Json manifest{{"format", "sbk.config.generation"}, {"format_version", 2}, {"store_id", store_id}, {"config_epoch", plan.new_epoch},
                {"revision", "1"}, {"generation_id", record.target.generation_id}, {"operation_id", plan.operation_id}, {"request_digest", request},
                {"hardware_profile_digest", record.hardware_digest}, {"content_digest", content}, {"change_context", encode_context(plan.context)}, {"files", Json::array()}};
            for (std::size_t i = 0; i < candidate.files.size(); ++i) {
                const auto& file = candidate.files[i];
                manifest["files"].push_back({{"name", file.name}, {"schema_id", file.schema_id}, {"schema_version", file.schema_version}, {"bytes", file.bytes.size()}, {"sha256", hashes[i]}});
            }
            const auto manifest_bytes = dump(manifest); record.manifest_digest = digest(manifest_bytes);
            if (manifest_bytes.size() > limits.manifest_bytes) { throw Fault{StoreOutcome::capacity}; }
            ConfigResetState next{reset ? reset->completed : std::nullopt, record};
            // Validate the complete bounded record before creating or deleting anything.
            auto worst = next;
            worst.pending->phase = ResetPhase::cleaning;
            for (auto& p : worst.pending->participants) { p.purged = true; p.session = record.operation_id; p.sequence = UINT64_MAX; }
            if (reset_detail::encode(worst).size() + 32 > limits.record_bytes) { throw Fault{StoreOutcome::capacity}; }
            const auto stage = "staging/" + plan.operation_id;
            io_check(fs->create_directory(stage));
            for (const auto& file : candidate.files) { io_check(fs->write_new(stage + '/' + file.name, file.bytes)); }
            io_check(fs->write_new(stage + "/manifest.json", manifest_bytes)); io_check(fs->sync_directory(stage));
            io_check(fs->publish_directory(stage, "generations/" + record.target.generation_id));
            io_check(fs->sync_directory("staging")); io_check(fs->sync_directory("generations"));
            (void)factory_snapshot(record);
            if (cancelled(op)) { return reset_result(ResetOutcome::cancelled); }
            verify_current();
            persist_reset(std::move(next), attempted, op);
            return reset_result(ResetOutcome::pending);
        } catch (const reset_detail::CodecError& e) { return reset_fault({e.unsupported ? StoreOutcome::unsupported : StoreOutcome::invalid_input}, attempted); }
          catch (const Fault& f) { return reset_fault(f, attempted); }
          catch (...) { return reset_fault({StoreOutcome::io_failed, FileError::io}, attempted); }
    }
    void clean_reset_files(const ConfigResetRecord& record, const FileOperation& op) {
        for (const std::string parent : {"staging", "generations"}) {
            for (const auto& e : entries(parent)) {
                if (!e.directory || !id(e.name)) { invalid(); }
                if (parent == "generations" && e.name == record.target.generation_id) { continue; }
                remove_generation(parent, e.name, op);
            }
        }
        for (const std::string parent : {"", "bindings"}) {
            for (const auto& e : entries(parent)) {
                bool remove = parent.empty() && (temp_name(e.name, "store.json") || temp_name(e.name, "operations.json") || temp_name(e.name, "reset-state.json"));
                if (parent == "bindings") {
                    const auto dot = e.name.find(".json.");
                    remove = dot != e.name.npos && binding_id(e.name.substr(0, dot)) && temp_name(e.name, e.name.substr(0, dot + 5));
                }
                if (remove) {
                    check_admission(op);
                    io_check(fs->remove_file(parent.empty() ? e.name : parent + '/' + e.name)); io_check(fs->sync_directory(parent));
                }
            }
        }
        // A previous unlink/rmdir can be visible even if its parent sync failed.
        // Check the parent barriers even when this recovery pass removed nothing.
        for (const auto parent : {"staging", "generations", "bindings"}) { io_check(fs->sync_directory(parent)); }
    }
    void verify_factory_bindings(const ConfigResetRecord& record) {
        std::vector<std::string> actual;
        for (const auto& e : entries("bindings")) {
            if (e.directory) { invalid(); }
            if (!e.name.ends_with(".json")) {
                const auto dot = e.name.find(".json.");
                if (dot == e.name.npos || !binding_id(e.name.substr(0, dot)) || !temp_name(e.name, e.name.substr(0, dot + 5))) { invalid(); }
                continue; // Atomic-write orphan is removed only after all real bindings verify.
            }
            const auto name = e.name.substr(0, e.name.size() - 5);
            const auto b = load_binding(name);
            if (b.active != factory_ref(record) || b.confirmed || !b.pins.empty()) { invalid(); }
            actual.push_back(name);
        }
        std::sort(actual.begin(), actual.end()); if (actual != record.bindings) { invalid(); }
    }
    ConfigResetResult advance(std::string_view operation, const ConfigResetReceipt* receipt, FileOperation op) {
        bool attempted = false;
        try {
            if (!id(operation) || selected.empty()) { return reset_result(ResetOutcome::invalid); }
            reset_verified = false;
            io_check(fs->check_root()); root_layout(true);
            const auto control_record = read_json("store.json", limits.record_bytes);
            auto [f, c] = control_format(control_record); reset_linkage(control_record); reconcile_reset_temps();
            store_id = str(control_record, "store_id"); epoch = str(control_record, "config_epoch");
            format = f; format_context = std::move(c); last_reset_id = f == 3 ? str(control_record, "last_reset_id") : std::string{};
            if (!reset) {
                const auto reopened = open(selected);
                return reset_result(reopened.outcome == StoreOutcome::loaded ? ResetOutcome::not_started : ResetOutcome::recovery_required, reopened.file_error);
            }
            if (!reset->pending) {
                if (!reset->completed || reset->completed->operation_id != operation) { return reset_result(ResetOutcome::conflict); }
                const auto reopened = open(selected);
                return reset_result(reopened.outcome == StoreOutcome::loaded ? ResetOutcome::completed : ResetOutcome::recovery_required, reopened.file_error);
            }
            if (reset->pending->operation_id != operation) { return reset_result(ResetOutcome::conflict); }
            current.reset(); retained.reset(); state = StoreState::reconcile_required;
            // A prior intent rename may have succeeded while its directory sync failed.
            io_check(fs->sync_directory({}));
            reset_verified = true;
            check_admission(op);
            auto next = *reset; auto& r = *next.pending;
            (void)factory_snapshot(r);
            if (receipt && r.phase != ResetPhase::purging) { return reset_result(ResetOutcome::invalid); }
            switch (r.phase) {
            case ResetPhase::prepared: {
                // A previous fence may already have committed while its phase write failed.
                if (epoch != r.target.config_epoch) {
                    auto updated = control_record;
                    updated["format_version"] = 3; updated["reset_protocol"] = 1;
                    updated["config_epoch"] = r.target.config_epoch; updated["last_reset_id"] = r.operation_id;
                    io_check({atomic("store.json", updated, limits.record_bytes, nullptr, op).error});
                }
                io_check(fs->sync_directory({}));
                r.phase = ResetPhase::epoch_fenced; persist_reset(std::move(next), attempted, op); break;
            }
            case ResetPhase::epoch_fenced:
                r.phase = ResetPhase::purging; persist_reset(std::move(next), attempted, op); break;
            case ResetPhase::purging: {
                if (receipt) {
                    const auto p = std::find_if(r.participants.begin(), r.participants.end(), [&](const auto& item) { return item.id == receipt->participant; });
                    if (p == r.participants.end() || p->id == "config_store" || !id(receipt->session) || !receipt->sequence) { return reset_result(ResetOutcome::invalid); }
                    if (!p->purged) {
                        p->purged = true; p->session = receipt->session; p->sequence = receipt->sequence;
                        persist_reset(std::move(next), attempted, op);
                    }
                    return reset_result(ResetOutcome::pending);
                }
                if (std::any_of(r.participants.begin(), r.participants.end(), [](const auto& p) { return p.id != "config_store" && !p.purged; })) {
                    return reset_result(ResetOutcome::pending);
                }
                for (const auto& name : r.bindings) {
                    const Binding b{name, factory_ref(r), {}, {}};
                    io_check({atomic("bindings/" + name + ".json", encode_binding_at(b, r.target.config_epoch), limits.record_bytes, nullptr, op).error});
                }
                journal.clear(); write_journal(op);
                r.phase = ResetPhase::factory_bound; persist_reset(std::move(next), attempted, op); break;
            }
            case ResetPhase::factory_bound:
                verify_factory_bindings(r); clean_reset_files(r, op);
                for (auto& p : r.participants) { if (p.id == "config_store") { p.purged = true; p.session = r.operation_id; p.sequence = 1; } }
                r.phase = ResetPhase::cleaning; persist_reset(std::move(next), attempted, op); break;
            case ResetPhase::cleaning: {
                verify_factory_bindings(r); clean_reset_files(r, op); load_journal();
                if (!journal.empty()) { invalid(); }
                auto snapshot = factory_snapshot(r);
                auto prepared_binding = load_binding(selected);
                auto prepared_retention = retention_view(prepared_binding, format, format_context);
                r.phase = ResetPhase::completed; next.completed = std::move(r); next.pending.reset();
                persist_reset(std::move(next), attempted, op);
                current = std::move(snapshot); retained = std::move(prepared_retention); binding = std::move(prepared_binding); state = StoreState::ready;
                return reset_result(ResetOutcome::completed);
            }
            case ResetPhase::completed: invalid();
            }
            return reset_result(ResetOutcome::pending);
        } catch (const reset_detail::CodecError& e) { return reset_fault({e.unsupported ? StoreOutcome::unsupported : StoreOutcome::invalid_input}, true); }
          catch (const Fault& f) { return f.outcome == StoreOutcome::cancelled ? reset_result(ResetOutcome::pending) : reset_fault(f, true); }
          catch (...) { return reset_fault({StoreOutcome::io_failed, FileError::io}, true); }
    }
    std::set<std::string> generation_references(const FileOperation& op = {}) {
        std::set<std::string> keep;
        std::size_t count = 0;
        for (const auto& e : entries("bindings")) {
            check_admission(op);
            if (e.directory) { invalid(); }
            if (!e.name.ends_with(".json")) {
                const auto marker = e.name.find(".json.");
                if (marker == e.name.npos || !binding_id(e.name.substr(0, marker)) ||
                    !temp_name(e.name, e.name.substr(0, marker + 5))) { invalid(); }
                continue;
            }
            const auto name = e.name.substr(0, e.name.size() - 5);
            if (++count > max_bindings) { throw Fault{StoreOutcome::capacity}; }
            const auto b = load_binding(name);
            auto retain = [&](const Ref& r) {
                (void)load_snapshot(r, name, {}, 0, true, {}, op);
                keep.insert(r.generation);
            };
            retain(b.active);
            visit_additional_refs(b, retain);
        }
        return keep;
    }
    StoreResult gc_generations(const ConfigVersion& expected, const ConfigVersion* applied, const FileOperation& op) {
        if (state != StoreState::ready || !current) { return result(StoreOutcome::recovery_required); }
        if (expected != current->version) { return result(StoreOutcome::conflict); }
        if (applied && (applied->store_id != expected.store_id || applied->config_epoch != expected.config_epoch ||
                applied->binding_id != expected.binding_id || !applied->revision || applied->revision > expected.revision ||
                !id(applied->generation_id))) { return result(StoreOutcome::conflict); }
        bool removing = false;
        try {
            check_admission(op);
            io_check(fs->check_root()); verify_current(false);
            const auto disk = decode_journal(read_json("operations.json", limits.journal_bytes));
            if (!disk.entries.empty() && disk.entries.back().phase == "intent") { throw Fault{StoreOutcome::maintenance}; }
            if (disk.entries != journal) { invalid(StoreOutcome::recovery_required); }
            auto keep = generation_references(op);
            if (applied && *applied != expected) {
                check_admission(op);
                const auto manifest = read("generations/" + applied->generation_id + "/manifest.json", limits.manifest_bytes);
                (void)load_snapshot({applied->revision, applied->generation_id, digest(manifest)}, selected,
                    {}, 0, true, {}, op, manifest);
                keep.insert(applied->generation_id);
            }
            const auto generations = entries("generations");
            for (const auto& e : generations) { if (!e.directory || !id(e.name)) { invalid(); } }
            for (const auto& e : generations) {
                if (keep.contains(e.name)) { continue; }
                check_admission(op);
                removing = true;
                remove_generation("generations", e.name, op);
                removing = false;
            }
            check_admission(op);
            return result(StoreOutcome::saved);
        } catch (const Fault& f) {
            if (f.outcome != StoreOutcome::cancelled || removing) { state = StoreState::recovery_required; }
            return result(f.outcome == StoreOutcome::invalid_input ? StoreOutcome::recovery_required : f.outcome, f.error);
        } catch (...) {
            state = StoreState::recovery_required;
            return result(StoreOutcome::recovery_required);
        }
    }
    StoreResult gc() {
        if (state != StoreState::ready) { return result(StoreOutcome::recovery_required); }
        try {
            io_check(fs->check_root()); verify_current();
            const auto keep = generation_references();
            for (const std::string parent : {"staging", "generations"}) {
                for (const auto& e : entries(parent)) {
                    if (!e.directory || !id(e.name)) { invalid(); }
                    if (parent == "generations" && keep.contains(e.name)) { continue; }
                    remove_generation(parent, e.name);
                }
            }
            // Atomic-write orphans have narrowly defined, owner-generated names.
            for (const std::string parent : {"", "bindings"}) {
                for (const auto& e : entries(parent)) {
                    bool remove = parent.empty() ? temp_name(e.name, "operations.json") || temp_name(e.name, "store.json") : false;
                    if (parent == "bindings") {
                        const auto marker = e.name.find(".json.");
                        remove = marker != e.name.npos && binding_id(e.name.substr(0, marker)) && temp_name(e.name, e.name.substr(0, marker + 5));
                    }
                    if (remove) { io_check(fs->remove_file(parent.empty() ? e.name : parent + '/' + e.name)); io_check(fs->sync_directory(parent)); }
                }
            }
            return result(StoreOutcome::saved);
        } catch (const Fault& f) { state = StoreState::recovery_required; return result(f.outcome == StoreOutcome::invalid_input ? StoreOutcome::recovery_required : f.outcome, f.error); }
          catch (...) { state = StoreState::recovery_required; return result(StoreOutcome::recovery_required); }
    }
};

FileConfigStore::FileConfigStore(std::unique_ptr<platform::DurableFiles> fs, StoreLimits limits, std::unique_ptr<GenerationIdSource> ids) {
    const StoreLimits hard;
    if (!fs || limits.document_bytes == 0 || limits.document_bytes > hard.document_bytes || limits.generation_bytes == 0 || limits.generation_bytes > hard.generation_bytes ||
        limits.manifest_bytes == 0 || limits.manifest_bytes > hard.manifest_bytes || limits.record_bytes == 0 || limits.record_bytes > hard.record_bytes ||
        limits.journal_bytes == 0 || limits.journal_bytes > hard.journal_bytes || limits.retained_generations == 0 || limits.retained_generations > file_config_max_generations ||
        limits.operation_records == 0 || limits.operation_records > hard.operation_records || limits.quota_bytes == 0 || limits.quota_bytes > hard.quota_bytes ||
        limits.free_space_floor_bytes > hard.free_space_floor_bytes) {
        throw std::invalid_argument("invalid file store options");
    }
    if (!ids) { ids = std::make_unique<RandomIds>(); }
    impl_ = std::make_unique<Impl>(); impl_->fs = std::move(fs); impl_->limits = limits; impl_->ids = std::move(ids);
}
FileConfigStore::~FileConfigStore() = default;
StoreResult FileConfigStore::initialize(std::string binding, std::string store, std::string epoch, FileConfigCandidate c, std::string operation, FileOperation op) {
    return initialize_impl(std::move(binding), std::move(store), std::move(epoch), std::move(c), std::move(operation), op, {});
}
StoreResult FileConfigStore::initialize_audited(std::string binding, std::string store, std::string epoch,
    FileConfigCandidate c, std::string operation, ChangeContext change, FileOperation op) {
    if (!valid_change_context(change)) { return impl_->result(StoreOutcome::invalid_input); }
    if (impl_->state == StoreState::ready && impl_->current) {
        const auto found = std::find_if(impl_->journal.begin(), impl_->journal.end(), [&](const auto& e) { return e.operation == operation && !e.old; });
        if (binding != impl_->selected || store != impl_->store_id || epoch != impl_->epoch || found == impl_->journal.end()) {
            return impl_->result(StoreOutcome::conflict);
        }
        return impl_->write(std::move(c), {}, std::move(operation), op, true, std::move(change));
    }
    return initialize_impl(std::move(binding), std::move(store), std::move(epoch), std::move(c), std::move(operation), op, std::move(change));
}
StoreResult FileConfigStore::initialize_impl(std::string binding, std::string store, std::string epoch, FileConfigCandidate c,
    std::string operation, FileOperation op, std::optional<ChangeContext> change) {
    auto& p = *impl_;
    if (!binding_id(binding) || !id(store) || !id(epoch) || !id(operation)) { return p.result(StoreOutcome::invalid_input); }
    try {
        if (cancelled(op)) { return p.result(StoreOutcome::cancelled); }
        auto normalized = p.normalize(std::move(c)); c = std::move(normalized.candidate);
        const auto entries = p.entries({});
        if (entries.size() != 1 || entries.front().name != "owner.lock") { return p.result(StoreOutcome::recovery_required); }
        std::size_t candidate_bytes = 0; for (const auto& file : c.files) { candidate_bytes += file.bytes.size(); }
        p.require_space(candidate_bytes, entries.front().bytes);
        if (cancelled(op)) { return p.result(StoreOutcome::cancelled); }
        p.selected = std::move(binding); p.store_id = std::move(store); p.epoch = std::move(epoch); p.journal.clear(); p.current.reset(); p.retained.reset(); p.binding = {};
        p.format = change ? 2U : 1U; p.format_context = change;
        p.state = StoreState::recovery_required;
        for (auto name : {"bindings", "generations", "staging"}) { io_check(p.fs->create_directory(name)); }
        io_check(p.fs->sync_directory({}));
        const auto control = p.control(p.format, p.format_context);
        io_check({p.atomic("store.json", control, p.limits.record_bytes).error}); p.write_journal();
        auto r = p.write(std::move(c), {}, std::move(operation), op, true, std::move(change));
        if (r.outcome != StoreOutcome::saved) { p.state = StoreState::recovery_required; }
        return r;
    } catch (const Fault& f) { return p.result(f.outcome, f.error); }
      catch (...) { return p.result(StoreOutcome::io_failed, FileError::io); }
}
StoreResult FileConfigStore::open(std::string binding) { return impl_->open(std::move(binding)); }
StoreResult FileConfigStore::reconcile() { return impl_->selected.empty() ? impl_->result(StoreOutcome::not_initialized) : impl_->open(impl_->selected); }
StoreResult FileConfigStore::commit(FileConfigCandidate c, const ConfigVersion& expected, std::string operation, FileOperation op) {
    if (impl_->state != StoreState::ready) { return impl_->result(StoreOutcome::recovery_required); }
    return impl_->write(std::move(c), expected, std::move(operation), op, false);
}
StoreResult FileConfigStore::commit_audited(FileConfigCandidate c, const ConfigVersion& expected,
    std::string operation, ChangeContext change, FileOperation op) {
    if (impl_->state != StoreState::ready) { return impl_->result(StoreOutcome::recovery_required); }
    return impl_->write(std::move(c), expected, std::move(operation), op, false, std::move(change));
}
StoreResult FileConfigStore::upgrade_metadata_v2(const ConfigVersion& expected, ChangeContext change, FileOperation op) {
    auto& p = *impl_;
    if (!valid_change_context(change)) { return p.result(StoreOutcome::invalid_input); }
    if (p.state != StoreState::ready || !p.current) { return p.result(StoreOutcome::recovery_required); }
    bool attempted = false;
    StoreResult committed;
    StoreResult uncertain;
    try {
        if (cancelled(op)) { return p.result(StoreOutcome::cancelled); }
        p.verify_current();
        if (expected != p.current->version) { return p.result(StoreOutcome::conflict); }
        if (p.format >= 2) { return p.result(StoreOutcome::no_change); }
        if (std::any_of(p.journal.begin(), p.journal.end(), [](const auto& e) { return e.phase == "intent"; })) {
            return p.result(StoreOutcome::recovery_required);
        }
        (void)p.load_snapshot(p.binding.active, p.selected);
        visit_additional_refs(p.binding, [&](const Ref& ref) { (void)p.load_snapshot(ref, p.selected); });
        std::optional<ChangeContext> prepared_context{std::move(change)};
        auto prepared = p.retention_view(p.binding, 2, prepared_context);
        const auto control = p.control(2, prepared_context);
        committed = p.result(StoreOutcome::saved); uncertain = p.result(StoreOutcome::commit_indeterminate);
        if (cancelled(op)) { return p.result(StoreOutcome::cancelled); }
        p.verify_current();
        const auto r = p.atomic("store.json", control, p.limits.record_bytes, &attempted);
        io_check({r.error});
        p.format = 2; p.format_context = std::move(prepared_context); p.retained = std::move(prepared);
        return committed;
    } catch (const Fault& f) {
        if (attempted) { p.state = StoreState::reconcile_required; uncertain.file_error = f.error; return uncertain; }
        if (f.outcome == StoreOutcome::invalid_input || f.outcome == StoreOutcome::unsupported || f.outcome == StoreOutcome::recovery_required || f.error == FileError::unsafe) {
            p.state = StoreState::recovery_required;
        }
        return p.result(f.outcome == StoreOutcome::invalid_input ? StoreOutcome::recovery_required : f.outcome, f.error);
    } catch (...) {
        if (attempted) { p.state = StoreState::reconcile_required; uncertain.file_error = FileError::io; return uncertain; }
        return p.result(StoreOutcome::not_committed, FileError::io);
    }
}
std::shared_ptr<const StoreRetentionView> FileConfigStore::retention_view() const noexcept {
    return impl_->state == StoreState::ready ? impl_->retained : nullptr;
}
std::optional<StoreOperationInfo> FileConfigStore::operation_info(std::string_view operation) const {
    if (!id(operation) || (impl_->reset && impl_->reset->pending)) { return {}; }
    for (const auto& e : impl_->journal) {
        if (e.operation == operation) {
            return StoreOperationInfo{impl_->version(e.next, e.binding), e.phase == "saved" ? OperationPhase::saved :
                e.phase == "intent" ? OperationPhase::intent : OperationPhase::not_committed, e.context};
        }
    }
    return {};
}
StoreResult FileConfigStore::mark_confirmed(const ConfigVersion& v) { return impl_->retention(v, 0); }
StoreResult FileConfigStore::mark_confirmed(const ConfigVersion& v, FileOperation op) { return impl_->retention(v, 0, op); }
ConfirmedConfigRead FileConfigStore::load_confirmed(const ConfigVersion& active, const ConfigVersion& confirmed, FileOperation op) {
    auto& p = *impl_;
    if (p.state != StoreState::ready || !p.current) { return {}; }
    if (!p.binding.confirmed) { return {StoreOutcome::not_initialized, FileError::none, {}}; }
    if (p.current->version != active || p.version(*p.binding.confirmed, p.selected) != confirmed) {
        return {StoreOutcome::conflict, FileError::none, {}};
    }
    try {
        check_admission(op);
        io_check(p.fs->check_root());
        p.verify_current();
        return {StoreOutcome::loaded, FileError::none,
            p.load_snapshot(*p.binding.confirmed, p.selected, {}, 0, true, {}, op)};
    } catch (const Fault& f) {
        if (f.outcome == StoreOutcome::cancelled) { return {f.outcome, f.error, {}}; }
        p.state = StoreState::recovery_required;
        return {StoreOutcome::recovery_required, f.error, {}};
    } catch (...) {
        p.state = StoreState::recovery_required;
        return {StoreOutcome::recovery_required, FileError::io, {}};
    }
}
StoreResult FileConfigStore::pin(const ConfigVersion& v) { return impl_->retention(v, 1); }
StoreResult FileConfigStore::unpin(const ConfigVersion& v) { return impl_->retention(v, -1); }
StoreResult FileConfigStore::collect_garbage() { return impl_->gc(); }
StoreResult FileConfigStore::collect_unreferenced_generations(const ConfigVersion& expected,
    const ConfigVersion* applied, FileOperation operation) {
    return impl_->gc_generations(expected, applied, operation);
}
ConfigInventoryResult FileConfigStore::inspect_storage(const ConfigVersion& expected, FileOperation operation) {
    auto& p = *impl_;
    if (p.reset && p.reset->pending) { return {StoreOutcome::maintenance, FileError::none, {}}; }
    if (p.state != StoreState::ready || !p.current) { return {}; }
    if (expected != p.current->version) { return {StoreOutcome::conflict, FileError::none, {}}; }
    const auto began = std::chrono::steady_clock::now();
    operation.deadline = std::min(operation.deadline, began + config_inventory_max_window);
    try {
        auto inventory = p.inspect_inventory(operation);
        inventory.began_at = began; inventory.valid_until = operation.deadline;
        inventory.sampled_at = std::chrono::steady_clock::now();
        check_admission(operation);
        // The admission callback may itself consume the remaining time or
        // trigger stop. Do not accept an observation after that final callback.
        if (operation.stop.stop_requested() || std::chrono::steady_clock::now() >= operation.deadline) {
            return {StoreOutcome::cancelled, FileError::none, {}};
        }
        return {StoreOutcome::loaded, FileError::none, std::move(inventory)};
    } catch (const std::bad_alloc&) { return {StoreOutcome::capacity, FileError::none, {}}; }
      catch (const reset_detail::CodecError& e) {
        p.state = StoreState::recovery_required;
        return {e.unsupported ? StoreOutcome::unsupported : StoreOutcome::recovery_required, FileError::none, {}};
    } catch (const Fault& f) {
        if (f.outcome == StoreOutcome::cancelled || f.outcome == StoreOutcome::maintenance) { return {f.outcome, f.error, {}}; }
        p.state = StoreState::recovery_required;
        return {f.outcome == StoreOutcome::unsupported || f.outcome == StoreOutcome::capacity ? f.outcome : StoreOutcome::recovery_required, f.error, {}};
    } catch (...) {
        p.state = StoreState::recovery_required;
        return {StoreOutcome::recovery_required, FileError::io, {}};
    }
}
ConfigInventoryResult FileConfigStore::inspect_prepared_branch(const ConfigVersion& expected,FileOperation operation) {
    auto& p=*impl_;
    if (p.state!=StoreState::closed || p.current || !binding_id(expected.binding_id) || !id(expected.store_id) ||
        !id(expected.config_epoch) || !id(expected.generation_id) || !expected.revision) { return {StoreOutcome::invalid_input,FileError::none,{}}; }
    const auto began=std::chrono::steady_clock::now(); operation.deadline=std::min(operation.deadline,began+config_branch_prepare_max_window);
    try {
        check_admission(operation); io_check(p.fs->check_root()); p.root_layout();
        const auto control=p.read_json("store.json",p.limits.record_bytes);
        const auto [format,context]=p.control_format(control);
        if (format!=2 || p.reset || str(control,"store_id")!=expected.store_id || str(control,"config_epoch")!=expected.config_epoch) { invalid(StoreOutcome::conflict); }
        p.store_id=expected.store_id; p.epoch=expected.config_epoch; p.selected=expected.binding_id; p.format=format; p.format_context=context;
        check_admission(operation); p.load_journal(); if (!p.journal.empty()) { invalid(StoreOutcome::recovery_required); }
        check_admission(operation); p.binding=p.load_binding(expected.binding_id);
        if (p.version(p.binding.active,expected.binding_id)!=expected) { invalid(StoreOutcome::conflict); }
        p.current=p.load_snapshot(p.binding.active,p.selected,{},0,true,{},operation);
        auto inventory=p.inspect_inventory(operation);
        check_admission(operation);
        if (operation.stop.stop_requested() || std::chrono::steady_clock::now()>=operation.deadline) { invalid(StoreOutcome::cancelled); }
        inventory.began_at=began; inventory.sampled_at=std::chrono::steady_clock::now(); inventory.valid_until=operation.deadline;
        // Do not turn a read-only verifier into a live ready store.
        p.current.reset(); p.state=StoreState::closed;
        return {StoreOutcome::loaded,FileError::none,std::move(inventory)};
    } catch (const Fault& fault) {
        p.current.reset(); p.state=StoreState::recovery_required; return {fault.outcome,fault.error,{}};
    } catch (...) { p.current.reset(); p.state=StoreState::recovery_required; return {StoreOutcome::recovery_required,FileError::io,{}}; }
}
ConfigInventoryResult FileConfigStore::verify_prepared_branch(const ConfigBranchForkPlan& plan,ChangeContext change,FileOperation operation) {
    const auto expected=config_branch_target_version(plan,plan.expected_source.binding_id);
    if (!expected || !valid_change_context(change)) { return {StoreOutcome::invalid_input,FileError::none,{}}; }
    operation.deadline=std::min(operation.deadline,std::chrono::steady_clock::now()+config_branch_prepare_max_window);
    auto result=inspect_prepared_branch(*expected,operation); if (!result.inventory) { return result; }
    auto& p=*impl_;
    try {
        const auto encoded=encode_config_branch_plan(plan); if (!encoded) { invalid(); }
        const auto plan_hash=digest(*encoded);
        if (result.inventory->bindings.size()!=plan.bindings.size() || result.inventory->generations.size()!=plan.bindings.size()) { invalid(StoreOutcome::conflict); }
        for (const auto& binding:result.inventory->bindings) {
            check_admission(operation); const auto target=config_branch_target_version(plan,binding.binding_id);
            if (!target || binding.active!=*target || binding.confirmed || !binding.pins.empty()) { invalid(StoreOutcome::conflict); }
            const auto generation=std::find_if(result.inventory->generations.begin(),result.inventory->generations.end(),[&](const auto& row){return row.generation_id==target->generation_id;});
            if (generation==result.inventory->generations.end() || generation->metadata_format!=2) { invalid(StoreOutcome::conflict); }
            const auto fork=std::find_if(plan.bindings.begin(),plan.bindings.end(),[&](const auto& row){return row.binding_id==binding.binding_id;});
            if (fork==plan.bindings.end() || generation->hardware_profile_digest!=fork->hardware_sha256 || generation->content_digest!=fork->content_sha256) { invalid(StoreOutcome::conflict); }
            const auto raw=p.read("generations/"+target->generation_id+"/manifest.json",p.limits.manifest_bytes);
            if (digest(raw)!=generation->manifest_sha256) { invalid(StoreOutcome::conflict); }
            const auto manifest=parse(raw);
            const auto request=digest(dump(Json{{"branch_plan_sha256",plan_hash},{"binding_id",binding.binding_id},{"change_context",encode_context(change)}}));
            if (str(manifest,"operation_id")!=plan.operation_id || str(manifest,"request_digest")!=request || context(manifest.at("change_context"))!=change) { invalid(StoreOutcome::conflict); }
        }
        check_admission(operation);
        if (operation.stop.stop_requested() || std::chrono::steady_clock::now()>=operation.deadline) { invalid(StoreOutcome::cancelled); }
        result.inventory->sampled_at=std::chrono::steady_clock::now(); return result;
    } catch (const Fault& fault) { p.state=StoreState::recovery_required; return {fault.outcome,fault.error,{}}; }
      catch (...) { p.state=StoreState::recovery_required; return {StoreOutcome::recovery_required,FileError::io,{}}; }
}
ConfigBranchImportResult FileConfigStore::prepare_branch(FileConfigStore& destination,
    const ConfigBranchForkPlan& plan,ChangeContext change,FileOperation operation) {
    return prepare_branch_impl(destination,plan,std::move(change),operation,false);
}
ConfigBranchImportResult FileConfigStore::recover_prepared_branch(FileConfigStore& destination,
    const ConfigBranchForkPlan& plan,ChangeContext change,FileOperation operation) {
    return prepare_branch_impl(destination,plan,std::move(change),operation,true);
}
ConfigBranchImportResult FileConfigStore::prepare_branch_impl(FileConfigStore& destination,
    const ConfigBranchForkPlan& plan,ChangeContext change,FileOperation operation,bool recover) {
    ConfigBranchImportResult result; result.recovered=recover;
    auto& source=*impl_; auto& target=*destination.impl_;
    const auto began=std::chrono::steady_clock::now();
    operation.deadline=std::min(operation.deadline,began+config_branch_prepare_max_window);
    bool source_read=false,target_started=false;
    try {
        if (this==&destination || !valid_config_branch_plan(plan) || !valid_change_context(change)) { invalid(); }
        if (plan.owner_id!="manager.config" || plan.migration_id!="single-root-to-branches-v1") { invalid(StoreOutcome::unsupported); }
        if (source.reset && source.reset->pending) { invalid(StoreOutcome::maintenance); }
        if (source.state!=StoreState::ready || !source.current) { invalid(StoreOutcome::recovery_required); }
        if (source.current->version!=plan.expected_source || target.state!=StoreState::closed || target.current) { invalid(StoreOutcome::conflict); }
        check_admission(operation);
        const auto from=source.fs->root_identity(),to=target.fs->root_identity();
        if (from.error==FileError::unsupported || to.error==FileError::unsupported) { invalid(StoreOutcome::unsupported); }
        io_check(from); io_check(to);
        if (from.identity==to.identity) { invalid(StoreOutcome::conflict); }
        result.source_root=from.identity; result.target_root=to.identity;
        source_read=true;
        const auto inventory=source.inspect_inventory(operation);
        source_read=false;
        if (inventory.inventory_sha256!=plan.source_inventory_sha256 || inventory.control.format_version!=plan.source_store_format ||
            inventory.bindings.size()!=plan.bindings.size()) { invalid(StoreOutcome::conflict); }
        // Until the outer global barrier exists, never downgrade reset semantics.
        if (inventory.control.format_version==3 || inventory.reset || plan.completed_reset) { invalid(StoreOutcome::unsupported); }
        if (plan.bindings.size()>=target.limits.retained_generations) { invalid(StoreOutcome::capacity); }
        if (recover) {
            const auto verified=destination.verify_prepared_branch(plan,change,operation);
            if (!verified.inventory) { throw Fault{verified.outcome,verified.file_error}; }
        } else {
            const auto root_entries=target.entries({});
            if (root_entries.size()!=1 || root_entries.front().name!="owner.lock" || root_entries.front().directory || root_entries.front().bytes) {
                invalid(StoreOutcome::conflict);
            }
        }
        const auto encoded=encode_config_branch_plan(plan); if (!encoded) { invalid(); }
        result.plan_sha256=digest(*encoded);
        struct Copy { std::string from,to,sha256; std::size_t bytes; };
        struct Metadata { std::string path,bytes; };
        std::vector<Copy> documents; std::vector<Metadata> metadata;
        std::vector<platform::FileAllocation> allocations;
        std::vector<std::string> directories{"bindings","generations","staging"};
        target.store_id=plan.target_store_id; target.epoch=plan.target_config_epoch;
        target.selected=plan.expected_source.binding_id; target.format=2; target.format_context=change; target.journal.clear();
        const auto add_metadata=[&](std::string path,std::string bytes,std::size_t maximum) {
            if (bytes.size()>maximum) { invalid(StoreOutcome::capacity); }
            allocations.push_back({path,bytes.size()}); metadata.push_back({std::move(path),std::move(bytes)});
        };
        for (const auto& fork:plan.bindings) {
            check_admission(operation);
            const auto binding=std::find_if(inventory.bindings.begin(),inventory.bindings.end(),[&](const auto& row){return row.binding_id==fork.binding_id;});
            const auto generation=std::find_if(inventory.generations.begin(),inventory.generations.end(),[&](const auto& row){return row.generation_id==fork.source_generation_id;});
            if (binding==inventory.bindings.end() || generation==inventory.generations.end() ||
                binding->active.revision!=fork.source_revision || binding->active.generation_id!=fork.source_generation_id ||
                generation->revision!=fork.source_revision || generation->hardware_profile_digest!=fork.hardware_sha256 ||
                generation->content_digest!=fork.content_sha256 || std::any_of(inventory.generations.begin(),inventory.generations.end(),
                    [&](const auto& row){return row.generation_id==fork.target_generation_id;})) { invalid(StoreOutcome::conflict); }
            const auto prefix="generations/"+fork.target_generation_id;
            directories.push_back(prefix);
            source_read=true;
            const auto raw=source.read("generations/"+fork.source_generation_id+"/manifest.json",source.limits.manifest_bytes);
            if (digest(raw)!=generation->manifest_sha256) { invalid(StoreOutcome::recovery_required); }
            auto manifest=parse(raw); source_read=false;
            std::size_t generation_bytes=0;
            for (const auto& file:manifest.at("files")) {
                const auto bytes=file.at("bytes").get<std::uint64_t>();
                if (bytes>target.limits.document_bytes || bytes>target.limits.generation_bytes-generation_bytes) { invalid(StoreOutcome::capacity); }
                generation_bytes+=static_cast<std::size_t>(bytes);
                const auto name=str(file,"name"),path=prefix+'/'+name;
                documents.push_back({"generations/"+fork.source_generation_id+'/'+name,path,str(file,"sha256"),static_cast<std::size_t>(bytes)});
                allocations.push_back({path,bytes});
            }
            manifest["format_version"]=2; manifest["store_id"]=target.store_id; manifest["config_epoch"]=target.epoch;
            manifest["revision"]="1"; manifest["generation_id"]=fork.target_generation_id; manifest["operation_id"]=plan.operation_id;
            manifest["request_digest"]=digest(dump(Json{{"branch_plan_sha256",result.plan_sha256},{"binding_id",fork.binding_id},
                {"change_context",encode_context(change)}}));
            manifest["change_context"]=encode_context(change);
            auto bytes=dump(manifest);
            const Ref reference{1,fork.target_generation_id,digest(bytes)};
            add_metadata(prefix+"/manifest.json",std::move(bytes),target.limits.manifest_bytes);
            add_metadata("bindings/"+fork.binding_id+".json",dump(target.encode_binding({fork.binding_id,reference,{},{}})),target.limits.record_bytes);
        }
        add_metadata("store.json",dump(target.control(2,change)),target.limits.record_bytes);
        add_metadata("operations.json",dump(target.encode_journal()),target.limits.journal_bytes);
        for (const auto& allocation:allocations) {
            if (allocation.bytes>target.limits.quota_bytes-result.reserved_bytes) { invalid(StoreOutcome::capacity); }
            result.reserved_bytes+=allocation.bytes;
        }
        check_admission(operation);
        if (recover) {
            for (const auto& file:metadata) {
                check_admission(operation);
                if (target.read(file.path,file.bytes.size())!=file.bytes) { invalid(StoreOutcome::conflict); }
            }
        }
        target_started=true; target.state=StoreState::recovery_required;
        if (!recover) { for (const auto& directory:directories) { check_admission(operation); io_check(target.fs->create_directory(directory)); } }
        const platform::FileWork work{[](const void* context) noexcept {
            const auto& op=*static_cast<const FileOperation*>(context);
            return !cancelled(op) && !op.stop.stop_requested() && std::chrono::steady_clock::now()<op.deadline;
        },&operation};
        auto reserved=recover?target.fs->confirm_existing_files(allocations,target.limits.free_space_floor_bytes,work):
            target.fs->reserve_new_files(allocations,target.limits.free_space_floor_bytes,work);
        if (reserved.error==FileError::unsupported) { invalid(StoreOutcome::unsupported); }
        if (reserved.error==FileError::cancelled) { invalid(StoreOutcome::cancelled); }
        io_check(reserved); if (!reserved.files) { throw Fault{StoreOutcome::io_failed,FileError::io}; }
        const auto write=[&](std::string_view path,std::string_view bytes) {
            while (!bytes.empty()) {
                check_admission(operation);
                const auto amount=std::min(bytes.size(),platform::reserved_chunk_bytes);
                const auto written=reserved.files->append(path,std::span{bytes.data(),amount},work);
                if (written.error==FileError::cancelled) { invalid(StoreOutcome::cancelled); }
                io_check(written); bytes.remove_prefix(amount);
            }
        };
        if (!recover) { for (const auto& file:documents) {
            check_admission(operation); source_read=true;
            const auto bytes=source.read(file.from,source.limits.document_bytes);
            if (bytes.size()!=file.bytes || digest(bytes)!=file.sha256) { invalid(StoreOutcome::recovery_required); }
            const auto document=parse(bytes);
            if (!document.is_object() || dump(document)!=bytes) { invalid(StoreOutcome::recovery_required); }
            source_read=false; write(file.to,bytes);
        }
        for (const auto& file:metadata) { write(file.path,file.bytes); } }
        check_admission(operation);
        const auto finished=reserved.files->finish(work);
        if (finished.error==FileError::cancelled) { invalid(StoreOutcome::cancelled); }
        io_check(finished);
        for (auto it=directories.rbegin();it!=directories.rend();++it) { check_admission(operation); io_check(target.fs->sync_directory(*it)); }
        io_check(target.fs->sync_directory({})); check_admission(operation);
        // Read back without open()/recovery: a private import must neither
        // reconcile unexpected journals nor lose its operation cancellation.
        for (const auto& file:metadata) {
            check_admission(operation);
            const auto actual=target.read(file.path,file.bytes.size());
            check_admission(operation);
            if (actual!=file.bytes) { invalid(StoreOutcome::recovery_required); }
        }
        target.binding=target.load_binding(plan.expected_source.binding_id);
        target.current=target.load_snapshot(target.binding.active,target.selected,{},0,true,{},operation);
        auto actual=target.inspect_inventory(operation);
        if (actual.bindings.size()!=plan.bindings.size() || actual.generations.size()!=plan.bindings.size() ||
            !target.journal.empty() || actual.control.format_version!=2 || actual.reset) { invalid(StoreOutcome::recovery_required); }
        for (const auto& binding:actual.bindings) {
            const auto expected=config_branch_target_version(plan,binding.binding_id);
            if (!expected || binding.active!=*expected || binding.confirmed || !binding.pins.empty()) { invalid(StoreOutcome::recovery_required); }
            const auto fork=std::find_if(plan.bindings.begin(),plan.bindings.end(),[&](const auto& row){return row.binding_id==binding.binding_id;});
            const auto generation=std::find_if(actual.generations.begin(),actual.generations.end(),[&](const auto& row){return row.generation_id==expected->generation_id;});
            if (generation==actual.generations.end() || generation->hardware_profile_digest!=fork->hardware_sha256 ||
                generation->content_digest!=fork->content_sha256) { invalid(StoreOutcome::recovery_required); }
        }
        source_read=true;
        const auto final_source=source.inspect_inventory(operation);
        if (source.current->version!=plan.expected_source || final_source.inventory_sha256!=inventory.inventory_sha256) { invalid(StoreOutcome::conflict); }
        source_read=false;
        const auto final_from=source.fs->root_identity(),final_to=target.fs->root_identity();
        io_check(final_from); io_check(final_to);
        if (final_from.identity!=result.source_root || final_to.identity!=result.target_root) { invalid(StoreOutcome::conflict); }
        check_admission(operation);
        if (operation.stop.stop_requested() || std::chrono::steady_clock::now()>=operation.deadline) { invalid(StoreOutcome::cancelled); }
        actual.began_at=began; actual.sampled_at=std::chrono::steady_clock::now(); actual.valid_until=operation.deadline;
        target.retained=target.retention_view(target.binding,target.format,target.format_context);
        check_admission(operation);
        if (operation.stop.stop_requested() || std::chrono::steady_clock::now()>=operation.deadline) { invalid(StoreOutcome::cancelled); }
        target.state=StoreState::ready;
        result.destination=std::move(actual); result.outcome=StoreOutcome::saved; return result;
    } catch (const Fault& fault) {
        result.outcome=fault.outcome; result.file_error=fault.error;
    } catch (const std::bad_alloc&) { result.outcome=StoreOutcome::capacity; }
      catch (...) { result.outcome=StoreOutcome::recovery_required; result.file_error=FileError::io; }
    if (source_read && result.outcome!=StoreOutcome::cancelled && result.outcome!=StoreOutcome::maintenance && result.outcome!=StoreOutcome::conflict) {
        source.state=StoreState::recovery_required;
    }
    if (target_started) { target.state=StoreState::recovery_required; target.current.reset(); target.retained.reset(); }
    result.destination.reset(); return result;
}
StoreResult FileConfigStore::operation_status(std::string_view operation) const {
    if (!id(operation)) { return impl_->result(StoreOutcome::invalid_input); }
    if (impl_->reset && impl_->reset->pending) { return {StoreOutcome::maintenance, FileError::none, {}, {}}; }
    for (const auto& e : impl_->journal) {
        if (e.operation == operation) { return impl_->result(e.phase == "saved" ? StoreOutcome::saved : e.phase == "intent" ? StoreOutcome::commit_indeterminate : StoreOutcome::not_committed, FileError::none, impl_->version(e.next, e.binding)); }
    }
    return impl_->result(StoreOutcome::not_initialized);
}
ConfigResetResult FileConfigStore::prepare_reset(ConfigResetPlan plan, FileOperation op) { return impl_->prepare(std::move(plan), op); }
ConfigResetResult FileConfigStore::advance_reset(std::string_view operation, const ConfigResetReceipt* receipt, FileOperation op) { return impl_->advance(operation, receipt, op); }
std::shared_ptr<const ConfigResetState> FileConfigStore::reset_state() const noexcept { return impl_->reset; }
std::shared_ptr<const ConfigResetState> FileConfigStore::verified_reset_state() const noexcept {
    if (!impl_->reset_verified || !impl_->reset || (impl_->state == StoreState::recovery_required && !impl_->reset->pending)) { return {}; }
    return impl_->reset;
}
StoreResult FileConfigStore::load_reset_defaults() {
    auto& p = *impl_;
    const auto previously_verified = verified_reset_state();
    try {
        p.reset_verified = false;
        io_check(p.fs->check_root()); p.root_layout(true);
        const auto control_record = p.read_json("store.json", p.limits.record_bytes);
        (void)p.control_format(control_record); p.reset_linkage(control_record); p.reconcile_reset_temps();
        if (!p.reset || !p.reset->pending) { return p.result(StoreOutcome::not_initialized); }
        auto snapshot = p.factory_snapshot(*p.reset->pending);
        if (!previously_verified || *previously_verified != *p.reset) { io_check(p.fs->sync_directory({})); }
        p.reset_verified = true;
        return {StoreOutcome::loaded, FileError::none, snapshot->version, std::move(snapshot)};
    } catch (const Fault& f) { return {f.outcome, f.error, {}, {}}; }
      catch (...) { return {StoreOutcome::recovery_required, FileError::io, {}, {}}; }
}
StoreState FileConfigStore::state() const noexcept { return impl_->state; }
std::shared_ptr<const FileConfigSnapshot> FileConfigStore::current() const noexcept { return impl_->current; }
}  // namespace sbk::edge::storage
