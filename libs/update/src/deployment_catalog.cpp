#include <sbk_edge/update/deployment_catalog.hpp>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <charconv>
#include <limits>
#include <set>
#include <stdexcept>

namespace sbk::edge::update {
bool deployment_id(std::string_view value) noexcept {
    const auto alpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !value.empty() && value.size() <= 64 && alpha(value.front()) && std::all_of(value.begin(), value.end(), [&](char c) {
        return alpha(c) || c == '.' || c == '-' || c == '_';
    });
}
namespace {
using Json = nlohmann::json;
struct Fault { DeploymentParseError error{DeploymentParseError::invalid_document}; };
void need(bool value) { if (!value) { throw Fault{}; } }
Json parse(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > deployment_document_max_bytes) { throw Fault{DeploymentParseError::size_limit}; }
    need(bytes.find('\0') == bytes.npos);
    std::size_t events = 0; std::vector<std::set<std::string>> keys;
    return Json::parse(bytes.begin(), bytes.end(), [&](int depth, Json::parse_event_t event, Json& value) {
        need(depth <= 12 && ++events <= 4096);
        if (value.is_string()) { need(value.get_ref<const std::string&>().size() <= 1024); }
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { need(!keys.empty() && keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); }
        return true;
    });
}
void exact(const Json& value, std::initializer_list<std::string_view> fields) {
    need(value.is_object() && value.size() == fields.size());
    for (auto field : fields) { need(value.contains(std::string(field))); }
}
std::string text(const Json& value) { need(value.is_string()); return value.get<std::string>(); }
std::string token(const Json& value) { auto result = text(value); need(deployment_id(result)); return result; }
std::uint32_t number(const Json& value) {
    need(value.is_number_unsigned() && value <= std::numeric_limits<std::uint32_t>::max()); return value.get<std::uint32_t>();
}
std::uint64_t decimal(const Json& value) {
    const auto bytes = text(value); need(!bytes.empty() && bytes.size() <= 20 && (bytes.size() == 1 || bytes.front() != '0'));
    std::uint64_t result{}; const auto parsed = std::from_chars(bytes.data(), bytes.data() + bytes.size(), result);
    need(bytes.front() >= '0' && bytes.front() <= '9' && parsed.ec == std::errc{} && parsed.ptr == bytes.data() + bytes.size());
    return result;
}
std::uint64_t revision(const Json& value) {
    const auto result = decimal(value); need(result > 0); return result;
}
template<class Bytes> Bytes hex_value(const Json& value) {
    Bytes result{};
    const auto bytes = text(value); need(bytes.size() == result.size() * 2 && bytes.find_first_not_of('0') != bytes.npos);
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        if (c >= 'a' && c <= 'f') { return static_cast<unsigned>(c - 'a' + 10); } throw Fault{};
    };
    for (std::size_t i = 0; i < result.size(); ++i) { result[i] = static_cast<std::uint8_t>((digit(bytes[2*i]) << 4U) | digit(bytes[2*i+1])); }
    return result;
}
Digest digest(const Json& value) { return hex_value<Digest>(value); }
InstalledSlotArchive installed_slot_archive(const Json& value) {
    const auto generation = decimal(value.at("install_generation"));
    const auto& operation = value.at("install_operation_id");
    const auto& job = value.at("job_id");
    InstalledSlotLineage lineage{generation, {}, {}};
    if (generation == 0) {
        need(operation.is_null() && job.is_null());
    } else {
        lineage.install_operation = hex_value<Identity>(operation);
        lineage.job = hex_value<Identity>(job);
    }
    return {std::move(lineage), hex_value<Identity>(value.at("archive_job")), revision(value.at("bundle_bytes"))};
}
Digest hash(std::string_view bytes) {
    Digest result{}; unsigned size{};
    if (::EVP_Digest(bytes.data(), bytes.size(), result.data(), &size, EVP_sha256(), nullptr) != 1 || size != result.size()) {
        throw Fault{DeploymentParseError::hash_failed};
    }
    return result;
}
std::vector<std::string> ids(const Json& value, std::size_t maximum, bool required = true) {
    need(value.is_array() && value.size() <= maximum && (!required || !value.empty()));
    std::vector<std::string> result; std::set<std::string> seen;
    for (const auto& item : value) { auto item_id = token(item); need(seen.insert(item_id).second); result.push_back(std::move(item_id)); }
    std::sort(result.begin(), result.end()); return result;
}
void format(const Json& value, std::string_view expected) {
    need(text(value.at("format")) == expected && number(value.at("format_version")) == 1);
}
}
bool deployment_relative_path(std::string_view value) noexcept {
    if (value.empty() || value.size() > 1024 || value.front() == '/' || value.back() == '/' || value.find('\0') != value.npos) { return false; }
    while (!value.empty()) {
        const auto slash = value.find('/'); const auto part = value.substr(0, slash);
        if (part.empty() || part == "." || part == ".." || part.size() > 255 || !std::all_of(part.begin(), part.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '+';
        })) { return false; }
        if (slash == value.npos) { break; } value.remove_prefix(slash + 1);
    }
    return true;
}
DeploymentParseResult<PlatformDeploymentDocument> parse_platform_deployment(std::string_view bytes) noexcept {
    try {
        const auto j = parse(bytes);
        exact(j, {"format", "format_version", "revision", "platform", "security_floor", "minimum_memtotal_kib", "required_components", "required_data_owners", "required_health_services"});
        format(j, "sbk.edge.update-platform");
        const auto& p = j.at("platform");
        exact(p, {"compatible", "abi", "libc", "instruction", "bootloader_profile", "resource_profile", "layout_sha256", "kernel_capabilities", "update_capabilities"});
        PlatformDeployment result{revision(j.at("revision")), {token(p.at("compatible")), token(p.at("abi")), token(p.at("libc")),
            token(p.at("instruction")), token(p.at("bootloader_profile")), token(p.at("resource_profile")), digest(p.at("layout_sha256")),
            ids(p.at("kernel_capabilities"), 32, false), ids(p.at("update_capabilities"), 32, false)}, number(j.at("security_floor")),
            number(j.at("minimum_memtotal_kib")), ids(j.at("required_components"), 32), ids(j.at("required_data_owners"), 16), ids(j.at("required_health_services"), 32)};
        need(result.minimum_memtotal_kib >= 16U * 1024U && result.minimum_memtotal_kib <= 64U * 1024U * 1024U);
        for (const auto& service : result.health_services) { need(std::find(result.components.begin(), result.components.end(), service) != result.components.end()); }
        return {std::shared_ptr<const PlatformDeploymentDocument>(new PlatformDeploymentDocument(std::move(result), hash(bytes))), DeploymentParseError::none};
    } catch (const Fault& fault) { return {{}, fault.error}; }
      catch (const std::bad_alloc&) { return {{}, DeploymentParseError::capacity}; }
      catch (const Json::exception&) { return {{}, DeploymentParseError::malformed}; }
      catch (...) { return {{}, DeploymentParseError::invalid_document}; }
}
DeploymentParseResult<InstalledReferenceDocument> parse_installed_reference(std::string_view bytes) noexcept {
    try {
        const auto j = parse(bytes);
        need(text(j.at("format")) == "sbk.edge.installed-release");
        const auto version = number(j.at("format_version"));
        InstalledReleaseReference result;
        if (version == 1) {
            exact(j, {"format", "format_version", "revision", "role", "slot", "release_id", "manifest_sha256", "bundle_sha256", "components"});
            const auto role = text(j.at("role")); need(role == "current" || role == "fallback");
            result.role = role == "current" ? InstallationRole::current : InstallationRole::fallback;
        } else {
            need(version == 2);
            exact(j, {"format", "format_version", "revision", "slot", "release_id", "manifest_sha256", "bundle_sha256", "components",
                "install_generation", "install_operation_id", "job_id", "archive_job", "bundle_bytes"});
            result.installed_slot = installed_slot_archive(j);
        }
        result.revision = revision(j.at("revision"));
        result.slot = token(j.at("slot")); result.release_id = token(j.at("release_id"));
        result.manifest = digest(j.at("manifest_sha256")); result.bundle = digest(j.at("bundle_sha256"));
        const auto& components = j.at("components"); need(components.is_array() && !components.empty() && components.size() <= 32);
        std::set<std::string> seen, paths;
        for (const auto& item : components) {
            exact(item, {"id", "path"}); auto component = token(item.at("id")); auto path = text(item.at("path"));
            need(deployment_relative_path(path) && seen.insert(component).second && paths.insert(path).second);
            result.files.push_back({std::move(component), std::move(path)});
        }
        std::sort(result.files.begin(), result.files.end(), [](const auto& a, const auto& b) { return a.component < b.component; });
        return {std::shared_ptr<const InstalledReferenceDocument>(new InstalledReferenceDocument(std::move(result), hash(bytes))), DeploymentParseError::none};
    } catch (const Fault& fault) { return {{}, fault.error}; }
      catch (const std::bad_alloc&) { return {{}, DeploymentParseError::capacity}; }
      catch (const Json::exception&) { return {{}, DeploymentParseError::malformed}; }
      catch (...) { return {{}, DeploymentParseError::invalid_document}; }
}
}  // namespace sbk::edge::update
