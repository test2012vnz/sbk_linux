#include <sbk_edge/manager/time_policy_store.hpp>
#include <sbk_edge/config/hardware_loader.hpp>
#include <sbk_edge/storage/config_reset.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <stdexcept>

namespace {
using namespace sbk::edge;
using namespace manager;
using namespace storage;
using namespace file_test;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr std::string_view binding_file = "bindings/time-policy-v1.json";
std::string policy(int stable = 500, bool fixture = false) {
    return Json{{"schema_version", 1}, {"backend", fixture ? "fixture" : "linux"}, {"policy", {{"stable_ms", stable}}}}.dump();
}
ChangeContext context(ChangeSource source = ChangeSource::local_cli, unsigned trace = 11) { return {identifier(10), source, identifier(trace)}; }
TimePolicyEnrollment enrollment() { return {identifier(1), identifier(2), identifier(3), context(ChangeSource::provisioner)}; }
std::shared_ptr<const domain::HardwareProfile> hardware(bool production = false, unsigned revision = 1) {
    auto value = Json::parse(get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "configs/lab/lab-2rs485-2eth.hardware.json"));
    value["profile_revision"] = revision;
    if (production) { value["environment"] = "production"; value["rs485_ports"] = Json::array(); value["ethernet_ports"] = Json::array(); }
    const auto loaded = config::HardwareConfigLoader{config::HardwareCapacityProfile::low_memory_256_mib}.load_profile_text(value.dump());
    if (!loaded.valid()) { throw std::runtime_error("time store hardware fixture"); }
    return loaded.profile;
}
FileConfigCandidate raw_candidate(const domain::HardwareProfile& hw, std::string bytes = policy()) {
    return {hw.sha256(), {{"time.json", std::string(config::time_policy_schema_id), "1", std::move(bytes)}}};
}
class TimePolicyRepository : public testing::Test {
protected:
    TempRoot root;
    std::shared_ptr<const domain::HardwareProfile> hw = hardware();
    std::shared_ptr<FaultControl> control = std::make_shared<FaultControl>();
    std::unique_ptr<TimePolicyStore> repository;
    void make(StoreLimits limits = time_policy_store_limits()) {
        repository = std::make_unique<TimePolicyStore>(std::make_unique<FaultFiles>(files(root.path), control), hw, limits);
    }
    void SetUp() override { make(); }
    void reopen() { repository.reset(); make(); }
    std::shared_ptr<const StoredTimePolicy> initialize() {
        if (repository->open().outcome != StoreOutcome::not_initialized) { throw std::runtime_error("expected empty time store"); }
        const auto result = repository->enroll(policy(), enrollment());
        if (result.outcome != StoreOutcome::saved || !result.current) { throw std::runtime_error("time store enrollment failed"); }
        return result.current;
    }
};
TEST_F(TimePolicyRepository, OpenRequiresExplicitEnrollmentAndCleanReadsDoNotWrite) {
    EXPECT_EQ(repository->enroll(policy(), enrollment()).outcome, StoreOutcome::recovery_required);
    EXPECT_EQ(repository->open().outcome, StoreOutcome::not_initialized); EXPECT_FALSE(repository->current());
    EXPECT_EQ(control->mutations, 0U); EXPECT_FALSE(std::filesystem::exists(root.path / "store.json"));
    const auto first = repository->enroll(policy(), enrollment()); ASSERT_TRUE(first.current);
    const auto mutations = control->mutations;
    for (unsigned i = 0; i < 100; ++i) { EXPECT_EQ(repository->current(), first.current); }
    EXPECT_EQ(repository->open().outcome, StoreOutcome::loaded); EXPECT_EQ(control->mutations, mutations);
}
TEST_F(TimePolicyRepository, SavedViewUsesActualNormalizedFileAndAuditedMetadata) {
    const auto first = initialize();
    const auto& version = first->metadata.version;
    EXPECT_EQ(version.store_id, enrollment().store_id); EXPECT_EQ(version.config_epoch, enrollment().config_epoch);
    EXPECT_EQ(version.binding_id, time_policy_binding); EXPECT_EQ(version.revision, 1U);
    EXPECT_EQ(first->metadata.hardware_profile_digest, hw->sha256()); EXPECT_EQ(first->metadata.generation_metadata_format, 2U); EXPECT_EQ(first->metadata.store_metadata_format, 2U);
    ASSERT_EQ(first->metadata.documents.size(), 1U); EXPECT_EQ(first->metadata.documents[0].name, "time.json");
    EXPECT_EQ(first->metadata.documents[0].schema_id, config::time_policy_schema_id);
    const auto actual = get(root.path / "generations" / version.generation_id / "time.json");
    EXPECT_EQ(actual, first->document->bytes()); EXPECT_NE(actual, policy());
    EXPECT_EQ(first->document->sha256(), *config::OpenSslProfileHasher{}.digest(actual));
    EXPECT_EQ(first->document->settings().policy.stable_ms, 500);
    const auto binding = Json::parse(get(root.path / binding_file));
    EXPECT_TRUE(binding.at("confirmed").is_null()); EXPECT_TRUE(binding.at("pins").empty());
}
TEST_F(TimePolicyRepository, SaveCasAndNoChangeDoNotConflateFailedRequestWithCurrentState) {
    const auto first = initialize();
    const auto saved = repository->save(policy(600), first->metadata.version, identifier(4), context());
    ASSERT_EQ(saved.outcome, StoreOutcome::saved); ASSERT_TRUE(saved.current); EXPECT_EQ(saved.current->metadata.version.revision, 2U);
    EXPECT_EQ(saved.current->document->settings().policy.stable_ms, 600);
    const auto mutations = control->mutations;
    const auto stale = repository->save(policy(700), first->metadata.version, identifier(5), context());
    EXPECT_EQ(stale.outcome, StoreOutcome::conflict); EXPECT_FALSE(stale.current); EXPECT_EQ(repository->current(), saved.current);
    const auto unchanged = repository->save(policy(600), saved.current->metadata.version, identifier(6), context());
    EXPECT_EQ(unchanged.outcome, StoreOutcome::no_change); EXPECT_EQ(unchanged.current, saved.current); EXPECT_EQ(control->mutations, mutations);
}
TEST_F(TimePolicyRepository, ReopenAndIdempotentRetriesKeepHistoricalReceiptSeparateFromCurrent) {
    const auto first = initialize();
    const auto second = repository->save(policy(600), first->metadata.version, identifier(4), context()); ASSERT_TRUE(second.current);
    const auto third = repository->save(policy(700), second.current->metadata.version, identifier(5), context()); ASSERT_TRUE(third.current);
    reopen(); const auto opened = repository->open(); ASSERT_TRUE(opened.current);
    EXPECT_EQ(opened.current->metadata, third.current->metadata);
    const auto mutations = control->mutations;
    const auto retry = repository->save(policy(600), first->metadata.version, identifier(4), context());
    EXPECT_EQ(retry.outcome, StoreOutcome::saved); EXPECT_EQ(retry.operation_version, second.operation_version); ASSERT_TRUE(retry.current);
    EXPECT_EQ(retry.current->metadata.version, third.current->metadata.version); EXPECT_EQ(retry.current->document->settings().policy.stable_ms, 700);
    const auto initial_retry = repository->enroll(policy(), enrollment());
    EXPECT_EQ(initial_retry.outcome, StoreOutcome::saved); EXPECT_EQ(initial_retry.operation_version, first->metadata.version);
    EXPECT_EQ(initial_retry.current, retry.current); EXPECT_EQ(control->mutations, mutations);
    EXPECT_EQ(repository->save(policy(600), first->metadata.version, identifier(4), context(ChangeSource::local_cli, 99)).outcome, StoreOutcome::conflict);
}
TEST_F(TimePolicyRepository, EnrollmentNeedsProvisionerAndBoundedNonzeroIdentities) {
    ASSERT_EQ(repository->open().outcome, StoreOutcome::not_initialized);
    auto request = enrollment(); request.context.source = ChangeSource::local_cli;
    EXPECT_EQ(repository->enroll(policy(), request).outcome, StoreOutcome::invalid_input);
    request = enrollment(); request.store_id.assign(32, '0'); EXPECT_EQ(repository->enroll(policy(), request).outcome, StoreOutcome::invalid_input);
    request = enrollment(); request.config_epoch.assign(1000, 'x'); EXPECT_EQ(repository->enroll(policy(), request).outcome, StoreOutcome::invalid_input);
    request = enrollment(); request.context.actor_id.clear(); EXPECT_EQ(repository->enroll(policy(), request).outcome, StoreOutcome::invalid_input);
    EXPECT_EQ(control->mutations, 0U); EXPECT_FALSE(repository->current());
}
TEST_F(TimePolicyRepository, InvalidIncomingPolicyAndVersionNeverMutateVerifiedCurrent) {
    const auto first = initialize(); const auto mutations = control->mutations;
    const auto duplicate = repository->save(R"({"schema_version":1,"backend":"linux","policy":{"trust_rtc":false,"trust_rtc":true}})", first->metadata.version, identifier(4), context());
    EXPECT_EQ(duplicate.outcome, StoreOutcome::invalid_input); EXPECT_EQ(duplicate.policy_error, config::TimePolicyError::duplicate_key);
    auto bad = first->metadata.version; bad.binding_id.assign(1000, 'x');
    EXPECT_EQ(repository->save(policy(600), bad, identifier(4), context()).outcome, StoreOutcome::invalid_input);
    EXPECT_EQ(repository->save(policy(600), first->metadata.version, "bad-op", context()).outcome, StoreOutcome::invalid_input);
    auto future = Json::parse(policy()); future["schema_version"] = 2;
    EXPECT_EQ(repository->save(future.dump(), first->metadata.version, identifier(4), context()).outcome, StoreOutcome::unsupported);
    EXPECT_EQ(control->mutations, mutations); EXPECT_EQ(repository->current(), first);
}
TEST_F(TimePolicyRepository, ProductionEnvironmentCannotEnrollFixturePolicy) {
    repository.reset(); hw = hardware(true); make(); ASSERT_EQ(repository->open().outcome, StoreOutcome::not_initialized);
    const auto result = repository->enroll(policy(500, true), enrollment());
    EXPECT_EQ(result.outcome, StoreOutcome::invalid_input); EXPECT_EQ(result.policy_error, config::TimePolicyError::fixture_forbidden);
    EXPECT_EQ(control->mutations, 0U); EXPECT_FALSE(repository->current());
    EXPECT_EQ(repository->enroll(policy(), enrollment()).outcome, StoreOutcome::saved);
}
TEST_F(TimePolicyRepository, HardwareMismatchNeverLoadsDefaultOrOverwritesExistingBranch) {
    const auto first = initialize(); repository.reset(); hw = hardware(false, 2); make(); const auto mutations = control->mutations;
    EXPECT_EQ(repository->open().outcome, StoreOutcome::unsupported); EXPECT_FALSE(repository->current());
    EXPECT_EQ(repository->enroll(policy(800), enrollment()).outcome, StoreOutcome::unsupported); EXPECT_EQ(control->mutations, mutations);
    repository.reset(); hw = hardware(); make(); ASSERT_TRUE(repository->open().current); EXPECT_EQ(repository->current()->metadata, first->metadata);
}
TEST_F(TimePolicyRepository, WrongDocumentInventoryAndSchemaAreUnsupportedWithoutWrites) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        TempRoot other; auto faults = std::make_shared<FaultControl>();
        {
            FileConfigStore raw(std::make_unique<FaultFiles>(files(other.path), faults), time_policy_store_limits());
            auto candidate = raw_candidate(*hw);
            if (mode == 0) { candidate.files.front().name = "site.json"; }
            if (mode == 1) { candidate.files.front().schema_version = "2"; }
            if (mode == 2) { candidate.files.push_back({"site.json", "sbk.config.site", "1", "{}"}); }
            ASSERT_EQ(raw.initialize_audited(std::string(time_policy_binding), identifier(1), identifier(2), candidate, identifier(3), context(ChangeSource::provisioner)).outcome, StoreOutcome::saved);
        }
        const auto mutations = faults->mutations;
        TimePolicyStore typed(std::make_unique<FaultFiles>(files(other.path), faults), hw);
        EXPECT_EQ(typed.open().outcome, StoreOutcome::unsupported); EXPECT_FALSE(typed.current()); EXPECT_EQ(faults->mutations, mutations);
    }
}
TEST_F(TimePolicyRepository, LegacyMetadataNeverReceivesAutomaticAuditOrIdentity) {
    repository.reset();
    { FileConfigStore legacy(std::make_unique<FaultFiles>(files(root.path), control), time_policy_store_limits());
      ASSERT_EQ(legacy.initialize(std::string(time_policy_binding), identifier(1), identifier(2), raw_candidate(*hw), identifier(3)).outcome, StoreOutcome::saved); }
    const auto before = get(root.path / "store.json"); const auto mutations = control->mutations; make();
    EXPECT_EQ(repository->open().outcome, StoreOutcome::unsupported); EXPECT_FALSE(repository->current());
    EXPECT_EQ(repository->enroll(policy(), enrollment()).outcome, StoreOutcome::unsupported);
    EXPECT_EQ(get(root.path / "store.json"), before); EXPECT_EQ(control->mutations, mutations);
}
TEST_F(TimePolicyRepository, BusinessInvalidButIntegrityValidStoredPolicyIsRejected) {
    repository.reset();
    { FileConfigStore raw(files(root.path), time_policy_store_limits());
      ASSERT_EQ(raw.initialize_audited(std::string(time_policy_binding), identifier(1), identifier(2), raw_candidate(*hw, R"({"schema_version":1,"backend":"unknown","policy":{}})"), identifier(3), context(ChangeSource::provisioner)).outcome, StoreOutcome::saved); }
    make(); const auto result = repository->open();
    EXPECT_EQ(result.outcome, StoreOutcome::recovery_required); EXPECT_EQ(result.policy_error, config::TimePolicyError::invalid); EXPECT_FALSE(result.current);
}
TEST_F(TimePolicyRepository, TamperedOrFutureMetadataClearsViewUntilVerifiedRecovery) {
    const auto first = initialize(); const auto path = root.path / "generations" / first->metadata.version.generation_id / "time.json";
    const auto valid = get(path); put(path, policy(900));
    EXPECT_EQ(repository->open().outcome, StoreOutcome::recovery_required); EXPECT_FALSE(repository->current());
    put(path, valid); ASSERT_EQ(repository->reconcile().outcome, StoreOutcome::loaded);
    auto control_record = Json::parse(get(root.path / "store.json")); control_record["format_version"] = 99;
    put(root.path / "store.json", control_record.dump());
    EXPECT_EQ(repository->open().outcome, StoreOutcome::unsupported); EXPECT_FALSE(repository->current());
}
TEST_F(TimePolicyRepository, PendingResetRequiresMaintenanceAndNeverAppliesDefaults) {
    repository.reset();
    { FileConfigStore raw(files(root.path), time_policy_store_limits());
      const auto initial = raw.initialize_audited(std::string(time_policy_binding), identifier(1), identifier(2), raw_candidate(*hw), identifier(3), context(ChangeSource::provisioner));
      ASSERT_TRUE(initial.version);
      ConfigResetPlan plan{*initial.version, identifier(40), context(), identifier(41), raw_candidate(*hw, policy(800)), std::string(64, 'b'), {std::string(time_policy_binding)}, {"config_store", "time_service"}};
      ASSERT_EQ(raw.prepare_reset(plan).outcome, ResetOutcome::pending); }
    const auto pending = get(root.path / "reset-state.json"); const auto mutations = control->mutations; make();
    EXPECT_EQ(repository->open().outcome, StoreOutcome::maintenance); EXPECT_FALSE(repository->current());
    EXPECT_EQ(repository->enroll(policy(), enrollment()).outcome, StoreOutcome::maintenance);
    EXPECT_EQ(get(root.path / "reset-state.json"), pending); EXPECT_EQ(control->mutations, mutations);
}
TEST_F(TimePolicyRepository, PreCancelledExpiredAndRevokedRequestsNeverMutate) {
    ASSERT_EQ(repository->open().outcome, StoreOutcome::not_initialized);
    std::stop_source stop; stop.request_stop();
    EXPECT_EQ(repository->enroll(policy(), enrollment(), {Clock::time_point::max(), stop.get_token()}).outcome, StoreOutcome::cancelled);
    EXPECT_EQ(repository->enroll(policy(), enrollment(), {Clock::now(), {}}).outcome, StoreOutcome::cancelled);
    FileOperation denied; denied.admitted = [](const void*) noexcept { return false; };
    EXPECT_EQ(repository->enroll(policy(), enrollment(), denied).outcome, StoreOutcome::cancelled);
    EXPECT_EQ(control->mutations, 0U);
    const auto first = repository->enroll(policy(), enrollment()); ASSERT_TRUE(first.current); const auto mutations = control->mutations;
    EXPECT_EQ(repository->save(policy(600), first.current->metadata.version, identifier(4), context(), denied).outcome, StoreOutcome::cancelled);
    EXPECT_EQ(control->mutations, mutations); EXPECT_EQ(repository->current(), first.current);
}
TEST_F(TimePolicyRepository, AdmissionReturningTrueCannotHideCancellationInsideCallback) {
    ASSERT_EQ(repository->open().outcome, StoreOutcome::not_initialized);
    std::stop_source stop;
    FileOperation operation{Clock::time_point::max(), stop.get_token()};
    operation.admission_context = &stop; operation.admitted = [](const void* opaque) noexcept {
        static_cast<const std::stop_source*>(opaque)->request_stop(); return true;
    };
    EXPECT_EQ(repository->enroll(policy(), enrollment(), operation).outcome, StoreOutcome::cancelled); EXPECT_EQ(control->mutations, 0U);
}
TEST_F(TimePolicyRepository, LostBindingAckReconcilesOldOrNewWithoutDuplicateRevision) {
    const auto first = initialize();
    control->fault = [](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "replace" && path == binding_file) { return platform::FileError::io; } return {};
    };
    EXPECT_EQ(repository->save(policy(600), first->metadata.version, identifier(4), context()).outcome, StoreOutcome::commit_indeterminate);
    EXPECT_FALSE(repository->current()); EXPECT_EQ(repository->save(policy(700), first->metadata.version, identifier(5), context()).outcome, StoreOutcome::recovery_required);
    control->fault = {}; ASSERT_EQ(repository->reconcile().outcome, StoreOutcome::loaded); EXPECT_EQ(repository->current()->metadata.version, first->metadata.version);
    control->observe = [](auto method, auto path, bool after) { if (after && method == "replace" && path == binding_file) { throw std::runtime_error("lost binding ack"); } };
    EXPECT_EQ(repository->save(policy(700), first->metadata.version, identifier(5), context()).outcome, StoreOutcome::commit_indeterminate); EXPECT_FALSE(repository->current());
    control->observe = {}; ASSERT_EQ(repository->reconcile().outcome, StoreOutcome::loaded); EXPECT_EQ(repository->current()->document->settings().policy.stable_ms, 700);
    const auto version = repository->current()->metadata.version; EXPECT_EQ(version.revision, 2U);
    const auto retry = repository->save(policy(700), first->metadata.version, identifier(5), context());
    EXPECT_EQ(retry.outcome, StoreOutcome::saved); ASSERT_TRUE(retry.current); EXPECT_EQ(retry.current->metadata.version, version);
}
TEST_F(TimePolicyRepository, TerminalJournalFailureDoesNotPublishKnownBindingWithoutReconcile) {
    const auto first = initialize(); unsigned writes{};
    control->fault = [&](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "replace" && path == "operations.json" && ++writes == 2) { return platform::FileError::io; } return {};
    };
    const auto uncertain = repository->save(policy(600), first->metadata.version, identifier(4), context());
    EXPECT_EQ(uncertain.outcome, StoreOutcome::commit_indeterminate); EXPECT_FALSE(uncertain.current); EXPECT_FALSE(repository->current());
    control->fault = {}; const auto loaded = repository->reconcile(); ASSERT_TRUE(loaded.current); EXPECT_EQ(loaded.current->metadata.version.revision, 2U);
}
TEST_F(TimePolicyRepository, CancellationAfterCommitRequiresReconcileAndDoesNotRelabelSavedAsApplied) {
    const auto first = initialize(); std::stop_source stop;
    control->observe = [&](auto method, auto path, bool after) { if (after && method == "replace" && path == binding_file) { stop.request_stop(); } };
    const auto result = repository->save(policy(600), first->metadata.version, identifier(4), context(), {Clock::time_point::max(), stop.get_token()});
    EXPECT_EQ(result.outcome, StoreOutcome::commit_indeterminate); EXPECT_FALSE(result.current); EXPECT_FALSE(repository->current());
    ASSERT_TRUE(result.operation_version);
    EXPECT_EQ(repository->save(policy(700), *result.operation_version, identifier(5), context()).outcome, StoreOutcome::recovery_required);
    control->observe = {}; ASSERT_EQ(repository->reconcile().outcome, StoreOutcome::loaded); EXPECT_EQ(repository->current()->metadata.version.revision, 2U);
    EXPECT_TRUE(Json::parse(get(root.path / binding_file)).at("confirmed").is_null());
}
TEST_F(TimePolicyRepository, ReclaimsOnlyUnreferencedGenerationsAcrossOneHundredSaves) {
    const auto initial = initialize();
    const auto& applied = initial->metadata.version;
    const auto applied_path = root.path / "generations" / applied.generation_id / "time.json";
    const auto applied_bytes = get(applied_path);
    auto current = initial;
    ConfigVersion previous;
    for (unsigned i = 0; i < 100; ++i) {
        previous = current->metadata.version;
        const auto saved = repository->save(policy(600 + static_cast<int>(i)), previous, identifier(4 + i), context(), {}, &applied);
        ASSERT_EQ(saved.outcome, StoreOutcome::saved); ASSERT_TRUE(saved.current); current = saved.current;
        EXPECT_EQ(current->metadata.version.revision, 2 + i);
        EXPECT_EQ(get(applied_path), applied_bytes);
        EXPECT_LE(std::distance(std::filesystem::directory_iterator(root.path / "generations"),
            std::filesystem::directory_iterator{}), 4);
    }
    reopen();
    ASSERT_EQ(repository->open().outcome, StoreOutcome::loaded);
    EXPECT_EQ(repository->current()->metadata, current->metadata);
    const auto stale = repository->save(policy(700), applied, identifier(110), context(), {}, &applied);
    EXPECT_EQ(stale.outcome, StoreOutcome::conflict);
    const auto retry = repository->save(policy(699), previous, identifier(103), context(), {}, &applied);
    EXPECT_EQ(retry.outcome, StoreOutcome::saved);
    EXPECT_EQ(retry.operation_version, current->metadata.version);
    EXPECT_EQ(get(applied_path), applied_bytes);
}
TEST_F(TimePolicyRepository, CapacityRemainsWhenAllGenerationsAreReferenced) {
    const auto applied = initialize()->metadata.version;
    const auto second = repository->save(policy(600), applied, identifier(4), context());
    ASSERT_TRUE(second.operation_version);
    const auto third = repository->save(policy(700), *second.operation_version, identifier(5), context());
    ASSERT_TRUE(third.operation_version);
    const auto pinned = *second.operation_version;
    const auto confirmed = *third.operation_version;
    repository.reset();
    {
        FileConfigStore raw(files(root.path), time_policy_store_limits());
        ASSERT_EQ(raw.open(std::string(time_policy_binding)).outcome, StoreOutcome::loaded);
        ASSERT_EQ(raw.pin(pinned).outcome, StoreOutcome::saved);
        ASSERT_EQ(raw.mark_confirmed(confirmed).outcome, StoreOutcome::saved);
    }
    make();
    ASSERT_EQ(repository->open().outcome, StoreOutcome::loaded);
    const auto fourth = repository->save(policy(800), confirmed, identifier(6), context(), {}, &applied);
    ASSERT_TRUE(fourth.current);
    const auto active = fourth.current->metadata.version;
    const auto binding = get(root.path / binding_file);
    const auto journal = get(root.path / "operations.json");
    const auto count = control->mutations;
    const auto result = repository->save(policy(900), active, identifier(7), context(), {}, &applied);
    EXPECT_EQ(result.outcome, StoreOutcome::capacity); EXPECT_FALSE(result.current); EXPECT_EQ(repository->current(), fourth.current);
    EXPECT_EQ(control->mutations, count);
    EXPECT_EQ(get(root.path / binding_file), binding); EXPECT_EQ(get(root.path / "operations.json"), journal);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root.path / "generations"), std::filesystem::directory_iterator{}), 4);
    repository.reset();
    {
        FileConfigStore raw(files(root.path), time_policy_store_limits());
        ASSERT_EQ(raw.open(std::string(time_policy_binding)).outcome, StoreOutcome::loaded);
        ASSERT_EQ(raw.unpin(pinned).outcome, StoreOutcome::saved);
    }
    make();
    ASSERT_EQ(repository->open().outcome, StoreOutcome::loaded);
    ASSERT_EQ(repository->save(policy(900), active, identifier(7), context(), {}, &applied).outcome, StoreOutcome::saved);
    for (const auto& keep : {applied, confirmed, active}) {
        EXPECT_TRUE(std::filesystem::exists(root.path / "generations" / keep.generation_id / "time.json"));
    }
    EXPECT_FALSE(std::filesystem::exists(root.path / "generations" / pinned.generation_id));
}
TEST_F(TimePolicyRepository, FailedGenerationSyncRequiresReopenBeforeRetry) {
    auto current = initialize();
    for (unsigned i = 0; i < 3; ++i) {
        const auto saved = repository->save(policy(600 + static_cast<int>(i)), current->metadata.version, identifier(4 + i), context());
        ASSERT_TRUE(saved.current); current = saved.current;
    }
    const auto active = current->metadata.version;
    const auto binding = get(root.path / binding_file);
    const auto journal = get(root.path / "operations.json");
    control->fault = [](auto method, auto path, bool after) -> std::optional<platform::FileError> {
        if (!after && method == "sync" && path == "generations") { return platform::FileError::io; }
        return {};
    };
    const auto failed = repository->save(policy(900), active, identifier(9), context());
    EXPECT_EQ(failed.outcome, StoreOutcome::io_failed);
    EXPECT_EQ(failed.file_error, platform::FileError::io);
    EXPECT_FALSE(repository->current());
    EXPECT_EQ(get(root.path / binding_file), binding); EXPECT_EQ(get(root.path / "operations.json"), journal);
    control->fault = {};
    EXPECT_EQ(repository->save(policy(900), active, identifier(9), context()).outcome, StoreOutcome::recovery_required);
    ASSERT_EQ(repository->reconcile().outcome, StoreOutcome::loaded);
    ASSERT_EQ(repository->save(policy(900), active, identifier(9), context()).outcome, StoreOutcome::saved);
}
TEST_F(TimePolicyRepository, StopDuringCollectionDoesNotPublishNewConfiguration) {
    auto current = initialize();
    for (unsigned i = 0; i < 3; ++i) {
        const auto saved = repository->save(policy(600 + static_cast<int>(i)), current->metadata.version, identifier(4 + i), context());
        ASSERT_TRUE(saved.current); current = saved.current;
    }
    const auto active = current->metadata.version;
    const auto binding = get(root.path / binding_file);
    const auto journal = get(root.path / "operations.json");
    std::stop_source stop;
    control->observe = [&](auto method, auto path, bool after) {
        if (after && method == "unlink" && path.starts_with("generations/")) { stop.request_stop(); }
    };
    const auto failed = repository->save(policy(900), active, identifier(9), context(), {Clock::time_point::max(), stop.get_token()});
    EXPECT_TRUE(stop.stop_requested());
    EXPECT_EQ(failed.outcome, StoreOutcome::cancelled);
    EXPECT_FALSE(repository->current());
    EXPECT_EQ(get(root.path / binding_file), binding); EXPECT_EQ(get(root.path / "operations.json"), journal);
    control->observe = {};
    ASSERT_EQ(repository->reconcile().outcome, StoreOutcome::loaded);
    ASSERT_EQ(repository->save(policy(900), active, identifier(9), context()).outcome, StoreOutcome::saved);
}
TEST_F(TimePolicyRepository, LoweredBudgetAndLimitsCannotExpandDefaultResourceEnvelope) {
    repository.reset(); auto limits = time_policy_store_limits(); limits.retained_generations = 5;
    EXPECT_THROW(static_cast<void>(std::make_unique<TimePolicyStore>(files(root.path), hw, limits)), std::invalid_argument);
    limits = time_policy_store_limits(); limits.document_bytes = 8193;
    EXPECT_THROW(static_cast<void>(std::make_unique<TimePolicyStore>(files(root.path), hw, limits)), std::invalid_argument);
    limits = time_policy_store_limits(); limits.document_bytes = 1; limits.generation_bytes = 1; make(limits);
    ASSERT_EQ(repository->open().outcome, StoreOutcome::not_initialized);
    EXPECT_EQ(repository->enroll(policy(), enrollment()).outcome, StoreOutcome::capacity); EXPECT_EQ(control->mutations, 0U);
}
TEST_F(TimePolicyRepository, RetainedImmutableViewSurvivesOwnerButDoesNotHoldDiskLock) {
    const auto old = initialize(); repository.reset(); make(); ASSERT_EQ(repository->open().outcome, StoreOutcome::loaded);
    EXPECT_EQ(repository->current()->metadata, old->metadata); EXPECT_EQ(old->document->settings().policy.stable_ms, 500);
    EXPECT_EQ(repository->save(policy(600), old->metadata.version, identifier(4), context()).outcome, StoreOutcome::saved);
    EXPECT_EQ(old->metadata.version.revision, 1U); EXPECT_EQ(old->document->settings().policy.stable_ms, 500);
}
TEST_F(TimePolicyRepository, TinyMetadataBudgetsAreRejectedBeforePartialEnrollment) {
    for (unsigned mode = 0; mode < 3; ++mode) {
        SCOPED_TRACE(mode); TempRoot other; auto faults = std::make_shared<FaultControl>(); auto limits = time_policy_store_limits();
        if (mode == 0) { limits.record_bytes = 1; }
        if (mode == 1) { limits.manifest_bytes = 1; }
        if (mode == 2) { limits.journal_bytes = 1; }
        bool rejected{};
        try {
            TimePolicyStore typed(std::make_unique<FaultFiles>(files(other.path), faults), hw, limits);
            EXPECT_EQ(typed.open().outcome, StoreOutcome::not_initialized);
            EXPECT_NE(typed.enroll(policy(), enrollment()).outcome, StoreOutcome::saved);
        } catch (const std::invalid_argument&) { rejected = true; }
        EXPECT_TRUE(rejected); EXPECT_EQ(faults->mutations, 0U);
    }
}
}  // namespace
