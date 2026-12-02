#include <sbk_edge/platform/linux/runtime_sources.hpp>
#include <sbk_edge/platform/linux/ipc_host.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <openssl/evp.h>
#include <array>
#include <elf.h>
#include <functional>
#include <signal.h>
#include <stop_token>
#include <string>
#include <sys/wait.h>
#include <vector>

namespace sbk::edge::platform::linux {
namespace {
using Error = ReleaseFilesError;
TEST(KernelMemoryTest, ReadsKiBAndAllowsUnavailableOptionalMetric) {
    const auto value = parse_kernel_memory("MemTotal: 262144 kB\nMemAvailable: 180000 kB\nCached: 20000 kB\n");
    ASSERT_TRUE(value); EXPECT_EQ(value->total_kib, 262144U); EXPECT_EQ(value->available_kib, 180000U);
    const auto old = parse_kernel_memory("MemTotal: 256000 kB\n"); ASSERT_TRUE(old); EXPECT_FALSE(old->available_kib);
}
TEST(KernelMemoryTest, RejectsMalformedUnitsDuplicatesMissingAndOverflow) {
    for (const auto& bytes : std::vector<std::string>{"", "Cached: 1 kB\n", "MemTotal:\n", "MemTotal: 0 kB\n", "MemTotal: -1 kB\n",
        "MemTotal: 12 MB\n", "MemTotal: 18446744073709551616 kB\n", "MemTotal: 12 kB\nMemTotal: 12 kB\n",
        "MemTotal: 12 kB\nMemAvailable: 13 kB\n", "MemTotal: 12 kB\nMemAvailable: 1 kB\nMemAvailable: 1 kB\n"}) {
        EXPECT_FALSE(parse_kernel_memory(bytes)) << bytes;
    }
    EXPECT_FALSE(parse_kernel_memory(std::string(16385, ' ')));
    EXPECT_FALSE(parse_kernel_memory(std::string("MemTotal: 1 kB\0\n", 16)));
}
class NativeClock final : public update::UpdateClock {
public:
    std::int64_t offset{};
    std::optional<update::ClockPair> now() const noexcept override {
        const auto host = LinuxHostClock{}.sample(); if (!host) { return {}; }
        return update::ClockPair{(host->monotonic_before_ns + (host->monotonic_after_ns - host->monotonic_before_ns) / 2) / 1'000'000 + offset,
            host->boottime_ns / 1'000'000 + offset};
    }
};
TEST(LinuxSystemSourcesTest, CapturesActualSelfKernelMemoryAndBootWithNoPlatformDeclaration) {
    NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now);
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 500, 5, {}};
    const auto result = capture_linux_system(window); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.system);
    const auto& facts = result.system->facts(); const auto host = LinuxHostClock{}.sample(); ASSERT_TRUE(host);
    EXPECT_EQ(facts.boot, host->boot); EXPECT_EQ(facts.time_namespace_inode, host->namespace_inode);
    EXPECT_GT(facts.memory.total_kib, 0U); EXPECT_GT(facts.mount_namespace_inode, 0U);
    EXPECT_FALSE(facts.kernel_release.empty()); EXPECT_TRUE(facts.elf_machine == EM_X86_64 || facts.elf_machine == EM_AARCH64);
    EXPECT_EQ(result.system->check(window), Error::none); EXPECT_LE(result.system->valid_until_ms(), window.deadline_ms);
}
TEST(LinuxSystemSourcesTest, OriginalCancellationCannotBeReplacedWithANewToken) {
    NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now); std::stop_source stop;
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 500, 5, stop.get_token()};
    const auto result = capture_linux_system(window); ASSERT_TRUE(result.system); stop.request_stop();
    EXPECT_EQ(result.system->check({clock, *now, now->monotonic_ms + 1000, 5, {}}), Error::window_closed);
}
TEST(LinuxSystemSourcesTest, ChangedClockObjectAndExpiredWindowNeverRenewAView) {
    NativeClock clock, other; const auto now = clock.now(); ASSERT_TRUE(now);
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 500, 5, {}};
    const auto result = capture_linux_system(window); ASSERT_TRUE(result.system);
    EXPECT_EQ(result.system->check({other, *now, now->monotonic_ms + 1000, 5, {}}), Error::window_closed);
    EXPECT_EQ(result.system->check(window), Error::window_closed);
    clock.offset = 1000; EXPECT_EQ(capture_linux_system(window).error, Error::window_closed);
}
class StartupFilesTest : public ::testing::Test {
protected:
    class Clock final : public update::UpdateClock {
    public:
        update::ClockPair value{1000, 1100}; mutable std::function<void()> hook;
        std::optional<update::ClockPair> now() const noexcept override { try { if (hook) { hook(); } return value; } catch (...) { return {}; } }
    } clock;
    file_test::TempRoot root;
    std::array<StartupFileBinding, 2> bindings;
    std::stop_source stop;
    update::UpdateWindow window() { return {clock, {1000, 1100}, 1500, 5, stop.get_token()}; }
    void SetUp() override {
        for (std::size_t i = 0; i < bindings.size(); ++i) {
            const std::string bytes = "{\"schema_version\":1,\"fixture\":" + std::to_string(i) + "}\n";
            update::Digest digest{}; unsigned size{};
            ASSERT_EQ(::EVP_Digest(bytes.data(), bytes.size(), digest.data(), &size, EVP_sha256(), nullptr), 1); ASSERT_EQ(size, digest.size());
            const auto id = i ? "runtime" : "manager"; bindings[i] = {id, std::string(id) + ".json", digest};
            file_test::put(root.path / bindings[i].path, bytes);
        }
    }
    StartupFilesResult capture() { return capture_startup_files(root.path, static_cast<std::uint32_t>(::geteuid()), bindings, window()); }
};
TEST_F(StartupFilesTest, MatchesRawAppliedBytesAndRetainsOnlyMetadata) {
    const auto result = capture(); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.files);
    EXPECT_EQ(result.files->bindings().size(), 2U); EXPECT_EQ(result.files->bindings()[0].expected, bindings[0].expected);
    EXPECT_EQ(result.files->check(window()), Error::none); EXPECT_EQ(result.files->valid_until_ms(), 1500);
}
TEST_F(StartupFilesTest, DoesNotReplaceAppliedDigestWithChangedFileHash) {
    file_test::put(root.path / bindings[0].path, "{}"); const auto result = capture();
    EXPECT_EQ(result.error, Error::startup_mismatch); EXPECT_FALSE(result.files);
}
TEST_F(StartupFilesTest, ChangedFileFencesPreviouslyCapturedBindings) {
    const auto result = capture(); ASSERT_TRUE(result.files); const auto path = root.path / bindings[0].path;
    const auto bytes = file_test::get(path); file_test::put(path, bytes + " "); EXPECT_EQ(result.files->check(window()), Error::changed);
    file_test::put(path, bytes); EXPECT_EQ(result.files->check(window()), Error::changed);
}
TEST_F(StartupFilesTest, DuplicateIdentityPathAndZeroDigestAreNotPartialSuccess) {
    const auto original = bindings;
    bindings[1].component = bindings[0].component; EXPECT_EQ(capture().error, Error::invalid_policy);
    bindings = original; bindings[1].path = bindings[0].path; EXPECT_EQ(capture().error, Error::invalid_policy);
    bindings = original; bindings[0].expected = {}; EXPECT_EQ(capture().error, Error::invalid_policy);
}
TEST_F(StartupFilesTest, RejectsSymlinksFifosAndEscapingPathsWithoutBlocking) {
    const auto path = root.path / bindings[0].path; std::filesystem::rename(path, root.path / "saved");
    std::filesystem::create_symlink(root.path / "saved", path); EXPECT_EQ(capture().error, Error::unsafe);
    std::filesystem::remove(path); ASSERT_EQ(::mkfifo(path.c_str(), 0600), 0); EXPECT_EQ(capture().error, Error::unsafe);
    bindings[0].path = "../saved"; EXPECT_EQ(capture().error, Error::invalid_policy);
}
TEST_F(StartupFilesTest, EnforcesDocumentSizeOriginalExpiryAndCancellation) {
    file_test::put(root.path / bindings[0].path, std::string(16385, 'x')); EXPECT_EQ(capture().error, Error::limit);
    stop.request_stop(); EXPECT_EQ(capture().error, Error::window_closed);
    stop = {}; clock.value = {1500, 1600}; EXPECT_EQ(capture().error, Error::window_closed);
}
TEST_F(StartupFilesTest, ProtectedPublicationCopySurvivesLegitimateAtomicReplacement) {
    const auto path = root.path / "status.json"; file_test::put(path, "old publication");
    const auto first = read_protected_publication({root.path, "status.json", static_cast<std::uint32_t>(::geteuid())}, window()); ASSERT_TRUE(first.publication);
    file_test::put(root.path / "next", "new publication"); std::filesystem::rename(root.path / "next", path);
    EXPECT_EQ(first.publication->bytes(), "old publication"); EXPECT_EQ(first.publication->check(window()), Error::none);
    const auto second = read_protected_publication({root.path, "status.json", static_cast<std::uint32_t>(::geteuid())}, window()); ASSERT_TRUE(second.publication);
    EXPECT_EQ(second.publication->bytes(), "new publication");
}
TEST_F(StartupFilesTest, AtomicRetirementDuringReadKeepsOnlyTheOriginalBoundedCopy) {
    const auto path = root.path / "status.json"; file_test::put(path, "original"); file_test::put(root.path / "next", "next");
    bool replaced = false;
    clock.hook = [&] {
        if (replaced) { return; }
        for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
            std::error_code error;
            if (std::filesystem::read_symlink(entry.path(), error) == path && !error) {
                replaced = true; std::filesystem::rename(root.path / "next", path); break;
            }
        }
    };
    const auto result = read_protected_publication({root.path, "status.json", static_cast<std::uint32_t>(::geteuid())}, window());
    ASSERT_TRUE(replaced); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.publication); EXPECT_EQ(result.publication->bytes(), "original");
}
TEST_F(StartupFilesTest, WritablePublicationCannotAuthenticateAProducer) {
    file_test::put(root.path / "status.json", "{}"); ASSERT_EQ(::chmod((root.path / "status.json").c_str(), 0660), 0);
    const auto result = read_protected_publication({root.path, "status.json", static_cast<std::uint32_t>(::geteuid())}, window());
    EXPECT_EQ(result.error, Error::unsafe); EXPECT_FALSE(result.publication);
}
std::string process_stat() {
    std::string value = "401 (name ) with spaces) S";
    for (unsigned i = 0; i < 18; ++i) { value += " 0"; }
    return value + " 12345 0\n";
}
TEST(ProcessBirthTest, HandlesKernelNamesWithSpacesAndParenthesesAndRejectsDeadOrTruncatedInput) {
    auto text = process_stat(); const auto value = parse_process_birth(text); ASSERT_TRUE(value);
    EXPECT_EQ(value->pid, 401U); EXPECT_EQ(value->start_ticks, 12345U);
    text.replace(text.find(" S"), 2, " Z"); EXPECT_FALSE(parse_process_birth(text));
    EXPECT_FALSE(parse_process_birth("401 (short) S 0 0")); EXPECT_FALSE(parse_process_birth(std::string(4097, 'x')));
}
TEST(PinnedConfigurationTest, NewOperationsKeepImmutableConfigButDoNotRenewObservationProof) {
    file_test::TempRoot root; file_test::put(root.path / "trust.json", "{\"revision\":1}");
    NativeClock clock; const auto fresh = [&] { const auto now = *clock.now(); return update::UpdateWindow{clock, now, now.monotonic_ms + 500, 5, {}}; };
    const auto loaded = read_pinned_configuration({root.path, "trust.json", static_cast<std::uint32_t>(::geteuid())}, fresh());
    ASSERT_EQ(loaded.error, Error::none); ASSERT_TRUE(loaded.configuration);
    clock.offset = 10000; EXPECT_EQ(loaded.configuration->check(fresh()), Error::none);
    EXPECT_EQ(loaded.configuration->bytes(), "{\"revision\":1}");
    std::stop_source stop; stop.request_stop(); auto cancelled = fresh(); cancelled.stop = stop.get_token();
    EXPECT_EQ(loaded.configuration->check(cancelled), Error::window_closed);
    EXPECT_EQ(loaded.configuration->check(fresh()), Error::none);
    file_test::put(root.path / "trust.json", "{\"revision\":2}"); EXPECT_NE(loaded.configuration->check(fresh()), Error::none);
}
TEST(PinnedConfigurationTest, IdenticalAtomicReplacementFencesUntilRestart) {
    file_test::TempRoot root; file_test::put(root.path / "trust.json", "{}");
    NativeClock clock; const auto now = *clock.now(); const update::UpdateWindow window{clock, now, now.monotonic_ms + 500, 5, {}};
    const auto loaded = read_pinned_configuration({root.path, "trust.json", static_cast<std::uint32_t>(::geteuid())}, window);
    ASSERT_TRUE(loaded.configuration); file_test::put(root.path / "new.json", "{}");
    std::filesystem::rename(root.path / "trust.json", root.path / "old.json"); std::filesystem::rename(root.path / "new.json", root.path / "trust.json");
    EXPECT_NE(loaded.configuration->check(window), Error::none);
    std::filesystem::remove(root.path / "trust.json"); std::filesystem::rename(root.path / "old.json", root.path / "trust.json");
    EXPECT_NE(loaded.configuration->check(window), Error::none);
}
class OwnedChild {
public:
    pid_t pid{::fork()};
    OwnedChild() { if (!pid) { for (;;) { ::pause(); } } if (pid < 0) { throw std::runtime_error("fork"); } }
    ~OwnedChild() { stop(); }
    void stop() { if (pid > 0) { (void)::kill(pid, SIGKILL); (void)::waitpid(pid, nullptr, 0); pid = -1; } }
    ProcessBirth birth() const {
        const auto value = parse_process_birth(file_test::get("/proc/" + std::to_string(pid) + "/stat"));
        if (!value) { throw std::runtime_error("child birth"); } return *value;
    }
};
TEST(LiveProcessSetTest, PinsActualChildAndPermanentlyFencesAfterExit) {
    OwnedChild child; NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now);
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 500, 5, {}};
    const std::array births{child.birth()}; const auto result = pin_live_processes(births, window); ASSERT_EQ(result.error, Error::none); ASSERT_TRUE(result.processes);
    EXPECT_EQ(result.processes->check(window), Error::none); child.stop(); EXPECT_EQ(result.processes->check(window), Error::process_unavailable);
    EXPECT_EQ(result.processes->check(window), Error::process_unavailable);
}
TEST(LiveProcessSetTest, WrongBirthAndDuplicatePidsCannotBecomeLiveProof) {
    OwnedChild child; NativeClock clock; const auto now = clock.now(); ASSERT_TRUE(now);
    const update::UpdateWindow window{clock, *now, now->monotonic_ms + 500, 5, {}};
    auto birth = child.birth(); auto wrong = birth; ++wrong.start_ticks;
    const std::array wrong_births{wrong}; EXPECT_EQ(pin_live_processes(wrong_births, window).error, Error::process_identity_mismatch);
    const std::array duplicate{birth, birth}; EXPECT_EQ(pin_live_processes(duplicate, window).error, Error::invalid_policy);
}
}
}  // namespace sbk::edge::platform::linux
