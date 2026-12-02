#include <sbk_edge/update/development/installed_catalog.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <initializer_list>
#include <limits>
#include <set>
#include <stdexcept>

namespace sbk::edge::update::development {
namespace {
using Json = nlohmann::json;
namespace native = platform::linux;
struct Fault {
    InstalledCatalogError error; int detail{};
    native::ReleaseFilesError source_native_error{native::ReleaseFilesError::none};
    std::string_view source_stage{};
};
void need(bool value, InstalledCatalogError error = InstalledCatalogError::bootstrap, int detail = 0) {
    if (!value) { throw Fault{error, detail}; }
}
void exact(const Json& value, std::initializer_list<const char*> keys) {
    need(value.is_object() && value.size() == keys.size()); for (const auto* key : keys) { need(value.contains(key)); }
}
std::uint64_t decimal(const Json& value) {
    need(value.is_string()); const auto& text = value.get_ref<const std::string&>(); need(!text.empty() && text.size() <= 20);
    std::uint64_t result{}; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
    need(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::to_string(result) == text); return result;
}
template<class Bytes> Bytes decode(std::string_view text) {
    Bytes result{}; need(text.size() == result.size() * 2);
    const auto digit = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') { return static_cast<unsigned>(c - '0'); }
        need(c >= 'a' && c <= 'f'); return static_cast<unsigned>(c - 'a' + 10);
    };
    for (std::size_t i = 0; i < result.size(); ++i) { result[i] = static_cast<std::uint8_t>(digit(text[i * 2]) * 16U + digit(text[i * 2 + 1])); }
    need(std::any_of(result.begin(), result.end(), [](auto value) { return value != 0; })); return result;
}
std::filesystem::path path(const Json& value, bool allow_empty = false) {
    need(value.is_string()); const auto& text = value.get_ref<const std::string&>();
    if (text.empty() && allow_empty) { return {}; }
    const std::filesystem::path result(text);
    need(!text.empty() && text.size() <= 1024 && text.find('\0') == text.npos && result.is_absolute() && result.lexically_normal() == result); return result;
}
native::ProtectedFileLocation location(const Json& value) {
    exact(value, {"root", "path"}); const auto relative = value.at("path").get<std::string>(); need(deployment_relative_path(relative));
    return {path(value.at("root")), relative, 0};
}
native::VerifierFile verifier_file(const Json& value) {
    exact(value, {"path", "sha256"}); return {path(value.at("path")), decode<Digest>(value.at("sha256").get<std::string>())};
}
native::ArtifactIdentity artifact(const Json& value) {
    exact(value, {"job", "sha256", "bytes"}); const auto bytes = decimal(value.at("bytes")); need(bytes > 0);
    return {decode<Identity>(value.at("job").get<std::string>()), decode<Digest>(value.at("sha256").get<std::string>()), bytes};
}
InstalledArchiveSettings archive(const Json& value, InstallationRole role) {
    exact(value, {"stage_root", "artifact", "files"}); InstalledArchiveSettings out;
    out.stage_root = path(value.at("stage_root")); out.identity = artifact(value.at("artifact"));
    out.files.record = location(value.at("files")); out.files.expected_role = role; return out;
}
Digest hash(std::string_view bytes) {
    const auto digest = config::OpenSslProfileHasher{}.digest(bytes); need(digest.has_value()); return decode<Digest>(*digest);
}
Json document(std::string_view bytes) {
    need(!bytes.empty() && bytes.size() <= 16U * 1024U); std::vector<std::set<std::string>> keys; unsigned events{};
    return Json::parse(bytes, [&](int depth, Json::parse_event_t event, Json& value) {
        need(depth <= 12 && ++events <= 4096);
        if (event == Json::parse_event_t::object_start) { keys.emplace_back(); }
        if (event == Json::parse_event_t::key) { need(!keys.empty() && keys.back().insert(value.get<std::string>()).second); }
        if (event == Json::parse_event_t::object_end) { keys.pop_back(); } return true;
    });
}
void bootstrap_live(const InstalledBootstrap& bootstrap, const UpdateWindow& window) {
    const auto error = bootstrap.check(window); need(error == native::ReleaseFilesError::none, InstalledCatalogError::bootstrap, static_cast<int>(error));
}
bool has(std::span<const std::string> values, std::string_view value) { return std::find(values.begin(), values.end(), value) != values.end(); }
bool declarations_match(const PlatformRequirements& a, const PlatformRequirements& b) {
    return a.compatible == b.compatible && a.abi == b.abi && a.libc == b.libc && a.instruction == b.instruction && a.layout == b.layout &&
        a.bootloader_profile == b.bootloader_profile && a.resource_profile == b.resource_profile &&
        std::is_permutation(a.kernel_capabilities.begin(), a.kernel_capabilities.end(), b.kernel_capabilities.begin(), b.kernel_capabilities.end()) &&
        std::is_permutation(a.update_capabilities.begin(), a.update_capabilities.end(), b.update_capabilities.begin(), b.update_capabilities.end());
}
}
std::optional<InstalledTrustSettings> parse_installed_trust(std::string_view bytes) noexcept {
    try {
        const auto value = document(bytes);
        exact(value, {"format", "format_version", "revision", "verifier", "platform", "candidate_stage", "current", "fallback", "limits"});
        need(value.at("format") == "sbk.edge.installed-trust" && value.at("format_version").is_number_integer() && value.at("format_version") == 1);
        InstalledTrustSettings out; out.revision = decimal(value.at("revision")); need(out.revision > 0);
        const auto& verifier = value.at("verifier"); exact(verifier, {"reader", "sandbox", "unsquashfs", "keyring", "library_directory"});
        out.verifier = {verifier_file(verifier.at("reader")), verifier_file(verifier.at("sandbox")), verifier_file(verifier.at("unsquashfs")),
            verifier_file(verifier.at("keyring")), path(verifier.at("library_directory"), true), 30000};
        need(out.verifier.library_directory.string().find(':') == std::string::npos);
        out.platform = location(value.at("platform")); out.candidate_stage = path(value.at("candidate_stage"));
        out.current = archive(value.at("current"), InstallationRole::current); out.fallback = archive(value.at("fallback"), InstallationRole::fallback);
        need(out.candidate_stage != out.current.stage_root && out.candidate_stage != out.fallback.stage_root &&
            out.current.stage_root != out.fallback.stage_root && out.current.files.record.root != out.fallback.files.record.root);
        const auto& limits = value.at("limits");
        exact(limits, {"artifact_bytes", "stage_quota_bytes", "reserve_free_bytes", "component_bytes", "total_component_bytes", "prepare_timeout_ms"});
        constexpr std::uint64_t gibibyte = 1024ULL * 1024U * 1024U;
        out.staging = {decimal(limits.at("artifact_bytes")), decimal(limits.at("stage_quota_bytes")), decimal(limits.at("reserve_free_bytes"))};
        need(native::valid_staging_limits(out.staging));
        const auto component = decimal(limits.at("component_bytes")), total = decimal(limits.at("total_component_bytes"));
        need(component > 0 && component <= gibibyte && total >= component && total <= 4 * gibibyte);
        need(limits.at("prepare_timeout_ms").is_number_integer() && limits.at("prepare_timeout_ms") > 0 && limits.at("prepare_timeout_ms") <= 30000);
        out.prepare_timeout_ms = limits.at("prepare_timeout_ms").get<std::int64_t>(); out.verifier.maximum_wall_ms = out.prepare_timeout_ms;
        for (auto* installed : {&out.current, &out.fallback}) {
            need(installed->identity.bytes <= out.staging.maximum_artifact_bytes);
            installed->files.maximum_component_bytes = component; installed->files.maximum_total_bytes = total; installed->files.maximum_wall_ms = out.prepare_timeout_ms;
        }
        return out;
    } catch (...) { return {}; }
}
std::optional<platform::linux::ArtifactIdentity> parse_installed_request(std::string_view text) noexcept {
    try {
        constexpr std::string_view prefix = "installed-catalog ";
        need(text.starts_with(prefix) && text.size() <= 160); text.remove_prefix(prefix.size());
        const auto job_end = text.find(' '); need(job_end != text.npos); const auto job = text.substr(0, job_end); text.remove_prefix(job_end + 1);
        const auto digest_end = text.find(' '); need(digest_end != text.npos); const auto digest = text.substr(0, digest_end); text.remove_prefix(digest_end + 1);
        need(!text.empty() && text.find(' ') == text.npos);
        std::uint64_t count{}; const auto parsed = std::from_chars(text.data(), text.data() + text.size(), count);
        need(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && count > 0 && std::to_string(count) == text);
        return native::ArtifactIdentity{decode<Identity>(job), decode<Digest>(digest), count};
    } catch (...) { return {}; }
}
InstalledBootstrapResult load_installed_bootstrap(const std::filesystem::path& file, const UpdateWindow& window) noexcept {
    try {
        need(file.is_absolute() && file.lexically_normal() == file && !file.filename().empty());
        auto loaded = native::read_pinned_configuration({file.parent_path(), file.filename().string(), 0}, window);
        need(loaded.configuration != nullptr);
        auto settings = parse_installed_trust(loaded.configuration->bytes()); need(settings.has_value());
        const auto digest = hash(loaded.configuration->bytes());
        auto bootstrap = std::shared_ptr<const InstalledBootstrap>(new InstalledBootstrap(std::move(*settings), digest, std::move(loaded.configuration)));
        need(bootstrap->check(window) == native::ReleaseFilesError::none); return {InstalledCatalogError::none, std::move(bootstrap)};
    } catch (const std::bad_alloc&) { return {InstalledCatalogError::capacity, {}}; } catch (...) { return {InstalledCatalogError::bootstrap, {}}; }
}
class InstalledCatalog::Impl {
public:
    Impl(std::shared_ptr<const InstalledBootstrap> policy, StorageSourceCollector& collector) : bootstrap(std::move(policy)), source(collector) {
        if (!bootstrap) { throw std::invalid_argument("installed_bootstrap"); }
        const auto& settings = bootstrap->settings();
        const auto open = [&](const std::filesystem::path& root) {
            auto result = native::open_artifact_staging(root, settings.staging);
            if (!result.store) { throw std::invalid_argument("installed_stage"); } return std::move(result.store);
        };
        candidate = open(settings.candidate_stage); current = open(settings.current.stage_root); fallback = open(settings.fallback.stage_root);
    }
    InstalledCatalogResult assess(const native::ArtifactIdentity& expected, const UpdateWindow& operation) {
        const auto& settings = bootstrap->settings();
        need(operation.live() && operation.deadline_ms - operation.issued.monotonic_ms <= settings.prepare_timeout_ms, InstalledCatalogError::expired);
        bootstrap_live(*bootstrap, operation);
        auto candidate_artifact = candidate->acquire(expected, operation);
        need(candidate_artifact.artifact != nullptr, InstalledCatalogError::staging, static_cast<int>(candidate_artifact.error));
        const auto acquire = [&](native::ArtifactStaging& store, const native::ArtifactIdentity& identity) {
            auto value = store.acquire(identity, operation); need(value.artifact != nullptr, InstalledCatalogError::staging, static_cast<int>(value.error)); return value.artifact;
        };
        current_pin = acquire(*current, settings.current.identity); fallback_pin = acquire(*fallback, settings.fallback.identity);
        const native::LinuxReleaseVerifier verifier(settings.verifier);
        const auto verify = [&](std::shared_ptr<const native::StagedArtifact> artifact) {
            auto value = verifier.verify(std::move(artifact), operation);
            need(value.release != nullptr, InstalledCatalogError::signature, static_cast<int>(value.error)); return value.release;
        };
        auto signed_candidate = verify(candidate_artifact.artifact), signed_current = verify(current_pin), signed_fallback = verify(fallback_pin);
        bootstrap_live(*bootstrap, operation);
        auto pair = native::verify_installed_pair(settings.current.files, std::move(signed_current), settings.fallback.files, std::move(signed_fallback), operation);
        need(pair.pair != nullptr, InstalledCatalogError::files, static_cast<int>(pair.error));
        const auto now = operation.sample(); need(now.has_value(), InstalledCatalogError::expired);
        const UpdateWindow capture{operation.clock, *now, std::min(operation.deadline_ms, now->monotonic_ms + 500), operation.suspend_ms, operation.stop};
        auto platform = native::load_platform_deployment(settings.platform, capture);
        need(platform.platform != nullptr, InstalledCatalogError::bootstrap, static_cast<int>(platform.error));
        auto actual = source.capture_current(capture);
        if (!actual.capture) { throw Fault{InstalledCatalogError::source, static_cast<int>(actual.error), actual.native_error, actual.stage}; }
        need(actual.capture->system && actual.capture->supervisor && actual.capture->persisted_startup, InstalledCatalogError::source);
        const auto update_state = std::find_if(actual.capture->facts.owners.begin(), actual.capture->facts.owners.end(), [](const auto& owner) { return owner.owner == "update.state"; });
        need(update_state != actual.capture->facts.owners.end(), InstalledCatalogError::source);
        update_state->formats.push_back({"sbk.edge.staged-artifact", native::staged_artifact_metadata_version});
        const auto matched = actual.capture->supervisor->match_current(pair.pair->current(), capture);
        need(matched == native::ReleaseFilesError::none, InstalledCatalogError::context, static_cast<int>(matched));
        auto requirements = actual.capture->facts.startup;
        requirements.push_back({"update-agent", "sbk.update-platform", 1}); requirements.push_back({"update-agent", "sbk.edge.installed-trust", 1});
        auto readers = native::assess_installed_storage(*platform.platform, *pair.pair, *signed_candidate, actual.capture->facts.owners, requirements, capture);
        need(readers.readers.has_value(), InstalledCatalogError::files, static_cast<int>(readers.error));
        const auto& facts = actual.capture->system->facts(); const auto& policy = platform.platform->document().settings();
        const auto& proposed = signed_candidate->document().manifest(); const auto& running = pair.pair->current().release()->document().manifest();
        const auto& previous = pair.pair->fallback().release()->document().manifest();
        InstalledAssessment result{bootstrap, std::move(signed_candidate), std::move(pair.pair), std::move(platform.platform), std::move(*actual.capture), std::move(*readers.readers)};
        result.startup = std::move(requirements);
        result.abi_matches = !facts.abi.empty(); result.libc_matches = !facts.libc.empty(); result.platform_declarations_match = true; result.required_components_present = true;
        for (const auto* release : {&proposed, &running, &previous}) {
            result.abi_matches = result.abi_matches && release->platform.abi == facts.abi;
            result.libc_matches = result.libc_matches && release->platform.libc == facts.libc;
            result.platform_declarations_match = result.platform_declarations_match && declarations_match(release->platform, policy.requirements);
            for (const auto& component : policy.components) {
                result.required_components_present = result.required_components_present && std::any_of(release->components.begin(), release->components.end(), [&](const auto& item) { return item.id == component; });
            }
            for (const auto& service : policy.health_services) { result.required_components_present = result.required_components_present && has(release->required_services, service); }
        }
        result.memory_meets_minimum = facts.memory.total_kib >= policy.minimum_memtotal_kib;
        result.source_release_allowed = has(proposed.allowed_sources, running.release_id); result.fallback_release_allowed = has(proposed.allowed_fallbacks, previous.release_id);
        result.security_policy_met = proposed.security_version >= std::max({policy.security_floor, running.security_version, previous.security_version}) &&
            running.security_version >= policy.security_floor && previous.security_version >= policy.security_floor;
        bootstrap_live(*bootstrap, capture);
        need(result.installed->check(capture) == native::ReleaseFilesError::none && result.candidate->check(capture) == native::ReleaseVerifyError::none &&
            result.platform->check(capture) == native::ReleaseFilesError::none && result.source.supervisor->check(capture) == native::ReleaseFilesError::none &&
            result.source.persisted_startup->check(capture) == native::ReleaseFilesError::none, InstalledCatalogError::expired);
        result.valid_until_ms = std::min({capture.deadline_ms, result.installed->valid_until_ms(), result.source.valid_until_ms});
        const auto completed = capture.sample(); need(completed && completed->monotonic_ms < result.valid_until_ms, InstalledCatalogError::expired);
        return {InstalledCatalogError::none, std::move(result)};
    }
    std::shared_ptr<const InstalledBootstrap> bootstrap;
    StorageSourceCollector& source;
    std::unique_ptr<native::ArtifactStaging> candidate, current, fallback;
    std::shared_ptr<const native::StagedArtifact> current_pin, fallback_pin;
};
InstalledCatalog::InstalledCatalog(std::shared_ptr<const InstalledBootstrap> bootstrap, StorageSourceCollector& source)
    : impl_(std::make_unique<Impl>(std::move(bootstrap), source)) {}
InstalledCatalog::~InstalledCatalog() = default;
InstalledCatalogResult InstalledCatalog::assess(const native::ArtifactIdentity& expected, const UpdateWindow& operation) noexcept {
    try { return impl_->assess(expected, operation); }
    catch (const Fault& fault) { return {fault.error, {}, fault.detail, fault.source_native_error, fault.source_stage}; }
    catch (const std::bad_alloc&) { return {InstalledCatalogError::capacity, {}}; } catch (...) { return {InstalledCatalogError::io, {}}; }
}
}  // namespace sbk::edge::update::development
