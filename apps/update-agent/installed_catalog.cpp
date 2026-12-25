#include <sbk_edge/update/development/installed_catalog.hpp>
#include "installed_catalog_detail.hpp"

#include <stdexcept>

namespace sbk::edge::update::development {
using namespace installed_detail;

class InstalledCatalog::Impl {
public:
    Impl(std::shared_ptr<const InstalledBootstrap> policy, StorageSourceCollector& collector) : bootstrap(std::move(policy)), source(collector) {
        if (!bootstrap) { throw std::invalid_argument("installed_bootstrap"); }
        const auto& settings = bootstrap->settings();
        if (settings.slots) { throw std::invalid_argument("installed_slot_context_required"); }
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
