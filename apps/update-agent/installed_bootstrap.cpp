#include "installed_catalog_detail.hpp"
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
using namespace installed_detail;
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
InstalledSlotSettings installed_slot(const Json& value) {
    exact(value, {"slot", "component_root", "record_root", "retained_stage_root"});
    auto slot = value.at("slot").get<std::string>(); need(deployment_id(slot));
    return {std::move(slot), path(value.at("component_root")), path(value.at("record_root")), path(value.at("retained_stage_root"))};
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
native::StagingLimits retained_limits(const InstalledTrustSettings& settings) {
    return settings.compact_horus ? native::StagingLimits{native::horus_retained_evidence_max_bytes,
        native::horus_retained_evidence_max_bytes + 64 * 1024, 2 * 1024 * 1024} : settings.staging;
}
}
std::optional<InstalledTrustSettings> parse_installed_trust(std::string_view bytes) noexcept {
    try {
        const auto value = document(bytes);
        const auto& version = value.at("format_version");
        need(value.at("format") == "sbk.edge.installed-trust" && version.is_number_integer() &&
            (version == 1 || version == 2 || version == 3));
        if (version == 1) {
            exact(value, {"format", "format_version", "revision", "verifier", "platform", "candidate_stage", "current", "fallback", "limits"});
        } else {
            exact(value, {"format", "format_version", "revision", "verifier", "platform", "candidate_stage", "slots", "limits"});
        }
        InstalledTrustSettings out; out.revision = decimal(value.at("revision")); need(out.revision > 0);
        out.compact_horus = version == 3;
        const auto& verifier = value.at("verifier"); exact(verifier, {"reader", "sandbox", "unsquashfs", "keyring", "library_directory"});
        out.verifier = {verifier_file(verifier.at("reader")), verifier_file(verifier.at("sandbox")), verifier_file(verifier.at("unsquashfs")),
            verifier_file(verifier.at("keyring")), path(verifier.at("library_directory"), true), 30000};
        need(out.verifier.library_directory.string().find(':') == std::string::npos);
        out.platform = location(value.at("platform")); out.candidate_stage = path(value.at("candidate_stage"));
        if (version == 1) {
            out.current = archive(value.at("current"), InstallationRole::current);
            out.fallback = archive(value.at("fallback"), InstallationRole::fallback);
            need(out.candidate_stage != out.current.stage_root && out.candidate_stage != out.fallback.stage_root &&
                out.current.stage_root != out.fallback.stage_root && out.current.files.record.root != out.fallback.files.record.root);
        } else {
            const auto& slots = value.at("slots"); need(slots.is_array() && slots.size() == 2);
            out.slots = std::array{installed_slot(slots[0]), installed_slot(slots[1])};
            const auto& [a, b] = *out.slots;
            need(a.slot != b.slot && a.component_root != b.component_root && a.retained_stage_root != b.retained_stage_root);
            for (const auto& slot : *out.slots) {
                need(slot.record_root != a.component_root && slot.record_root != b.component_root &&
                    slot.retained_stage_root != a.component_root && slot.retained_stage_root != b.component_root &&
                    slot.retained_stage_root != a.record_root && slot.retained_stage_root != b.record_root &&
                    slot.retained_stage_root != out.candidate_stage && slot.record_root != out.candidate_stage &&
                    slot.component_root != out.candidate_stage);
            }
        }
        const auto& limits = value.at("limits");
        exact(limits, {"artifact_bytes", "stage_quota_bytes", "reserve_free_bytes", "component_bytes", "total_component_bytes", "prepare_timeout_ms"});
        constexpr std::uint64_t gibibyte = 1024ULL * 1024U * 1024U;
        out.staging = {decimal(limits.at("artifact_bytes")), decimal(limits.at("stage_quota_bytes")), decimal(limits.at("reserve_free_bytes"))};
        if (out.compact_horus) {
            need(out.staging.maximum_artifact_bytes == 50 * 1024 * 1024 && out.staging.quota_bytes == 51 * 1024 * 1024 &&
                out.staging.reserve_free_bytes == 8 * 1024 * 1024);
        }
        need(native::valid_staging_limits(out.staging));
        const auto component = decimal(limits.at("component_bytes")), total = decimal(limits.at("total_component_bytes"));
        need(component > 0 && component <= gibibyte && total >= component && total <= 4 * gibibyte);
        out.maximum_component_bytes = component;
        out.maximum_total_component_bytes = total;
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
std::optional<InstalledSlotPaths> installed_slot_paths(const InstalledTrustSettings& trust,
        const storage::ConfigInstalledSlot& expected) noexcept {
    try {
        need(trust.slots.has_value() && deployment_id(expected.slot));
        const auto slot = std::ranges::find(*trust.slots, expected.slot, &InstalledSlotSettings::slot);
        need(slot != trust.slots->end());
        const auto manifest = decode<Digest>(expected.release_sha256);
        InstalledSlotLineage lineage{expected.generation, {}, {}};
        if (expected.generation == 0) {
            need(!expected.operation_id && !expected.job_id);
        } else {
            need(expected.operation_id && expected.job_id);
            lineage.install_operation = decode<Identity>(*expected.operation_id);
            lineage.job = decode<Identity>(*expected.job_id);
        }
        const auto leaf = expected.slot + "-g" + std::to_string(expected.generation) + "-" + expected.release_sha256;
        return InstalledSlotPaths{slot->retained_stage_root / leaf, {slot->record_root, leaf + ".json", 0},
            {slot->component_root, expected.slot, manifest, std::move(lineage)}};
    } catch (...) { return {}; }
}
std::optional<InstalledArchiveSettings> resolve_installed_slot_archive(const InstalledBootstrap& bootstrap,
        const storage::ConfigInstalledSlot& expected, InstallationRole role, const UpdateWindow& window) noexcept {
    try {
        bootstrap_live(bootstrap, window);
        auto paths = installed_slot_paths(bootstrap.settings(), expected); need(paths.has_value());
        const auto input = native::read_pinned_configuration(paths->record, window); need(input.configuration != nullptr);
        const auto parsed = parse_installed_reference(input.configuration->bytes()); need(parsed.document != nullptr);
        const auto& ref = parsed.document->reference();
        const auto& trust = bootstrap.settings();
        need(ref.installed_slot && ref.slot == paths->binding.slot && ref.manifest == paths->binding.manifest &&
            ref.installed_slot->lineage == paths->binding.lineage && ref.installed_slot->bundle_bytes <= trust.staging.maximum_artifact_bytes);
        paths->binding.record_sha256 = parsed.document->sha256();
        InstalledArchiveSettings out{std::move(paths->stage_root), {ref.installed_slot->archive_job, ref.bundle, ref.installed_slot->bundle_bytes},
            {std::move(paths->record), role, trust.maximum_component_bytes, trust.maximum_total_component_bytes,
                trust.prepare_timeout_ms, std::move(paths->binding)}};
        need(input.configuration->check(window) == native::ReleaseFilesError::none);
        bootstrap_live(bootstrap, window);
        return out;
    } catch (...) { return {}; }
}
bool RetainedSlotArchive::check(const UpdateWindow& window) const {
    return window.live() && owner_->check_root().ok() && artifact_->check(window) == native::StagingError::none;
}
native::ReleaseVerifyResult verify_retained_slot_archive(const InstalledTrustSettings& settings,
    const std::filesystem::path& path, const native::ArtifactIdentity& expected, const UpdateWindow& window,
    native::StagingAccess access) {
    using Error = native::ReleaseVerifyError;
    if (!expected.bytes || expected.bytes > settings.staging.maximum_artifact_bytes || path == settings.candidate_stage) {
        return {Error::invalid_policy, {}, 0};
    }
    auto archive = native::open_artifact_staging(path, retained_limits(settings), {},
        settings.compact_horus ? native::StagingAccess::retained_reader : access);
    if (!archive.store) { return {Error::staging_changed, {}, 0}; }
    auto artifact = settings.compact_horus ? archive.store->acquire_retained_record(expected.job, window)
                                           : archive.store->acquire(expected, window);
    if (!artifact.artifact) { return {Error::staging_changed, {}, 0}; }
    const native::LinuxReleaseVerifier verifier(settings.verifier);
    if (!settings.compact_horus) { return verifier.verify(std::move(artifact.artifact), window); }
    auto result = verifier.verify_horus_evidence(std::move(artifact.artifact), expected, window);
    if (!result.release) { return result; }
    // Capture the short-lived local policy after the sandbox completes CMS
    // verification so a slow reader does not age the deployment proof.
    const auto policy = native::load_platform_deployment(settings.platform, window);
    if (!policy.platform) { return {Error::invalid_policy, {}, 0}; }
    const auto& requirements = policy.platform->document().settings();
    const auto& manifest = result.release->document().manifest();
    if (!declarations_match(manifest.platform, requirements.requirements) || manifest.security_version < requirements.security_floor) {
        return {Error::metadata_mismatch, {}, 0};
    }
    if (const auto error = policy.platform->check(window); error != native::ReleaseFilesError::none) {
        return {error == native::ReleaseFilesError::window_closed ? Error::window_closed : Error::input_changed, {}, 0};
    }
    return result;
}

RetainedSlotArchiveResult retain_signed_slot_archive(const InstalledBootstrap& bootstrap,
    const storage::ConfigInstalledSlot& target, const native::SignatureVerifiedRelease& candidate,
    const UpdateWindow& window) noexcept {
    using Error = native::StagingError;
    try {
        const auto& identity = candidate.bundle_identity();
        const auto& settings = bootstrap.settings();
        const auto paths = installed_slot_paths(settings, target);
        if (!paths || candidate.retained_horus_evidence() || !target.generation || paths->binding.lineage.job != identity.job ||
            paths->binding.manifest != candidate.document().sha256() || !window.live() ||
            bootstrap.check(window) != native::ReleaseFilesError::none ||
            candidate.check(window) != native::ReleaseVerifyError::none) { return {Error::invalid_input, {}}; }
        auto parent = native::open_existing_durable_files(paths->stage_root.parent_path());
        if (!parent.ok()) { return {Error::unsafe, {}}; }
        const auto leaf = paths->stage_root.filename().string();
        const auto entries = parent.files->list("", retained_installed_archives_per_slot + 1);
        if (!entries.ok()) { return {Error::limit, {}}; }
        const auto present = std::ranges::find(entries.entries, leaf, &platform::FileEntry::name) != entries.entries.end();
        if (!present && entries.entries.size() > retained_installed_archives_per_slot) { return {Error::limit, {}}; }
        auto child = parent.files->open_root(leaf, present ? platform::FileRootMode::existing : platform::FileRootMode::create);
        if (!child.ok() || !parent.files->sync_directory("").ok()) { return {Error::io, {}}; }
        child.files.reset();
        auto archive = native::open_artifact_staging(paths->stage_root, retained_limits(settings));
        if (!archive.store) { return {archive.error, {}}; }
        const auto evidence = settings.compact_horus ? candidate.make_horus_evidence(window) : std::nullopt;
        if (settings.compact_horus && !evidence) { return {Error::unsafe, {}}; }
        const auto stored = evidence ? native::ArtifactIdentity{identity.job, hash(*evidence), evidence->size()} : identity;
        auto result = archive.store->acquire(stored, window);
        if (result.error == Error::missing) {
            if (const auto recovery = archive.store->recover(window); recovery != Error::none) { return {recovery, {}}; }
            if (evidence) {
                result = archive.store->import_stream(stored, window, [&](const auto& write) {
                    return write(std::span<const char>(*evidence));
                });
            } else {
                result = archive.store->import_file(candidate.artifact()->borrow_native_fd(), identity, window);
            }
        }
        if (!result.artifact) { return {result.error, {}}; }
        if (result.artifact->check(window) != Error::none || !parent.files->check_root().ok() ||
            bootstrap.check(window) != native::ReleaseFilesError::none ||
            candidate.check(window) != native::ReleaseVerifyError::none) { return {Error::unsafe, {}}; }
        return {Error::none, std::unique_ptr<const RetainedSlotArchive>(new RetainedSlotArchive(std::move(parent.files), std::move(result.artifact)))};
    } catch (...) {
        return {Error::io, {}};
    }
}
}  // namespace sbk::edge::update::development
