#include <sbk_edge/update/release_manifest.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <utility>

namespace sbk::edge::update {
namespace {
using Json = nlohmann::json;
void require(bool value) { if (!value) { throw std::invalid_argument("release_manifest"); } }
template<class Bytes> bool present(const Bytes& x) { return std::any_of(x.begin(), x.end(), [](auto b) { return b != 0; }); }
bool id(std::string_view s) {
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !s.empty() && s.size() <= 64 && alpha(s.front()) && std::all_of(s.begin(), s.end(), [&](char c) { return alpha(c) || c == '-' || c == '_' || c == '.'; });
}
std::string identifier(const Json& x) { require(x.is_string()); auto s = x.get<std::string>(); require(id(s)); return s; }
void exact(const Json& x, std::initializer_list<std::string_view> fields, std::initializer_list<std::string_view> optional = {}) {
    require(x.is_object()); for (const auto f : fields) { require(x.contains(f)); }
    const auto extra = std::count_if(optional.begin(), optional.end(), [&](auto f) { return x.contains(f); });
    require(x.size() == fields.size() + static_cast<std::size_t>(extra));
}
std::uint32_t integer(const Json& x, std::uint32_t high = UINT32_MAX, bool positive = false) {
    require(x.is_number_integer() && x >= 0 && x <= high && (!positive || x != 0)); return x.get<std::uint32_t>();
}
Digest digest(const Json& x) {
    require(x.is_string()); const auto& s = x.get_ref<const std::string&>(); require(s.size() == 64); Digest out{};
    const auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        require(c >= 'a' && c <= 'f'); return static_cast<unsigned>(c - 'a' + 10);
    };
    for (std::size_t i = 0; i < out.size(); ++i) { out[i] = static_cast<std::uint8_t>(16*nibble(s[i*2]) + nibble(s[i*2+1])); }
    require(present(out)); return out;
}
const Json& list(const Json& x, std::size_t high, bool nonempty = false) {
    require(x.is_array() && x.size() <= high && (!nonempty || !x.empty())); return x;
}
template<class List> bool unique_ids(const List& xs, std::size_t high, bool nonempty = false) {
    if (xs.size() > high || (nonempty && xs.empty())) { return false; }
    std::set<std::string_view> seen;
    for (const auto& s : xs) { if (!id(s) || !seen.insert(s).second) { return false; } } return true;
}
std::vector<std::string> identifiers(const Json& x, std::size_t high = 32, bool nonempty = false) {
    std::vector<std::string> out;
    for (const auto& item : list(x, high, nonempty)) { out.push_back(identifier(item)); }
    require(unique_ids(out, high, nonempty)); return out;
}
SchemaRange range(const Json& x) {
    exact(x, {"min", "max"}); SchemaRange r{integer(x.at("min"), 65535, true), integer(x.at("max"), 65535, true)};
    require(r.minimum <= r.maximum); return r;
}
bool valid(SchemaRange r) { return r.minimum > 0 && r.minimum <= r.maximum && r.maximum <= 65535; }
bool contains(SchemaRange r, std::uint32_t n) { return r.minimum <= n && n <= r.maximum; }
ReleaseVersion version(const Json& x) {
    exact(x, {"major", "minor", "patch"}); return {integer(x.at("major")), integer(x.at("minor")), integer(x.at("patch"))};
}
PlatformRequirements platform(const Json& x) {
    exact(x, {"compatible", "abi", "libc", "instruction", "bootloader_profile", "resource_profile", "layout_sha256", "kernel_capabilities", "update_capabilities"});
    return {identifier(x.at("compatible")), identifier(x.at("abi")), identifier(x.at("libc")), identifier(x.at("instruction")),
        identifier(x.at("bootloader_profile")), identifier(x.at("resource_profile")), digest(x.at("layout_sha256")),
        identifiers(x.at("kernel_capabilities")), identifiers(x.at("update_capabilities"), 32, true)};
}
bool valid(const PlatformRequirements& p) {
    return id(p.compatible) && id(p.abi) && id(p.libc) && id(p.instruction) && id(p.bootloader_profile) && id(p.resource_profile) &&
        present(p.layout) && unique_ids(p.kernel_capabilities, 32) && unique_ids(p.update_capabilities, 32, true);
}
template<class Items> bool has(const Items& values, std::string_view id_value) {
    return std::find(values.begin(), values.end(), id_value) != values.end();
}
template<class Items> bool includes(const Items& provided, const Items& needed) {
    return std::all_of(needed.begin(), needed.end(), [&](const auto& x) { return has(provided, x); });
}
ReleaseManifest decode(const Json& x) {
    exact(x, {"format", "mode", "version", "release_id", "build_id", "release_version", "security_version", "sbom_sha256", "platform", "hardware",
        "components", "data_owners", "allowed_sources", "recovery", "trial", "extensions"}, {"storage_support"});
    require(x.at("format") == "sbk.edge.release" && x.at("mode") == "system_ab"); const auto& v = x.at("version"); exact(v, {"major", "minor", "minimum_reader_minor"});
    require(integer(v.at("major"), 1) == 1);
    ReleaseManifest out; out.format_minor = integer(v.at("minor"), 65535); out.minimum_reader_minor = integer(v.at("minimum_reader_minor"), 65535);
    require(out.minimum_reader_minor <= out.format_minor);
    out.release_id = identifier(x.at("release_id")); out.build_id = identifier(x.at("build_id")); out.version = version(x.at("release_version"));
    out.security_version = integer(x.at("security_version")); out.sbom = digest(x.at("sbom_sha256")); out.platform = platform(x.at("platform"));
    for (const auto capability : {"ota.signed-verity", "ota.inactive-slot", "ota.trial-fallback"}) { require(has(out.platform.update_capabilities, capability)); }
    const auto& h = x.at("hardware"); exact(h, {"profile_schema", "required_capabilities"});
    out.hardware_schema = range(h.at("profile_schema")); out.hardware_capabilities = identifiers(h.at("required_capabilities"));
    std::set<std::string> components;
    for (const auto& c : list(x.at("components"), 32, true)) {
        exact(c, {"id", "version", "sha256", "activation_group", "provides", "requires"});
        ReleaseComponent item; item.id = identifier(c.at("id")); require(components.insert(item.id).second);
        item.version = version(c.at("version")); item.sha256 = digest(c.at("sha256")); item.activation_group = identifier(c.at("activation_group"));
        std::set<std::string> provided, required;
        for (const auto& p : list(c.at("provides"), 16)) {
            exact(p, {"id", "major", "min_minor", "max_minor", "features"});
            ProvidedContract contract{identifier(p.at("id")), integer(p.at("major"), 65535, true), integer(p.at("min_minor"), 65535), integer(p.at("max_minor"), 65535), {}};
            require(contract.minimum_minor <= contract.maximum_minor); std::set<std::string> feature_ids;
            for (const auto& feature : list(p.at("features"), 32)) {
                exact(feature, {"id", "min_minor"}); ContractFeature f{identifier(feature.at("id")), integer(feature.at("min_minor"), 65535)};
                require(feature_ids.insert(f.id).second && f.minimum_minor <= contract.maximum_minor); contract.features.push_back(std::move(f));
            }
            require(provided.insert(contract.id).second); item.provides.push_back(std::move(contract));
        }
        for (const auto& r : list(c.at("requires"), 16)) {
            exact(r, {"provider", "id", "major", "min_minor", "max_minor", "features"});
            RequiredContract contract{identifier(r.at("provider")), identifier(r.at("id")), integer(r.at("major"), 65535, true),
                integer(r.at("min_minor"), 65535), integer(r.at("max_minor"), 65535), identifiers(r.at("features"))};
            require(contract.minimum_minor <= contract.maximum_minor && required.insert(contract.provider + ":" + contract.id).second);
            item.requires_contracts.push_back(std::move(contract));
        }
        out.components.push_back(std::move(item));
    }
    for (const auto& c : out.components) { for (const auto& r : c.requires_contracts) { require(components.contains(r.provider)); } }
    std::set<std::string> owners;
    for (const auto& o : list(x.at("data_owners"), 16, true)) {
        exact(o, {"id", "schema_id", "read", "write_schema", "rollback_mode", "migration"}); ReleaseDataOwner item;
        item.id = identifier(o.at("id")); require(owners.insert(item.id).second); item.schema_id = identifier(o.at("schema_id"));
        item.read = range(o.at("read")); item.write_schema = integer(o.at("write_schema"), 65535, true); require(contains(item.read, item.write_schema));
        const auto& mode = o.at("rollback_mode"); require(mode == "shared_compatible" || mode == "copy_on_write");
        item.rollback = mode == "shared_compatible" ? DataRollbackMode::shared_compatible : DataRollbackMode::copy_on_write;
        const auto& m = o.at("migration");
        if (item.rollback == DataRollbackMode::shared_compatible) { require(m.is_null()); }
        else {
            exact(m, {"id", "from_schemas"}); item.migration_id = identifier(m.at("id")); std::set<std::uint32_t> sources;
            for (const auto& s : list(m.at("from_schemas"), 8, true)) {
                const auto n = integer(s, 65535, true); require(sources.insert(n).second); item.migration_sources.push_back(n);
            }
        }
        out.owners.push_back(std::move(item));
    }
    out.allowed_sources = identifiers(x.at("allowed_sources"), 32, true);
    const auto& recovery = x.at("recovery"); exact(recovery, {"mode", "allowed_fallbacks"});
    require(recovery.at("mode") == "compatible_fallback"); out.allowed_fallbacks = identifiers(recovery.at("allowed_fallbacks"), 32, true);
    const auto& trial = x.at("trial"); exact(trial, {"policy", "required_services"});
    const auto& p = trial.at("policy"); exact(p, {"probation_ms", "deadline_ms", "max_age_ms", "max_gap_ms", "suspend_ms", "require_time"});
    require(p.at("require_time").is_boolean());
    out.trial = {integer(p.at("probation_ms"), 60000), integer(p.at("deadline_ms"), 86400000), integer(p.at("max_age_ms"), 30000),
        integer(p.at("max_gap_ms"), 30000), integer(p.at("suspend_ms"), 1000), p.at("require_time").get<bool>()};
    const TrialHealthGate policy_check({{1}, {2}, {3}, {4}, {5}, {6}, 1, "policy-check"}, out.trial, {0, 0});
    out.required_services = identifiers(trial.at("required_services"), 32, true);
    for (const auto& s : out.required_services) { require(components.contains(s)); }
    const auto& e = x.at("extensions"); exact(e, {"required", "optional"}); out.required_extensions = identifiers(e.at("required")); out.optional_extensions = identifiers(e.at("optional"));
    for (const auto& extension : out.required_extensions) { require(!has(out.optional_extensions, extension)); }
    if (x.contains("storage_support")) {
        require(out.format_minor >= 1 && out.minimum_reader_minor >= 1);
        const auto& support = x.at("storage_support"); exact(support, {"version", "owners", "startup"});
        require(integer(support.at("version"), 1) == 1);
        StorageSupport decoded;
        std::set<std::string> declared_owners;
        for (const auto& o : list(support.at("owners"), 16, true)) {
            exact(o, {"owner", "component", "formats"});
            OwnerStorageSupport owner{identifier(o.at("owner")), identifier(o.at("component")), {}};
            require(owners.contains(owner.owner) && declared_owners.insert(owner.owner).second && components.contains(owner.component));
            std::set<std::string> formats;
            for (const auto& f : list(o.at("formats"), 8, true)) {
                exact(f, {"id", "read", "write"});
                StorageFormatSupport format{identifier(f.at("id")), range(f.at("read")), range(f.at("write"))};
                require(formats.insert(format.id).second && contains(format.read, format.write.minimum) && contains(format.read, format.write.maximum));
                owner.formats.push_back(std::move(format));
            }
            decoded.owners.push_back(std::move(owner));
        }
        require(declared_owners == owners);
        std::set<std::string> startup;
        for (const auto& s : list(support.at("startup"), 32)) {
            exact(s, {"component", "schema_id", "read"});
            StartupReadSupport item{identifier(s.at("component")), identifier(s.at("schema_id")), range(s.at("read"))};
            require(components.contains(item.component) && startup.insert(item.component + ":" + item.schema_id).second);
            decoded.startup.push_back(std::move(item));
        }
        out.storage_support = std::move(decoded);
    }
    return out;
}
bool valid(const ReleaseTarget& t) {
    if (!valid(t.platform) || !id(t.current_release) || !id(t.fallback_release) || !present(t.hardware) || !present(t.config) || !present(t.data) ||
        !t.hardware_schema || t.hardware_schema > 65535 || !unique_ids(t.hardware_capabilities, 32) ||
        !unique_ids(t.required_components, 32, true) || !unique_ids(t.required_services, 32, true) || !unique_ids(t.available_health_services, 32, true) || t.owners.empty() || t.owners.size() > 16 ||
        t.minimum_probation_ms < 250 || t.minimum_probation_ms > 60000 || t.maximum_deadline_ms < t.minimum_probation_ms + 100 ||
        t.maximum_deadline_ms > 86400000 || t.maximum_health_age_ms < 100 || t.maximum_health_age_ms > 30000 ||
        t.maximum_health_gap_ms < 100 || t.maximum_health_gap_ms > t.maximum_health_age_ms || t.maximum_suspend_ms < 1 || t.maximum_suspend_ms > 1000 ||
        t.current_security_version < t.security_floor || t.fallback_security_version < t.security_floor) { return false; }
    for (const auto& s : t.required_services) { if (!has(t.required_components, s) || !has(t.available_health_services, s)) { return false; } }
    std::set<std::string> seen;
    for (const auto& o : t.owners) {
        if (!id(o.id) || !seen.insert(o.id).second || !id(o.schema_id) || !o.schema || o.schema > 65535 || !o.fallback_write_schema ||
            o.fallback_write_schema > 65535 || !valid(o.fallback_read) || !contains(o.fallback_read, o.fallback_write_schema) || !present(o.generation)) { return false; }
    } return true;
}
}
ReleaseParseResult parse_release_manifest(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > release_manifest_max_bytes) { return {{}, ReleaseParseError::size_limit}; }
    try {
        std::vector<std::set<std::string>> keys; std::size_t events = 0;
        const auto value = Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& token) {
            require(depth <= 16 && ++events <= 8192);
            if (token.is_string()) { require(token.get_ref<const std::string&>().size() <= 4096); }
            if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
            if (event == Json::parse_event_t::key) { require(keys.back().insert(token.get<std::string>()).second); }
            if (event == Json::parse_event_t::object_end) { keys.pop_back(); } return true;
        });
        auto manifest = decode(value); Digest hash{}; unsigned size{};
        if (::EVP_Digest(bytes.data(), bytes.size(), hash.data(), &size, EVP_sha256(), nullptr) != 1 || size != hash.size()) { return {{}, ReleaseParseError::hash_failed}; }
        return {std::shared_ptr<const ReleaseDocument>(new ReleaseDocument(std::move(manifest), hash)), ReleaseParseError::none};
    } catch (const Json::parse_error&) { return {{}, ReleaseParseError::malformed}; }
    catch (const Json::exception&) { return {{}, ReleaseParseError::invalid_manifest}; }
    catch (const std::invalid_argument&) { return {{}, ReleaseParseError::invalid_manifest}; }
}
CompatibilityReport assess_release(const ReleaseDocument& document, const ReleaseTarget& target) {
    using Decision = CompatibilityDecision; using Reason = CompatibilityReason;
    if (!valid(target)) { return {Decision::unknown, {{Reason::invalid_target, "target"}}}; }
    const auto& m = document.manifest(); CompatibilityReport result{Decision::compatible, {}};
    const auto rank = [](Decision x) { return x == Decision::incompatible ? 3 : x == Decision::unknown ? 2 : x == Decision::needs_migration ? 1 : 0; };
    const auto issue = [&](Decision decision, Reason reason, std::string subject) {
        if (rank(decision) > rank(result.decision)) { result.decision = decision; }
        if (result.issues.size() < 16) { result.issues.push_back({reason, std::move(subject)}); }
    };
    if (m.minimum_reader_minor > release_manifest_reader_minor) { issue(Decision::unknown, Reason::reader_version, "manifest"); }
    for (const auto& e : m.required_extensions) { issue(Decision::unknown, Reason::unsupported_extension, e); }
    const auto& a = m.platform; const auto& b = target.platform;
    if (a.compatible != b.compatible || a.abi != b.abi || a.libc != b.libc || a.instruction != b.instruction || a.layout != b.layout ||
        a.bootloader_profile != b.bootloader_profile || a.resource_profile != b.resource_profile ||
        !includes(b.kernel_capabilities, a.kernel_capabilities) || !includes(b.update_capabilities, a.update_capabilities)) {
        issue(Decision::incompatible, Reason::platform, "platform");
    }
    if (!contains(m.hardware_schema, target.hardware_schema) || !includes(target.hardware_capabilities, m.hardware_capabilities)) { issue(Decision::incompatible, Reason::hardware, "hardware"); }
    if (!has(m.allowed_sources, target.current_release)) { issue(Decision::incompatible, Reason::source_release, target.current_release); }
    if (!has(m.allowed_fallbacks, target.fallback_release)) { issue(Decision::incompatible, Reason::fallback_release, target.fallback_release); }
    if (m.security_version < std::max(target.security_floor, target.current_security_version)) { issue(Decision::incompatible, Reason::security_version, "security_version"); }
    if (m.version < target.minimum_version) { issue(Decision::incompatible, Reason::release_version, "release_version"); }
    for (const auto& id_value : target.required_components) {
        if (std::none_of(m.components.begin(), m.components.end(), [&](const auto& c) { return c.id == id_value; })) { issue(Decision::incompatible, Reason::component, id_value); }
    }
    for (const auto& c : m.components) {
        for (const auto& r : c.requires_contracts) {
            const auto provider = std::find_if(m.components.begin(), m.components.end(), [&](const auto& p) { return p.id == r.provider; });
            const auto found = std::find_if(provider->provides.begin(), provider->provides.end(), [&](const auto& p) { return p.id == r.id; });
            bool compatible = found != provider->provides.end() && found->major == r.major;
            if (compatible) {
                auto low = std::max(found->minimum_minor, r.minimum_minor);
                const auto high = std::min(found->maximum_minor, r.maximum_minor);
                for (const auto& feature : r.features) {
                    const auto available = std::find_if(found->features.begin(), found->features.end(), [&](const auto& f) { return f.id == feature; });
                    if (available == found->features.end()) { compatible = false; }
                    else { low = std::max(low, available->minimum_minor); }
                }
                compatible = compatible && low <= high;
            }
            if (!compatible) { issue(Decision::incompatible, Reason::contract, c.id + ":" + r.id); }
        }
    }
    for (const auto& o : m.owners) {
        const auto current = std::find_if(target.owners.begin(), target.owners.end(), [&](const auto& p) { return p.id == o.id; });
        if (current == target.owners.end()) { issue(Decision::unknown, Reason::data_owner, o.id); continue; }
        if (o.schema_id != current->schema_id) { issue(Decision::incompatible, Reason::data_schema, o.id); continue; }
        if (o.rollback == DataRollbackMode::copy_on_write) {
            if (std::find(o.migration_sources.begin(), o.migration_sources.end(), current->schema) != o.migration_sources.end()) { issue(Decision::needs_migration, Reason::migration, o.id); }
            else { issue(Decision::incompatible, Reason::migration, o.id); }
        } else if (!contains(o.read, current->schema) || o.write_schema != current->schema || current->fallback_write_schema != o.write_schema || !contains(current->fallback_read, o.write_schema)) {
            issue(Decision::incompatible, Reason::data_schema, o.id);
        }
    }
    for (const auto& o : target.owners) {
        if (std::none_of(m.owners.begin(), m.owners.end(), [&](const auto& p) { return p.id == o.id; })) { issue(Decision::incompatible, Reason::data_owner, o.id); }
    }
    for (const auto& s : m.required_services) { if (!has(target.available_health_services, s)) { issue(Decision::unknown, Reason::trial_policy, s); } }
    if (!includes(m.required_services, target.required_services) || m.trial.probation_ms < target.minimum_probation_ms || m.trial.deadline_ms > target.maximum_deadline_ms ||
        m.trial.max_age_ms > target.maximum_health_age_ms || m.trial.max_gap_ms > target.maximum_health_gap_ms || m.trial.suspend_ms > target.maximum_suspend_ms ||
        (target.require_time && !m.trial.require_time)) { issue(Decision::incompatible, Reason::trial_policy, "trial"); }
    return result;
}
}
