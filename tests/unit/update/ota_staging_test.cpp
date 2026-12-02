#include <sbk_edge/platform/linux/ota_staging.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <functional>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace sbk::edge::platform::linux {
namespace {
using Error = StagingError;
TEST(StagingLimitsTest, SharedValidatorKeepsMetadataReserveAndExistingMaximums) {
    EXPECT_EQ(staged_artifact_metadata_version, 1U);
    EXPECT_TRUE(valid_staging_limits({536870912, 1073741824, 0}));
    EXPECT_TRUE(valid_staging_limits({1, 65537, 0}));
    EXPECT_FALSE(valid_staging_limits({1, 65536, 0}));
    EXPECT_FALSE(valid_staging_limits({536870913, 1073741824, 0}));
    EXPECT_FALSE(valid_staging_limits({536870912, 1073741825, 0}));
    EXPECT_FALSE(valid_staging_limits({0, 1073741824, 0}));
}
class Clock final : public update::UpdateClock {
public:
    update::ClockPair value{1000, 1100};
    std::optional<update::ClockPair> now() const noexcept override { return value; }
};
class Io final : public StagingIo {
public:
    std::function<void(std::string_view, int)> observe;
    std::string failure;
    bool after{}, interrupt{}, short_io{};
    std::size_t largest_read{}, written{}, read_bytes{};
    bool fail(std::string_view step) {
        if (failure != step) { return false; }
        errno = interrupt ? EINTR : EIO; return true;
    }
    std::ptrdiff_t read_at(int fd, char* b, std::size_t n, std::uint64_t offset) override {
        largest_read = std::max(largest_read, n);
        if (observe) { observe("read", fd); }
        if (fail("read")) { return -1; }
        const auto result = StagingIo::read_at(fd, b, short_io ? std::min(n, std::size_t{13}) : n, offset);
        if (result > 0) { read_bytes += static_cast<std::size_t>(result); } return result;
    }
    std::ptrdiff_t write(int fd, const char* b, std::size_t n) override {
        if (observe) { observe("write", fd); }
        if (fail("write")) { return -1; }
        auto r = StagingIo::write(fd, b, short_io ? std::min(n, std::size_t{7}) : n);
        if (r > 0) { written += static_cast<std::size_t>(r); } return r;
    }
    int sync(int fd) override {
        if (observe) { observe("sync", fd); }
        if (fail("sync")) { return -1; }
        return StagingIo::sync(fd);
    }
    int close(int fd) override {
        auto r = StagingIo::close(fd);
        if (observe) { observe("close", fd); }
        return fail("close") ? -1 : r;
    }
    int publish(int root, const char* from, const char* to) override {
        if (observe) { observe("before_publish", root); }
        if (!after && fail("publish")) { return -1; }
        auto r = StagingIo::publish(root, from, to);
        if (observe) { observe("after_publish", root); }
        return after && fail("publish") ? -1 : r;
    }
};
class StagingTest : public ::testing::Test {
protected:
    void SetUp() override {
        bytes.assign(150003, 'b'); bytes[3] = 'X';
        file_test::put(source.path / "input", bytes);
        source_fd = ::open((source.path / "input").c_str(), O_RDONLY | O_CLOEXEC);
        ASSERT_GE(source_fd, 0);
        id.job[0] = 1; id.bytes = bytes.size(); unsigned count{};
        ASSERT_EQ(::EVP_Digest(bytes.data(), bytes.size(), id.sha256.data(), &count, ::EVP_sha256(), nullptr), 1);
        open();
    }
    void TearDown() override { if (source_fd >= 0) { (void)::close(source_fd); } }
    void open() {
        auto result = open_artifact_staging(root.path, limits, io);
        ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.store); store = std::move(result.store);
    }
    update::UpdateWindow window() { return {clock, {1000, 1100}, 10000, 5, stop.get_token()}; }
    StagingResult stage() { return store->import_file(source_fd, id, window()); }
    file_test::TempRoot root, source;
    StagingLimits limits{1024 * 1024, 2 * 1024 * 1024, 0};
    std::shared_ptr<Io> io = std::make_shared<Io>();
    std::unique_ptr<ArtifactStaging> store;
    ArtifactIdentity id;
    std::string bytes;
    int source_fd{-1};
    Clock clock;
    std::stop_source stop;
};
TEST_F(StagingTest, StreamsExactIdentityAndReadonlyPinThenDiscards) {
    auto result = stage(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.artifact);
    EXPECT_EQ(result.artifact->identity(), id);
    EXPECT_EQ(::fcntl(result.artifact->borrow_native_fd(), F_GETFL) & O_ACCMODE, O_RDONLY);
    EXPECT_EQ(result.artifact->check(window()), Error::none);
    EXPECT_LE(io->largest_read, 65536U); EXPECT_LT(io->written, bytes.size() + 1024U);
    EXPECT_EQ(io->read_bytes, bytes.size());
    auto same = store->acquire(id, window()); ASSERT_EQ(same.error, Error::none);
    EXPECT_EQ(same.artifact, result.artifact);
    EXPECT_EQ(store->discard(id, window()), Error::busy);
    EXPECT_EQ(stage().error, Error::busy);
    same.artifact.reset(); result.artifact.reset();
    EXPECT_EQ(store->discard(id, window()), Error::none);
    EXPECT_EQ(store->acquire(id, window()).error, Error::missing);
    EXPECT_EQ(stage().error, Error::none);
}
TEST_F(StagingTest, FileOrientedUmaskStillCreatesPrivateSearchableStagingDirectory) {
    struct Mask {
        mode_t previous{::umask(0177)};
        ~Mask() { (void)::umask(previous); }
    } mask;
    const auto result = stage(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.artifact);
    struct stat directory{}, file{};
    ASSERT_EQ(::stat((root.path / "ready").c_str(), &directory), 0); EXPECT_EQ(directory.st_mode & 07777U, 0700U);
    ASSERT_EQ(::stat((root.path / "ready/artifact.raucb").c_str(), &file), 0); EXPECT_EQ(file.st_mode & 07777U, 0400U);
    EXPECT_EQ(result.artifact->check(window()), Error::none);
}
TEST_F(StagingTest, PinKeepsOwnerLockAfterStoreDestruction) {
    auto result = stage(); ASSERT_EQ(result.error, Error::none);
    store.reset(); EXPECT_EQ(open_artifact_staging(root.path, limits).error, Error::busy);
    EXPECT_EQ(result.artifact->check(window()), Error::none);
    result.artifact.reset(); open();
    EXPECT_EQ(store->acquire(id, window()).error, Error::none);
}
TEST_F(StagingTest, RestartRehashesAndRequiresExactJobHashAndSize) {
    ASSERT_EQ(stage().error, Error::none); store.reset(); open();
    auto wrong = id; ++wrong.job[0];
    EXPECT_EQ(store->acquire(wrong, window()).error, Error::hash_mismatch);
    wrong = id; ++wrong.bytes; EXPECT_NE(store->acquire(wrong, window()).error, Error::none);
    EXPECT_EQ(store->acquire(id, window()).error, Error::none);
}
TEST_F(StagingTest, IncorrectHashLeavesOnlyExplicitRecoverableIncoming) {
    auto wrong = id; ++wrong.sha256[0];
    EXPECT_EQ(store->import_file(source_fd, wrong, window()).error, Error::hash_mismatch);
    EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
    EXPECT_EQ(stage().error, Error::recovery_required);
    EXPECT_EQ(store->recover(window()), Error::none); EXPECT_EQ(stage().error, Error::none);
}
TEST_F(StagingTest, CancelExpiryAndSuspendNeverPublish) {
    stop.request_stop(); EXPECT_EQ(stage().error, Error::window_closed);
    stop = {}; clock.value = {10000, 10100}; EXPECT_EQ(stage().error, Error::window_closed);
    clock.value = {1000, 1110}; EXPECT_EQ(stage().error, Error::window_closed);
    EXPECT_FALSE(std::filesystem::exists(root.path / "incoming"));
}
TEST_F(StagingTest, DeadlineDuringCopyFencesUntilRecovery) {
    io->observe = [&](auto step, int) { if (step == "write") { clock.value = {10000, 10100}; } };
    EXPECT_EQ(stage().error, Error::window_closed); EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
    io->observe = {}; clock.value = {1000, 1100};
    EXPECT_EQ(store->recover(window()), Error::none); EXPECT_EQ(stage().error, Error::none);
}
TEST_F(StagingTest, SourceMutationCannotProducePublishedCandidate) {
    bool changed = false;
    io->observe = [&](auto step, int) { if (step == "write" && !changed) { changed = true; file_test::put(source.path / "input", bytes); } };
    EXPECT_EQ(stage().error, Error::unsafe); EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
}
TEST_F(StagingTest, ShortIoAndOneInterruptedCallAreHandled) {
    io->short_io = true;
    bool interrupted = false;
    io->observe = [&](auto step, int) {
        io->failure.clear();
        if (step == "write" && !interrupted) { interrupted = true; io->failure = "write"; io->interrupt = true; }
    };
    EXPECT_EQ(stage().error, Error::none); EXPECT_TRUE(interrupted);
}
TEST_F(StagingTest, RepeatedEintrIsBoundedAndNeverPublishes) {
    io->failure = "read"; io->interrupt = true;
    EXPECT_EQ(stage().error, Error::io); EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
}
TEST_F(StagingTest, ReadWriteSyncCloseFailuresNeedExplicitRecovery) {
    for (auto method : {"read", "write", "sync", "close"}) {
        io->failure = method; EXPECT_EQ(stage().error, Error::io) << method;
        EXPECT_FALSE(std::filesystem::exists(root.path / "ready"));
        io->failure.clear(); EXPECT_EQ(store->recover(window()), Error::none);
    }
    EXPECT_EQ(stage().error, Error::none);
}
TEST_F(StagingTest, LostPublishAckReconcilesWithoutCopyingAgain) {
    io->failure = "publish"; io->after = true;
    EXPECT_EQ(stage().error, Error::commit_indeterminate);
    const auto copied = io->written; io->failure.clear();
    EXPECT_EQ(store->acquire(id, window()).error, Error::none); EXPECT_EQ(io->written, copied);
    EXPECT_EQ(store->recover(window()), Error::none); EXPECT_TRUE(std::filesystem::exists(root.path / "ready"));
}
TEST_F(StagingTest, FailedPublishBeforeEffectRecoversOnlyIncoming) {
    io->failure = "publish"; EXPECT_EQ(stage().error, Error::commit_indeterminate);
    EXPECT_EQ(store->acquire(id, window()).error, Error::missing);
    io->failure.clear(); EXPECT_EQ(store->recover(window()), Error::none); EXPECT_EQ(stage().error, Error::none);
}
TEST_F(StagingTest, RootSyncFailureAfterPublicationIsIndeterminate) {
    io->observe = [&](auto step, int) { if (step == "after_publish") { io->failure = "sync"; } };
    EXPECT_EQ(stage().error, Error::commit_indeterminate);
    io->observe = {}; io->failure.clear();
    EXPECT_EQ(store->acquire(id, window()).error, Error::none);
}
TEST_F(StagingTest, ExpiryAfterPublicationIsIndeterminate) {
    io->observe = [&](auto step, int) { if (step == "after_publish") { clock.value = {10000, 10100}; } };
    EXPECT_EQ(stage().error, Error::commit_indeterminate);
    io->observe = {}; clock.value = {1000, 1100}; EXPECT_EQ(store->acquire(id, window()).error, Error::none);
}
TEST_F(StagingTest, PublishedCorruptionRejectedOnAcquireAndExistingPin) {
    auto result = stage(); ASSERT_EQ(result.error, Error::none);
    ASSERT_EQ(::chmod((root.path / "ready/artifact.raucb").c_str(), 0600), 0);
    file_test::put(root.path / "ready/artifact.raucb", bytes);
    EXPECT_EQ(result.artifact->check(window()), Error::unsafe);
    result.artifact.reset();
    auto wrong = bytes; wrong[0] = 'z';
    file_test::put(root.path / "ready/artifact.raucb", wrong);
    EXPECT_EQ(::chmod((root.path / "ready/artifact.raucb").c_str(), 0400), 0);
    EXPECT_EQ(store->acquire(id, window()).error, Error::hash_mismatch);
}
TEST_F(StagingTest, RootReplacementAndUnexpectedFilesFailClosed) {
    auto result = stage(); ASSERT_EQ(result.error, Error::none);
    file_test::put(root.path / "unknown", "keep");
    EXPECT_EQ(result.artifact->check(window()), Error::unsafe);
    EXPECT_EQ(store->recover(window()), Error::unsafe); EXPECT_TRUE(std::filesystem::exists(root.path / "unknown"));
    EXPECT_TRUE(std::filesystem::remove(root.path / "unknown"));
    // A symlink in the provisioned absolute path must not follow a new root.
    file_test::TempRoot other; auto path = other.path / "link";
    std::filesystem::create_directory_symlink(root.path, path);
    EXPECT_EQ(open_artifact_staging(path, limits).error, Error::unsafe);
    ASSERT_EQ(::rename(root.path.c_str(), (other.path / "original").c_str()), 0);
    ASSERT_EQ(::mkdir(root.path.c_str(), 0700), 0);
    EXPECT_EQ(result.artifact->check(window()), Error::unsafe);
    EXPECT_EQ(store->recover(window()), Error::unsafe);
}
TEST_F(StagingTest, ExceptionAfterRenameIsIndeterminateAndReconciles) {
    io->observe = [](auto step, int) { if (step == "after_publish") { throw std::runtime_error("lost reply"); } };
    EXPECT_EQ(stage().error, Error::commit_indeterminate);
    io->observe = {}; EXPECT_EQ(store->acquire(id, window()).error, Error::none);
}
TEST_F(StagingTest, PublishedIndexAndHardlinkCannotBeSubstituted) {
    auto result = stage(); ASSERT_EQ(result.error, Error::none);
    const auto saved = file_test::get(root.path / "ready/identity.json");
    file_test::put(root.path / "ready/identity.json", saved + ' ');
    EXPECT_EQ(result.artifact->check(window()), Error::hash_mismatch);
    file_test::put(root.path / "ready/identity.json", saved);
    ASSERT_EQ(::link((root.path / "ready/artifact.raucb").c_str(), (source.path / "alias").c_str()), 0);
    EXPECT_EQ(result.artifact->check(window()), Error::unsafe);
}
TEST_F(StagingTest, LimitsPermissionsCanonicalPathsAndLockAreStrict) {
    store.reset();
    auto bad = limits; bad.quota_bytes = bad.maximum_artifact_bytes;
    EXPECT_EQ(open_artifact_staging(root.path, bad).error, Error::invalid_input);
    EXPECT_EQ(open_artifact_staging(root.path / ".." / root.path.filename(), limits).error, Error::invalid_input);
    EXPECT_EQ(open_artifact_staging(std::filesystem::path(root.path.string() + std::string("\0suffix", 7)), limits).error, Error::invalid_input);
    ASSERT_EQ(::chmod(root.path.c_str(), 0750), 0);
    EXPECT_EQ(open_artifact_staging(root.path, limits).error, Error::unsafe);
    ASSERT_EQ(::chmod(root.path.c_str(), 0700), 0);
    file_test::put(root.path / "owner.lock", "unexpected");
    EXPECT_EQ(open_artifact_staging(root.path, limits).error, Error::unsafe);
}
TEST_F(StagingTest, RecoveryNeverDeletesUnknownOrSymlinkLeaves) {
    io->failure = "write"; ASSERT_EQ(stage().error, Error::io); io->failure.clear();
    file_test::put(root.path / "incoming/unknown", "keep");
    EXPECT_EQ(store->recover(window()), Error::unsafe); EXPECT_TRUE(std::filesystem::exists(root.path / "incoming/artifact.raucb"));
    EXPECT_TRUE(std::filesystem::remove(root.path / "incoming/unknown"));
    EXPECT_TRUE(std::filesystem::remove(root.path / "incoming/artifact.raucb"));
    std::filesystem::create_symlink(source.path / "input", root.path / "incoming/artifact.raucb");
    EXPECT_EQ(store->recover(window()), Error::unsafe); EXPECT_EQ(file_test::get(source.path / "input"), bytes);
}
TEST_F(StagingTest, DiscardLostAckAndRecoveryPreserveReadyPolicy) {
    ASSERT_EQ(stage().error, Error::none);
    io->failure = "publish"; io->after = true;
    EXPECT_EQ(store->discard(id, window()), Error::commit_indeterminate);
    io->failure.clear(); EXPECT_EQ(stage().error, Error::recovery_required);
    EXPECT_EQ(store->recover(window()), Error::none); EXPECT_EQ(stage().error, Error::none);
}
TEST_F(StagingTest, LimitsHeadroomAndSourceTypeAreEnforcedBeforeWriting) {
    auto bad = id; bad.bytes = limits.maximum_artifact_bytes + 1;
    EXPECT_EQ(store->import_file(source_fd, bad, window()).error, Error::invalid_input);
    int writer = ::open((source.path / "input").c_str(), O_RDWR | O_CLOEXEC);
    ASSERT_GE(writer, 0); EXPECT_EQ(store->import_file(writer, id, window()).error, Error::invalid_input); (void)::close(writer);
    int path = ::open((source.path / "input").c_str(), O_PATH | O_CLOEXEC);
    ASSERT_GE(path, 0); EXPECT_EQ(store->import_file(path, id, window()).error, Error::invalid_input); (void)::close(path);
    int pipe[2]; ASSERT_EQ(::pipe2(pipe, O_CLOEXEC | O_NONBLOCK), 0);
    EXPECT_EQ(store->import_file(pipe[0], id, window()).error, Error::invalid_input); (void)::close(pipe[0]); (void)::close(pipe[1]);
    store.reset(); limits.reserve_free_bytes = 1ULL << 50U; open();
    EXPECT_EQ(stage().error, Error::no_space); EXPECT_FALSE(std::filesystem::exists(root.path / "incoming"));
}
TEST_F(StagingTest, KillBeforeOrAfterPublicationReopensCorrectState) {
    store.reset();
    for (bool published : {false, true}) {
        const pid_t pid = ::fork(); ASSERT_GE(pid, 0);
        if (pid == 0) {
            auto child = open_artifact_staging(root.path, limits, io);
            if (!child.store) { ::_exit(2); }
            io->observe = [=](auto step, int) { if (step == (published ? "after_publish" : "before_publish")) { (void)::kill(::getpid(), SIGKILL); } };
            (void)child.store->import_file(source_fd, id, window()); ::_exit(3);
        }
        int status{}; ASSERT_EQ(::waitpid(pid, &status, 0), pid); ASSERT_TRUE(WIFSIGNALED(status)); ASSERT_EQ(WTERMSIG(status), SIGKILL);
        open();
        EXPECT_EQ(store->acquire(id, window()).error, published ? Error::none : Error::missing);
        EXPECT_EQ(store->recover(window()), Error::none);
        if (published) { EXPECT_EQ(store->discard(id, window()), Error::none); }
        store.reset();
    }
}
}
}
