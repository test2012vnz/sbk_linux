#include <sbk_edge/platform/linux/release_verifier.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <thread>

namespace sbk::edge::platform::linux {
namespace {
using Error = ReleaseVerifyError;
update::Digest hash(std::string_view bytes) {
    update::Digest result{}; unsigned count{};
    if (::EVP_Digest(bytes.data(), bytes.size(), result.data(), &count, ::EVP_sha256(), nullptr) != 1) { throw std::runtime_error("hash"); }
    return result;
}
VerifierFile file(std::filesystem::path path) { return {path, hash(file_test::get(path))}; }
class Clock final : public update::UpdateClock {
public:
    update::ClockPair value{1000, 1100};
    std::optional<update::ClockPair> now() const noexcept override { return value; }
};
class NativeVerifierTest : public ::testing::Test {
protected:
    void SetUp() override {
        bytes = file_test::get(std::filesystem::path(SBK_EDGE_SOURCE_ROOT) / "tests/fixtures/update/release-v1.json");
        ASSERT_FALSE(bytes.empty());
        auto opened = open_artifact_staging(root.path, {1024 * 1024, 2 * 1024 * 1024, 0});
        ASSERT_EQ(opened.error, StagingError::none); store = std::move(opened.store);
        policy.reader = file(SBK_EDGE_VERIFIER_FIXTURE); policy.unsquashfs = policy.reader;
        policy.sandbox = file(SBK_EDGE_VERIFIER_SANDBOX); policy.maximum_wall_ms = 1000;
        mode("valid"); stage();
    }
    void mode(std::string_view value) { file_test::put(source.path / "key", value); policy.keyring = file(source.path / "key"); }
    void stage() {
        file_test::put(source.path / "input", bytes);
        int fd = ::open((source.path / "input").c_str(), O_RDONLY | O_CLOEXEC); ASSERT_GE(fd, 0);
        id = {{1}, hash(bytes), bytes.size()}; auto result = store->import_file(fd, id, window()); (void)::close(fd);
        ASSERT_EQ(result.error, StagingError::none); artifact = std::move(result.artifact);
    }
    update::UpdateWindow window() { return {clock, {1000, 1100}, 10000, 5, stop.get_token()}; }
    ReleaseVerifyResult verify() { return LinuxReleaseVerifier(policy).verify(artifact, window()); }
    void reject(std::string_view marker, Error error) { mode(marker); auto result = verify(); EXPECT_EQ(result.error, error); EXPECT_FALSE(result.release); }
    file_test::TempRoot root, source;
    std::unique_ptr<ArtifactStaging> store;
    std::shared_ptr<const StagedArtifact> artifact;
    ArtifactIdentity id;
    ReleaseVerifierPolicy policy;
    Clock clock;
    std::stop_source stop;
    std::string bytes;
};
TEST_F(NativeVerifierTest, SyntheticBoundaryViewKeepsPinAndImmutableDocument) {
    auto result = verify(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.release);
    EXPECT_EQ(result.release->document().manifest().release_id, "sbk-edge-linux.fixture-r2");
    EXPECT_EQ(result.release->document().sha256(), id.sha256);
    EXPECT_EQ(result.release->artifact(), artifact); EXPECT_EQ(result.release->check(window()), Error::none);
    artifact.reset(); EXPECT_EQ(store->discard(id, window()), StagingError::busy);
    result.release.reset(); EXPECT_EQ(store->discard(id, window()), StagingError::none);
}
TEST_F(NativeVerifierTest, OldProtocolAndDuplicatesCannotCreateView) {
    reject("legacy", Error::reader_protocol); reject("duplicate", Error::reader_protocol);
    reject("fractional_time", Error::reader_protocol); reject("nested", Error::reader_protocol);
}
TEST_F(NativeVerifierTest, SignedHashAndMetadataMustMatchCppDocument) {
    reject("hash", Error::manifest_hash); reject("version", Error::metadata_mismatch); reject("platform", Error::metadata_mismatch);
}
TEST_F(NativeVerifierTest, CertificateIntervalRequiredAtCurrentUtc) {
    reject("expired", Error::certificate_time); reject("future", Error::certificate_time);
}
TEST_F(NativeVerifierTest, NonzeroChildHasNoAuthority) {
    mode("exit13"); auto result = verify(); EXPECT_EQ(result.error, Error::child_failed); EXPECT_EQ(result.child_exit_code, 13); EXPECT_FALSE(result.release);
}
TEST_F(NativeVerifierTest, StdoutAndStderrLimitsKillChild) { reject("stdout", Error::output_limit); reject("stderr", Error::output_limit); }
TEST_F(NativeVerifierTest, DeadlineAfterStdoutClosedStillKillsChild) {
    policy.maximum_wall_ms = 60; reject("closed_hang", Error::window_closed); reject("hang", Error::window_closed);
}
TEST_F(NativeVerifierTest, CancelWhileChildRunningQuiescesBeforeReturning) {
    mode("closed_hang"); policy.maximum_wall_ms = 1000;
    std::atomic<bool> observed{false};
    const auto children = std::filesystem::path("/proc/self/task") / std::to_string(::getpid()) / "children";
    std::jthread cancel([&] {
        for (unsigned n = 0; n < 500; ++n) {
            if (!file_test::get(children).empty()) { observed = true; stop.request_stop(); return; }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        stop.request_stop();
    });
    auto result = verify(); cancel.join();
    EXPECT_TRUE(observed); EXPECT_EQ(result.error, Error::window_closed); EXPECT_FALSE(result.release);
    EXPECT_TRUE(file_test::get(children).empty());
}
TEST_F(NativeVerifierTest, KillingOwnerCannotLeaveHelperRunning) {
    mode("hang"); policy.maximum_wall_ms = 5000; const auto owner = ::fork(); ASSERT_GE(owner, 0);
    if (owner == 0) { (void)verify(); ::_exit(2); }
    const auto children = std::filesystem::path("/proc") / std::to_string(owner) / "task" / std::to_string(owner) / "children";
    pid_t helper = 0; bool lease_seen = false;
    for (unsigned n = 0; n < 500; ++n) {
        const auto ids = file_test::get(children);
        if (!ids.empty()) {
            helper = static_cast<pid_t>(std::stol(ids)); std::error_code error;
            const auto lease = std::filesystem::read_symlink(std::filesystem::path("/proc") / std::to_string(helper) / "fd/7", error);
            if (!error && lease.filename() == "owner.lock") { lease_seen = true; break; }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    (void)::kill(owner, SIGKILL); int status{}; ASSERT_EQ(::waitpid(owner, &status, 0), owner);
    ASSERT_GT(helper, 0);
    EXPECT_TRUE(lease_seen);
    auto live = [&] {
        const auto stat = file_test::get(std::filesystem::path("/proc") / std::to_string(helper) / "stat");
        const auto last = stat.rfind(')'); return last != stat.npos && stat.at(last + 2) != 'Z';
    };
    for (unsigned n = 0; n < 500 && live(); ++n) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
    EXPECT_FALSE(live());
}
TEST_F(NativeVerifierTest, SuccessfulChildCannotLeaveLiveDescendant) {
    mode("descendant"); auto result = verify(); ASSERT_EQ(result.error, Error::none);
    const auto name = "sbot-" + std::to_string(::getpid());
    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
        const auto comm = file_test::get(entry.path() / "comm");
        if (comm != name + '\n') { continue; }
        const auto stat = file_test::get(entry.path() / "stat"); const auto last = stat.rfind(')');
        ASSERT_NE(last, stat.npos); EXPECT_EQ(stat.at(last + 2), 'Z');
    }
}
TEST_F(NativeVerifierTest, OriginalWindowAndTtlCannotBeRenewed) {
    auto result = verify(); ASSERT_EQ(result.error, Error::none);
    clock.value = {2001, 2101};
    update::UpdateWindow renewed{clock, {2001, 2101}, 20000, 5, {}};
    EXPECT_EQ(result.release->check(renewed), Error::window_closed);
}
TEST_F(NativeVerifierTest, NewWindowCannotHideOriginalCancellation) {
    auto result = verify(); ASSERT_EQ(result.error, Error::none); stop.request_stop();
    update::UpdateWindow renewed{clock, {1000, 1100}, 20000, 5, {}};
    EXPECT_EQ(result.release->check(renewed), Error::window_closed);
}
TEST_F(NativeVerifierTest, NewWindowCannotHideOriginalClockDiscontinuity) {
    auto result = verify(); ASSERT_EQ(result.error, Error::none); clock.value = {1010, 1125};
    update::UpdateWindow renewed{clock, clock.value, 20000, 5, {}};
    EXPECT_EQ(result.release->check(renewed), Error::window_closed);
}
TEST_F(NativeVerifierTest, CertificateExpiryInvalidatesViewWithoutChangingMonotonicClock) {
    mode("near_expiry"); auto result = verify(); ASSERT_EQ(result.error, Error::none);
    std::this_thread::sleep_for(std::chrono::milliseconds(1600));
    EXPECT_EQ(result.release->check(window()), Error::certificate_time);
}
TEST_F(NativeVerifierTest, ChangedKeyringInvalidatesExistingView) {
    auto result = verify(); ASSERT_EQ(result.error, Error::none);
    file_test::put(source.path / "key", "changed");
    EXPECT_EQ(result.release->check(window()), Error::input_changed);
}
TEST_F(NativeVerifierTest, CancelAndSuspendNeverCreateView) {
    stop.request_stop(); EXPECT_EQ(verify().error, Error::window_closed);
    stop = {}; clock.value = {1000, 1110}; EXPECT_EQ(verify().error, Error::window_closed);
}
TEST_F(NativeVerifierTest, InvalidToolHashSymlinkAndPermissionsAreRejected) {
    ++policy.reader.sha256[0]; EXPECT_EQ(verify().error, Error::invalid_policy);
    policy.reader = file(SBK_EDGE_VERIFIER_FIXTURE);
    const auto path = source.path / "alias"; std::filesystem::create_symlink(policy.reader.path, path); policy.reader.path = path;
    EXPECT_EQ(verify().error, Error::invalid_policy);
    std::filesystem::remove(path); std::filesystem::copy_file(SBK_EDGE_VERIFIER_FIXTURE, path);
    ASSERT_EQ(::chmod(path.c_str(), 0775), 0); policy.reader = file(path);
    EXPECT_EQ(verify().error, Error::invalid_policy);
}
TEST_F(NativeVerifierTest, LibrarySearchCannotUseWritableOrAmbiguousDirectory) {
    policy.library_directory = "/tmp"; EXPECT_EQ(verify().error, Error::invalid_policy);
    policy.library_directory = source.path / "prefix:other";
    ASSERT_TRUE(std::filesystem::create_directory(policy.library_directory));
    EXPECT_EQ(verify().error, Error::invalid_policy);
}
TEST_F(NativeVerifierTest, EmbeddedNulCannotAliasTrustedToolPath) {
    policy.reader.path = std::filesystem::path(policy.reader.path.string() + std::string("\0suffix", 7));
    EXPECT_EQ(verify().error, Error::invalid_policy);
}
TEST_F(NativeVerifierTest, InvalidManifestNeverCreatesView) {
    artifact.reset(); ASSERT_EQ(store->discard(id, window()), StagingError::none);
    bytes = "{}"; stage(); EXPECT_EQ(verify().error, Error::invalid_manifest);
}
TEST_F(NativeVerifierTest, ManifestOutputCapIsCheckedBeforeAllocation) {
    artifact.reset(); ASSERT_EQ(store->discard(id, window()), StagingError::none);
    bytes.append(128 * 1024, ' '); stage(); EXPECT_EQ(verify().error, Error::output_limit);
}
}
}
