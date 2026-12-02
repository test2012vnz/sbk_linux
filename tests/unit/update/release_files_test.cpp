#include <sbk_edge/platform/linux/release_files.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <fcntl.h>
#include <functional>
#include <sys/stat.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
using Error = ReleaseFilesError;
using Json = nlohmann::json;
update::Digest hash(std::string_view bytes) {
    update::Digest digest{}; unsigned size{};
    if (::EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr) != 1 || size != digest.size()) { throw std::runtime_error("fixture hash"); }
    return digest;
}
std::string hex(const update::Digest& value) {
    constexpr char digits[] = "0123456789abcdef"; std::string text;
    for (auto byte : value) { text += digits[byte >> 4U]; text += digits[byte & 15U]; } return text;
}
class FixtureClock final : public update::UpdateClock {
public:
    update::ClockPair value{1000, 1100};
    mutable std::function<void()> hook;
    std::optional<update::ClockPair> now() const noexcept override {
        try { if (hook) { hook(); } return value; } catch (...) { return {}; }
    }
};
class ReleaseFilesTest : public ::testing::Test {
protected:
    file_test::TempRoot staging, source, installed;
    std::unique_ptr<ArtifactStaging> store;
    std::shared_ptr<const StagedArtifact> artifact;
    std::shared_ptr<const SignatureVerifiedRelease> signed_release;
    ReleaseVerifierPolicy verifier;
    ReleaseFilesPolicy policy;
    FixtureClock clock;
    std::stop_source stop;
    Json record, manifest;
    std::filesystem::path first_file;
    update::UpdateWindow window() { return {clock, {1000, 1100}, 10000, 5, stop.get_token()}; }
    void write_record() { file_test::put(installed.path / "record.json", record.dump(2) + '\n'); }
    ReleaseFilesResult capture() { return verify_release_files(policy, signed_release, window()); }
    void SetUp() override {
        const auto fixture = std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/update";
        manifest = Json::parse(file_test::get(fixture / "release-v1.json"));
        record = Json::parse(file_test::get(fixture / "installed-reference-v1.json")); record["components"] = Json::array();
        ASSERT_TRUE(std::filesystem::create_directory(installed.path / "bin")); ASSERT_EQ(::chmod((installed.path / "bin").c_str(), 0700), 0);
        for (auto& component : manifest["components"]) {
            const auto id = component["id"].get<std::string>(); const auto bytes = id + std::string(65553, 'x');
            file_test::put(installed.path / "bin" / id, bytes); component["sha256"] = hex(hash(bytes));
            record["components"].push_back({{"id", id}, {"path", "bin/" + id}});
            if (first_file.empty()) { first_file = installed.path / "bin" / id; }
        }
        const auto bytes = manifest.dump(2) + '\n';
        auto opened = open_artifact_staging(staging.path, {1024 * 1024, 2 * 1024 * 1024, 0}); ASSERT_EQ(opened.error, StagingError::none); store = std::move(opened.store);
        file_test::put(source.path / "input", bytes); const int fd = ::open((source.path / "input").c_str(), O_RDONLY | O_CLOEXEC); ASSERT_GE(fd, 0);
        auto staged = store->import_file(fd, {{1}, hash(bytes), bytes.size()}, window()); (void)::close(fd);
        ASSERT_EQ(staged.error, StagingError::none); artifact = std::move(staged.artifact);
        const auto tool = [](std::filesystem::path path) { return VerifierFile{path, hash(file_test::get(path))}; };
        verifier.reader = tool(SBK_EDGE_VERIFIER_FIXTURE); verifier.unsquashfs = verifier.reader;
        verifier.sandbox = tool(SBK_EDGE_VERIFIER_SANDBOX); verifier.maximum_wall_ms = 2000;
        file_test::put(source.path / "key", "valid"); verifier.keyring = tool(source.path / "key");
        auto verified = LinuxReleaseVerifier(verifier).verify(artifact, window()); ASSERT_EQ(verified.error, ReleaseVerifyError::none);
        signed_release = std::move(verified.release);
        record["manifest_sha256"] = hex(signed_release->document().sha256()); record["bundle_sha256"] = hex(artifact->identity().sha256); write_record();
        policy.record = {installed.path, "record.json", static_cast<std::uint32_t>(::geteuid())};
        file_test::put(installed.path / "platform.json", file_test::get(fixture / "platform-deployment-v1.json"));
    }
};
TEST_F(ReleaseFilesTest, SyntheticVerifierBoundaryMatchesActualFilesButDoesNotProveRunningSlot) {
    const auto result = capture(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.files);
    EXPECT_EQ(result.files->reference().reference().role, update::InstallationRole::current);
    EXPECT_EQ(result.files->reference().reference().files.size(), manifest["components"].size());
    EXPECT_EQ(result.files->release(), signed_release); EXPECT_EQ(result.files->check(window()), Error::none);
    EXPECT_EQ(result.files->sampled(), clock.value); EXPECT_EQ(result.files->valid_until_ms(), 1500);
}
TEST_F(ReleaseFilesTest, ProtectedPolicyKeepsDeclaredRequirementsSeparateFromCapabilities) {
    const auto result = load_platform_deployment({installed.path, "platform.json", static_cast<std::uint32_t>(::geteuid())}, window());
    ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.platform);
    EXPECT_EQ(result.platform->document().settings().minimum_memtotal_kib, 196608U);
    EXPECT_EQ(result.platform->check(window()), Error::none);
    file_test::put(installed.path / "platform.json", "{}"); EXPECT_NE(result.platform->check(window()), Error::none);
}
TEST_F(ReleaseFilesTest, PlainParsedReferenceCannotReplaceALiveSignatureView) {
    EXPECT_EQ(verify_release_files(policy, {}, window()).error, Error::signature_unavailable);
}
TEST_F(ReleaseFilesTest, CurrentFallbackRoleCannotBeRelabelledByCallerOrRecord) {
    policy.expected_role = update::InstallationRole::fallback; EXPECT_EQ(capture().error, Error::manifest_mismatch);
    record["role"] = "fallback"; write_record(); EXPECT_EQ(capture().error, Error::none);
}
TEST_F(ReleaseFilesTest, ProtectedRecordMustMatchBothSignedManifestAndActualBundle) {
    record["manifest_sha256"] = std::string(64, 'a'); write_record(); EXPECT_EQ(capture().error, Error::manifest_mismatch);
    record["manifest_sha256"] = hex(signed_release->document().sha256()); record["bundle_sha256"] = std::string(64, 'b'); write_record();
    EXPECT_EQ(capture().error, Error::bundle_mismatch);
}
TEST_F(ReleaseFilesTest, SignedReleaseIdCannotBeSubstitutedEvenWithTheRightDigest) {
    record["release_id"] = "other-release"; write_record(); EXPECT_EQ(capture().error, Error::manifest_mismatch);
}
TEST_F(ReleaseFilesTest, MissingOrExtraComponentCannotYieldPartialFileProof) {
    const auto complete = record; record["components"].erase(0); write_record(); EXPECT_EQ(capture().error, Error::component_set);
    record = complete; record["components"].push_back({{"id", "foreign"}, {"path", "bin/foreign"}}); write_record(); EXPECT_EQ(capture().error, Error::component_set);
}
TEST_F(ReleaseFilesTest, ActualContentMismatchCannotUseManifestHashAsAFileProof) {
    file_test::put(first_file, "wrong content"); EXPECT_EQ(capture().error, Error::component_hash);
}
TEST_F(ReleaseFilesTest, MissingFileCannotBeReplacedWithCachedMetadata) {
    ASSERT_TRUE(std::filesystem::remove(first_file)); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, ComponentAndRecordSymlinksAreNeverFollowed) {
    const auto saved = source.path / "component"; std::filesystem::rename(first_file, saved); std::filesystem::create_symlink(saved, first_file);
    EXPECT_EQ(capture().error, Error::unsafe); std::filesystem::remove(first_file); std::filesystem::rename(saved, first_file);
    const auto record_file = installed.path / "record.json"; std::filesystem::rename(record_file, source.path / "record");
    std::filesystem::create_symlink(source.path / "record", record_file); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, IntermediateDirectorySymlinkCannotAliasAnInstalledTree) {
    std::filesystem::rename(installed.path / "bin", source.path / "bin"); std::filesystem::create_directory_symlink(source.path / "bin", installed.path / "bin");
    EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, HardlinksAndUnsafePermissionsAreRejected) {
    std::filesystem::create_hard_link(first_file, source.path / "link"); EXPECT_EQ(capture().error, Error::unsafe);
    std::filesystem::remove(source.path / "link"); ASSERT_EQ(::chmod(first_file.c_str(), 0660), 0); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, WrongAuthorityAndWritableRootAreNotProtectedBootstrap) {
    policy.record.authority_uid = static_cast<std::uint32_t>(::geteuid()) + 1; EXPECT_EQ(capture().error, Error::unsafe);
    policy.record.authority_uid = static_cast<std::uint32_t>(::geteuid()); ASSERT_EQ(::chmod(installed.path.c_str(), 0770), 0); EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, FifoRecordIsRejectedWithoutReadingOrWaiting) {
    ASSERT_TRUE(std::filesystem::remove(installed.path / "record.json")); ASSERT_EQ(::mkfifo((installed.path / "record.json").c_str(), 0600), 0);
    EXPECT_EQ(capture().error, Error::unsafe);
}
TEST_F(ReleaseFilesTest, PathsCannotEscapeTrustedRootOrUseEmbeddedNul) {
    policy.record.path = "../record.json"; EXPECT_EQ(capture().error, Error::invalid_policy);
    policy.record.path = std::string("record.json\0alias", 17); EXPECT_EQ(capture().error, Error::invalid_policy);
    policy.record.path = "record.json"; policy.record.root /= ".."; EXPECT_EQ(capture().error, Error::invalid_policy);
}
TEST_F(ReleaseFilesTest, RecordAndComponentChangesInvalidateAndFenceExistingView) {
    const auto result = capture(); ASSERT_TRUE(result.files);
    const auto bytes = file_test::get(first_file); file_test::put(first_file, bytes + " ");
    EXPECT_EQ(result.files->check(window()), Error::changed); file_test::put(first_file, bytes);
    EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(ReleaseFilesTest, ReplacedRecordCannotReuseThePinnedOldDescriptor) {
    const auto result = capture(); ASSERT_TRUE(result.files); std::filesystem::rename(installed.path / "record.json", installed.path / "old.json"); write_record();
    EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(ReleaseFilesTest, ReplacedParentDirectoryCannotKeepOldFilePinsAuthoritative) {
    const auto result = capture(); ASSERT_TRUE(result.files);
    std::filesystem::rename(installed.path / "bin", installed.path / "old-bin");
    ASSERT_TRUE(std::filesystem::create_directory(installed.path / "bin")); ASSERT_EQ(::chmod((installed.path / "bin").c_str(), 0700), 0);
    EXPECT_NE(result.files->check(window()), Error::none);
}
TEST_F(ReleaseFilesTest, ReplacedGrandparentIsRejectedEvenWhenLeafMetadataIsUnchanged) {
    const auto parent = installed.path / "release";
    ASSERT_TRUE(std::filesystem::create_directory(parent)); ASSERT_EQ(::chmod(parent.c_str(), 0700), 0);
    std::filesystem::rename(installed.path / "bin", parent / "bin");
    for (auto& component : record["components"]) { component["path"] = "release/" + component["path"].get<std::string>(); }
    write_record(); const auto leaf = parent / "bin" / first_file.filename();
    const auto result = capture(); ASSERT_TRUE(result.files);
    struct stat before{}, after{}; ASSERT_EQ(::stat(leaf.c_str(), &before), 0);
    std::filesystem::rename(parent, installed.path / "old-release");
    ASSERT_TRUE(std::filesystem::create_directory(parent)); ASSERT_EQ(::chmod(parent.c_str(), 0700), 0);
    std::filesystem::rename(installed.path / "old-release/bin", parent / "bin");
    ASSERT_EQ(::stat(leaf.c_str(), &after), 0);
    ASSERT_EQ(before.st_ino, after.st_ino); ASSERT_EQ(before.st_dev, after.st_dev);
    ASSERT_EQ(before.st_mtim.tv_sec, after.st_mtim.tv_sec); ASSERT_EQ(before.st_mtim.tv_nsec, after.st_mtim.tv_nsec);
    ASSERT_EQ(before.st_ctim.tv_sec, after.st_ctim.tv_sec); ASSERT_EQ(before.st_ctim.tv_nsec, after.st_ctim.tv_nsec);
    EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(ReleaseFilesTest, OriginalCancellationAndExpiryCannotBeRenewedByNewWindows) {
    const auto result = capture(); ASSERT_TRUE(result.files); clock.value = {1500, 1600};
    update::UpdateWindow renewed{clock, clock.value, 20000, 5, {}}; EXPECT_EQ(result.files->check(renewed), Error::window_closed);
    clock.value = {1000, 1100}; EXPECT_EQ(result.files->check(window()), Error::window_closed);
}
TEST_F(ReleaseFilesTest, StopOrSuspendDuringCaptureNeverCreatesAView) {
    stop.request_stop(); EXPECT_EQ(capture().error, Error::window_closed);
    stop = {}; clock.value.boottime_ms += 10; EXPECT_EQ(capture().error, Error::window_closed);
}
TEST_F(ReleaseFilesTest, ExistingViewKeepsOriginalStopAndSignatureInputsLive) {
    auto result = capture(); ASSERT_TRUE(result.files); stop.request_stop();
    update::UpdateWindow renewed{clock, clock.value, 20000, 5, {}}; EXPECT_EQ(result.files->check(renewed), Error::window_closed);
}
TEST_F(ReleaseFilesTest, ChangedVerifierInputInvalidatesFileProofToo) {
    const auto result = capture(); ASSERT_TRUE(result.files); file_test::put(source.path / "key", "replaced");
    EXPECT_EQ(result.files->check(window()), Error::signature_unavailable);
}
TEST_F(ReleaseFilesTest, ComponentAndAggregateByteBudgetsAreEnforcedBeforeHashing) {
    policy.maximum_component_bytes = 16; policy.maximum_total_bytes = 32; EXPECT_EQ(capture().error, Error::limit);
    policy.maximum_component_bytes = 128 * 1024; policy.maximum_total_bytes = 128 * 1024; EXPECT_EQ(capture().error, Error::limit);
    policy.maximum_component_bytes = 0; EXPECT_EQ(capture().error, Error::invalid_policy);
}
TEST_F(ReleaseFilesTest, ViewRetainsSignedStagingPinAfterCallersReleaseTheirReferences) {
    const auto id = artifact->identity(); auto result = capture(); ASSERT_TRUE(result.files);
    signed_release.reset(); artifact.reset(); EXPECT_EQ(store->discard(id, window()), StagingError::busy);
    result.files.reset(); EXPECT_EQ(store->discard(id, window()), StagingError::none);
}
TEST_F(ReleaseFilesTest, MidCaptureCancellationDoesNotPublishFilesOrRenewOriginalSignatureView) {
    unsigned calls = 0;
    clock.hook = [&] { if (++calls == 10) { stop.request_stop(); } };
    EXPECT_NE(capture().error, Error::none); EXPECT_GE(calls, 10U);
    clock.hook = {}; stop = {};
    EXPECT_EQ(capture().error, Error::signature_unavailable);
}
TEST_F(ReleaseFilesTest, ClockRegressionInvalidatesAnExistingView) {
    const auto result = capture(); ASSERT_TRUE(result.files);
    clock.value = {999, 1099}; EXPECT_EQ(result.files->check(window()), Error::window_closed);
}
TEST_F(ReleaseFilesTest, ViewCannotSwitchToAnUnrelatedClockSource) {
    const auto result = capture(); ASSERT_TRUE(result.files); FixtureClock other;
    const update::UpdateWindow different{other, other.value, 10000, 5, {}};
    EXPECT_EQ(result.files->check(different), Error::window_closed);
}
TEST_F(ReleaseFilesTest, FileIdentityMatchingDoesNotAuthenticateACallerSuppliedProcessStamp) {
    const auto result = capture(); ASSERT_TRUE(result.files); struct stat stamp{}; ASSERT_EQ(::stat(first_file.c_str(), &stamp), 0);
    ExecutableFileIdentity identity{stamp.st_dev, stamp.st_ino, static_cast<std::uint64_t>(stamp.st_size), stamp.st_uid, stamp.st_gid,
        stamp.st_mode, static_cast<std::uint32_t>(stamp.st_nlink), stamp.st_mtim.tv_sec, stamp.st_ctim.tv_sec,
        static_cast<std::uint32_t>(stamp.st_mtim.tv_nsec), static_cast<std::uint32_t>(stamp.st_ctim.tv_nsec)};
    const auto component = first_file.filename().string(); EXPECT_EQ(result.files->match_executable(component, identity, window()), Error::none);
    ++identity.inode; EXPECT_EQ(result.files->match_executable(component, identity, window()), Error::process_identity_mismatch);
    EXPECT_EQ(result.files->match_executable("absent", identity, window()), Error::component_set);
    EXPECT_EQ(result.files->check(window()), Error::none);
}
class InstalledPairTest : public ReleaseFilesTest {
protected:
    file_test::TempRoot fallback_root;
    ReleaseFilesPolicy fallback_policy;
    void copy_fallback() {
        std::filesystem::create_directory(fallback_root.path / "bin");
        if (::chmod((fallback_root.path / "bin").c_str(), 0700)) { throw std::runtime_error("fixture mode"); }
        for (const auto& item : record["components"]) {
            const auto path = item["path"].get<std::string>(); file_test::put(fallback_root.path / path, file_test::get(installed.path / path));
        }
        auto value = record; value["role"] = "fallback"; value["slot"] = "rootfs-b";
        file_test::put(fallback_root.path / "record.json", value.dump());
    }
    void SetUp() override {
        ReleaseFilesTest::SetUp(); ASSERT_FALSE(HasFatalFailure()); copy_fallback();
        fallback_policy = policy; fallback_policy.record.root = fallback_root.path;
        fallback_policy.expected_role = update::InstallationRole::fallback;
    }
    InstalledPairResult pair() { return verify_installed_pair(policy, signed_release, fallback_policy, signed_release, window()); }
    bool fallback_open() {
        for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
            std::error_code error;
            if (std::filesystem::read_symlink(entry.path(), error) == fallback_root.path && !error) { return true; }
        }
        return false;
    }
    void enable_storage_declarations() {
        const auto previous = artifact->identity(); signed_release.reset(); artifact.reset();
        if (store->discard(previous, window()) != StagingError::none) { throw std::runtime_error("fixture discard"); }
        manifest = Json::parse(file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/update/release-storage-v1.json"));
        record["components"] = Json::array();
        for (auto& component : manifest["components"]) {
            const auto id = component["id"].get<std::string>(), bytes = id + std::string(65553, 'x');
            component["sha256"] = hex(hash(bytes)); file_test::put(installed.path / "bin" / id, bytes);
            record["components"].push_back({{"id", id}, {"path", "bin/" + id}});
        }
        const auto bytes = manifest.dump(); file_test::put(source.path / "storage-input", bytes);
        const int fd = ::open((source.path / "storage-input").c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) { throw std::runtime_error("fixture input"); }
        auto staged = store->import_file(fd, {{2}, hash(bytes), bytes.size()}, window()); (void)::close(fd);
        if (!staged.artifact) { throw std::runtime_error("fixture staging " + std::to_string(static_cast<int>(staged.error))); }
        auto verified = LinuxReleaseVerifier(verifier).verify(staged.artifact, window());
        if (!verified.release) { throw std::runtime_error("fixture verifier"); }
        artifact = std::move(staged.artifact); signed_release = std::move(verified.release);
        record["release_id"] = manifest["release_id"]; record["manifest_sha256"] = hex(signed_release->document().sha256());
        record["bundle_sha256"] = hex(artifact->identity().sha256); write_record(); copy_fallback();
    }
};
TEST_F(InstalledPairTest, BothTreesRetainExactSignedContentAndDistinctRoles) {
    const auto result = pair(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.pair);
    EXPECT_EQ(result.pair->current().reference().reference().role, update::InstallationRole::current);
    EXPECT_EQ(result.pair->fallback().reference().reference().role, update::InstallationRole::fallback);
    EXPECT_EQ(result.pair->valid_until_ms(), 1500); EXPECT_EQ(result.pair->check(window()), Error::none);
    const auto id = artifact->identity(); signed_release.reset(); artifact.reset();
    EXPECT_EQ(store->discard(id, window()), StagingError::busy);
}
TEST_F(InstalledPairTest, FreshnessBeginsAfterBothTreesComplete) {
    bool changed = false;
    clock.hook = [&] { if (!changed && fallback_open()) { changed = true; clock.value = {1600, 1700}; } };
    const auto result = pair(); ASSERT_TRUE(changed); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.pair);
    EXPECT_EQ(result.pair->current().sampled(), clock.value); EXPECT_EQ(result.pair->fallback().sampled(), clock.value);
    EXPECT_EQ(result.pair->valid_until_ms(), 2100);
    clock.hook = {}; clock.value = {2100, 2200}; EXPECT_EQ(result.pair->check(window()), Error::window_closed);
}
TEST_F(InstalledPairTest, ChangingCurrentDuringFallbackHashNeverPublishesAPartialPair) {
    bool changed = false;
    clock.hook = [&] { if (!changed && fallback_open()) { changed = true; file_test::put(installed.path / "record.json", "{}"); } };
    const auto result = pair(); ASSERT_TRUE(changed); EXPECT_EQ(result.error, Error::changed); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, CancelDuringSecondTreeKeepsOriginalWindowClosed) {
    bool stopped = false;
    clock.hook = [&] { if (!stopped && fallback_open()) { stopped = true; stop.request_stop(); } };
    const auto result = pair(); ASSERT_TRUE(stopped); EXPECT_EQ(result.error, Error::window_closed); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, OriginalDeadlineStillBoundsTheEntirePairCapture) {
    bool changed = false;
    clock.hook = [&] { if (!changed && fallback_open()) { changed = true; clock.value = {10000, 10100}; } };
    const auto result = pair(); ASSERT_TRUE(changed); EXPECT_EQ(result.error, Error::window_closed); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, MissingOrChangedFallbackCannotYieldCurrentOnlySuccess) {
    ASSERT_TRUE(std::filesystem::remove(fallback_root.path / "bin" / first_file.filename()));
    const auto result = pair(); EXPECT_NE(result.error, Error::none); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, SlotLabelsAndRolesMustBeDistinct) {
    fallback_policy.expected_role = update::InstallationRole::current; EXPECT_EQ(pair().error, Error::installation_pair);
    fallback_policy.expected_role = update::InstallationRole::fallback;
    auto value = record; value["role"] = "fallback"; file_test::put(fallback_root.path / "record.json", value.dump());
    EXPECT_EQ(pair().error, Error::installation_pair);
}
TEST_F(InstalledPairTest, TwoRecordNamesCannotTurnOneRootIntoTwoInstalledSlots) {
    auto value = record; value["role"] = "fallback"; value["slot"] = "rootfs-b";
    file_test::put(installed.path / "fallback.json", value.dump());
    fallback_policy.record.root = installed.path; fallback_policy.record.path = "fallback.json";
    const auto result = pair(); EXPECT_EQ(result.error, Error::installation_pair); EXPECT_FALSE(result.pair);
}
TEST_F(InstalledPairTest, AnyMemberFailurePermanentlyFencesThePair) {
    const auto result = pair(); ASSERT_TRUE(result.pair);
    const auto path = fallback_root.path / "bin" / first_file.filename(); const auto bytes = file_test::get(path);
    file_test::put(path, "changed"); EXPECT_EQ(result.pair->check(window()), Error::changed);
    file_test::put(path, bytes); EXPECT_EQ(result.pair->check(window()), Error::changed);
}
TEST_F(InstalledPairTest, AssessmentUsesProtectedRequiredOwnersAndKeepsUnknownForMissingSources) {
    enable_storage_declarations(); const auto result = pair(); ASSERT_TRUE(result.pair);
    const auto platform = load_platform_deployment({installed.path, "platform.json", policy.record.authority_uid}, window()); ASSERT_TRUE(platform.platform);
    const std::array<update::OwnerStorageRequirement, 1> partial{{{"manager.site", "manager", "sbk.edge.site", 1, {{"sbk.config.store", 3}}}}};
    const std::array<update::StartupConfigRequirement, 1> startup{{{"manager", "sbk.manager.run-config", 2}}};
    const auto assessed = assess_installed_storage(*platform.platform, *result.pair, *signed_release, partial, startup, window());
    ASSERT_EQ(assessed.error, Error::none); ASSERT_TRUE(assessed.readers);
    EXPECT_EQ(assessed.readers->decision, update::StorageReaderDecision::unknown);
}
TEST_F(InstalledPairTest, ChangedProtectedPolicyCannotReuseAnAssessment) {
    const auto result = pair(); ASSERT_TRUE(result.pair);
    const auto platform = load_platform_deployment({installed.path, "platform.json", policy.record.authority_uid}, window()); ASSERT_TRUE(platform.platform);
    file_test::put(installed.path / "platform.json", "{}");
    const auto assessed = assess_installed_storage(*platform.platform, *result.pair, *signed_release, {}, {}, window());
    EXPECT_EQ(assessed.error, Error::changed); EXPECT_FALSE(assessed.readers);
}
}  // namespace
}  // namespace sbk::edge::platform::linux
