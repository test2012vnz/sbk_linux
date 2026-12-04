#include <sbk_edge/update/root_job_records.hpp>
#include <sbk_edge/storage/config_install_context.hpp>
#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <linux/falloc.h>
#include <limits>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace sbk::edge;
using namespace update;
using Error = RootJobRecordError;
using file_test::identifier;
RootJobRecordRequest request(unsigned id = 1) {
    return {{identifier(id), identifier(10), identifier(11), "slot-a", "slot-b", std::string(64, 'a'), identifier(12), 1, 2},
        {{"receipt", 4096}, {"intent", 4096}, {"witness", 128}}};
}
struct Info { ino_t inode; off_t size; blkcnt_t blocks; };
Info info(const std::filesystem::path& path) {
    struct stat st{}; if (::lstat(path.c_str(), &st)) { throw std::runtime_error("stat fixture"); }
    return {st.st_ino, st.st_size, st.st_blocks};
}
std::size_t descriptors() { return static_cast<std::size_t>(std::distance(std::filesystem::directory_iterator("/proc/self/fd"), std::filesystem::directory_iterator{})); }
class CutIo final : public platform::linux::LinuxFileIo {
public:
    enum class Cut { none, partial, truncate, sync, close, die };
    Cut cut{}; bool armed{}, written{}; unsigned writes{}, syncs{}, allocations{}, creates{}, peak_fds{};
    std::ptrdiff_t write(int fd, const char* bytes, std::size_t count) override {
        if (!armed) { return LinuxFileIo::write(fd, bytes, count); }
        ++writes;
        if (cut == Cut::partial || cut == Cut::die) {
            if (written) { errno = ENOSPC; return -1; }
            written = true; const auto result = LinuxFileIo::write(fd, bytes, std::min(count, std::size_t{5}));
            if (cut == Cut::die) { ::_exit(result == 5 ? 73 : 74); }
            return result;
        }
        written = true; return LinuxFileIo::write(fd, bytes, count);
    }
    int truncate(int fd, std::uint64_t bytes) override {
        if (armed && cut == Cut::truncate) { errno = EIO; return -1; } return LinuxFileIo::truncate(fd, bytes);
    }
    int sync(int fd) override {
        ++syncs;
        if (armed && written && cut == Cut::sync) { cut = Cut::none; errno = EIO; return -1; } return LinuxFileIo::sync(fd);
    }
    int close(int fd) override {
        const auto result = LinuxFileIo::close(fd);
        if (armed && written && cut == Cut::close) { cut = Cut::none; errno = EIO; return -1; } return result;
    }
    int allocate(int fd, std::uint64_t bytes) override { ++allocations; return LinuxFileIo::allocate(fd, bytes); }
    int create_reserved(int fd, const char* leaf) override {
        ++creates; peak_fds = std::max(peak_fds, static_cast<unsigned>(descriptors())); return LinuxFileIo::create_reserved(fd, leaf);
    }
};
class RootRecords : public ::testing::Test {
protected:
    file_test::TempRoot root;
    std::shared_ptr<CutIo> io = std::make_shared<CutIo>();
    std::unique_ptr<RootJobRecordStore> owner;
    std::shared_ptr<RootJobRecordSession> session;
    RootJobRecordRequest plan = request();
    void make(std::size_t count = 4, std::uint64_t floor = 64U * 1024U) {
        auto opened = platform::linux::open_durable_files(root.path, io); ASSERT_TRUE(opened.ok());
        owner = std::make_unique<RootJobRecordStore>(std::move(opened.files), count, floor);
    }
    void SetUp() override { make(); }
    void create() { auto result = owner->create(plan); ASSERT_TRUE(result.ok()) << static_cast<int>(result.error); session = std::move(result.session); ASSERT_TRUE(session); }
    std::filesystem::path directory() const { return root.path / ("job-" + plan.scope.reservation_id); }
    std::filesystem::path path(std::string_view key) const {
        const auto& rows = session->request().records;
        const auto it = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.key == key; });
        if (it == rows.end()) { throw std::runtime_error("fixture key"); }
        return directory() / session->inventory().records[static_cast<std::size_t>(it - rows.begin()) + 1].path;
    }
    RootJobRecordOpen restart() { owner.reset(); io->armed = false; io->cut = CutIo::Cut::none; make(); return owner->open(plan); }
};
TEST_F(RootRecords, WritesOriginalInodeAndReopensBinaryPayload) {
    create(); const auto before = info(path("intent")); EXPECT_GT(before.blocks, 0);
    EXPECT_EQ(session->read("intent").state, RootJobRecordState::unused_bytes);
    const std::string payload("\0\1\0hello\xff", 9);
    const auto creates = io->creates; ASSERT_TRUE(session->put("intent", payload).ok());
    EXPECT_EQ(info(path("intent")).inode, before.inode); EXPECT_EQ(info(path("intent")).size, 80 + static_cast<off_t>(payload.size()));
    EXPECT_EQ(session->read("intent").payload, payload); EXPECT_EQ(io->creates, creates);
    const auto reopened = restart(); ASSERT_TRUE(reopened.ok()); EXPECT_FALSE(session->valid()); session = reopened.session;
    EXPECT_EQ(session->read("intent").payload, payload); EXPECT_EQ(session->read("receipt").state, RootJobRecordState::unused_bytes);
    EXPECT_TRUE(session->check().ok()); EXPECT_EQ(io->creates, creates);
}
TEST_F(RootRecords, ZeroPayloadIsAnEnvelopeNotUnusedCapacity) {
    create(); ASSERT_TRUE(session->put("witness", std::string(128, '\0')).ok());
    const auto read = session->read("witness"); ASSERT_TRUE(read.ok()); EXPECT_EQ(read.state, RootJobRecordState::complete_bytes); EXPECT_EQ(read.payload, std::string(128, '\0'));
}
TEST_F(RootRecords, CaptureOwnsBoundedSortedPayloadsWithoutSyncOrAllocation) {
    create(); ASSERT_TRUE(session->put("intent","first").ok());
    const auto syncs=io->syncs,allocations=io->allocations;
    auto snapshot=session->capture(4096*2+128);ASSERT_TRUE(snapshot.ok());ASSERT_EQ(snapshot.records.size(),3U);
    EXPECT_EQ(snapshot.records[0].payload,"first");EXPECT_EQ(snapshot.records[1].state,RootJobRecordState::unused_bytes);
    EXPECT_TRUE(session->put("receipt","second").ok());EXPECT_TRUE(snapshot.records[1].payload.empty());
    auto second=session->capture(4096*2+128);ASSERT_TRUE(second.ok());EXPECT_EQ(second.records[1].payload,"second");
    // Only the explicit second put may sync; capture itself never does so.
    EXPECT_GT(io->syncs,syncs);EXPECT_EQ(io->allocations,allocations);
    const auto after=io->syncs;ASSERT_TRUE(session->capture(4096*2+128).ok());EXPECT_EQ(io->syncs,after);
}
TEST_F(RootRecords, CaptureRejectsUnboundedOrInsufficientBudgetsWithoutRevokingSession) {
    create();for(const auto bound:{0U,8191U,1024U*1024U+1U}){
        EXPECT_EQ(session->capture(bound).error,Error::invalid_request);EXPECT_TRUE(session->valid());
    }
    EXPECT_TRUE(session->capture(8320).ok());
}
TEST_F(RootRecords, CaptureRefusesAnAlteredSlotInsteadOfReturningPartialView) {
    create();ASSERT_TRUE(session->put("intent","first").ok());file_test::put(path("receipt"),"partial");
    const auto snapshot=session->capture(8320);EXPECT_FALSE(snapshot.ok());EXPECT_TRUE(snapshot.records.empty());EXPECT_FALSE(session->valid());
}
TEST_F(RootRecords, ExactRetryConfirmsBytesWithoutASecondDataWrite) {
    create(); io->armed = true; ASSERT_TRUE(session->put("intent", "expected").ok()); const auto writes = io->writes;
    ASSERT_TRUE(session->put("intent", "expected").ok()); EXPECT_EQ(io->writes, writes);
    EXPECT_EQ(session->put("intent", "different").error, Error::conflict); EXPECT_FALSE(session->valid());
    EXPECT_EQ(file_test::get(path("intent")).substr(80), "expected");
}
TEST_F(RootRecords, UnknownAndOversizeCallerInputsDoNotInvalidateSession) {
    create(); const auto creates = io->creates;
    EXPECT_EQ(session->put("missing", "x").error, Error::invalid_request);
    EXPECT_EQ(session->put("intent", "").error, Error::invalid_request);
    EXPECT_EQ(session->put("witness", std::string(129, 'x')).error, Error::invalid_request);
    EXPECT_EQ(session->read("missing").error, Error::invalid_request); EXPECT_TRUE(session->valid()); EXPECT_EQ(io->creates, creates);
}
TEST_F(RootRecords, ScopeAndSpecsMustMatchOnReopen) {
    create(); owner.reset(); make();
    auto changed = plan; changed.scope.reset_generation++;
    EXPECT_EQ(owner->open(changed).error, Error::conflict);
    changed = plan; changed.records[0].maximum_payload_bytes++;
    EXPECT_EQ(owner->open(changed).error, Error::conflict);
    auto opened = owner->open(plan); ASSERT_TRUE(opened.ok()); EXPECT_EQ(opened.session->request().records.front().key, "intent");
}
TEST_F(RootRecords, OneActiveSessionAndStopReleaseLocksButPreserveResources) {
    create(); EXPECT_EQ(owner->open(plan).error, Error::busy);
    EXPECT_EQ(owner->create(request(2)).error, Error::busy);
    auto other = platform::linux::open_existing_durable_files(directory()); EXPECT_FALSE(other.ok()); EXPECT_EQ(other.error, platform::FileError::locked);
    const auto records = session->inventory(); owner->stop(); owner->stop(); EXPECT_FALSE(session->valid());
    EXPECT_EQ(session->read("intent").error, Error::closed); EXPECT_EQ(owner->open(plan).error, Error::closed);
    other = platform::linux::open_existing_durable_files(directory()); EXPECT_TRUE(other.ok()); EXPECT_EQ(session->inventory(), records);
}
TEST_F(RootRecords, RetainedJobsCountAndAreNotGarbageCollected) {
    for (unsigned n = 1; n <= 4; ++n) { auto opened = owner->create(request(n)); ASSERT_TRUE(opened.ok()); }
    EXPECT_EQ(owner->create(request(5)).error, Error::capacity);
    EXPECT_EQ(owner->create(request()).error, Error::conflict);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root.path), std::filesystem::directory_iterator{}), 5);
}
TEST_F(RootRecords, PartialJobCountsAgainstQuotaAndIsNeverRecreated) {
    owner.reset(); make(1, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(owner->create(plan).error, Error::capacity); EXPECT_TRUE(std::filesystem::is_directory(directory()));
    EXPECT_EQ(owner->create(plan).error, Error::conflict); EXPECT_EQ(owner->create(request(2)).error, Error::capacity);
    owner.reset(); make(1); EXPECT_FALSE(owner->open(plan).ok());
}
TEST_F(RootRecords, InvalidRequestIsRejectedBeforeCreatingJob) {
    for (unsigned kind = 0; kind < 8; ++kind) {
        auto invalid = plan;
        if (kind == 0) { invalid.scope.reservation_id = "../bad"; }
        if (kind == 1) { invalid.scope.job_id = std::string(32, '0'); }
        if (kind == 2) { invalid.scope.source_slot = invalid.scope.target_slot; }
        if (kind == 3) { invalid.records.clear(); }
        if (kind == 4) { invalid.records.push_back(invalid.records.front()); }
        if (kind == 5) { invalid.records[0].maximum_payload_bytes = platform::reserved_record_bytes_limit; }
        if (kind == 6) { invalid.records[0].key = "../escape"; }
        if (kind == 7) { invalid.records.resize(128, {"a", 1}); }
        SCOPED_TRACE(kind); EXPECT_EQ(owner->create(invalid).error, Error::invalid_request);
        EXPECT_EQ(owner->open(invalid).error, Error::invalid_request);
    }
    EXPECT_EQ(io->creates, 0U);
}
TEST_F(RootRecords, MaximumRecordSetHasBoundedDescriptorsAndNoPayloadCopiesHeld) {
    plan.records.clear();
    for (unsigned n = 0; n < root_job_record_limit; ++n) { plan.records.push_back({"key-" + std::to_string(n), 32}); }
    const auto before = descriptors(); create(); EXPECT_LT(io->peak_fds, before + 48); EXPECT_LT(descriptors(), before + 8);
    EXPECT_EQ(session->inventory().records.size(), 128U); EXPECT_TRUE(session->put("key-126", "last").ok());
}
TEST_F(RootRecords, ForeignInodeWithIdenticalBytesFails) {
    create(); ASSERT_TRUE(session->put("intent", "payload").ok());
    const auto file = path("intent"); const auto raw = file_test::get(file);
    std::filesystem::rename(file, directory() / "saved.bin"); file_test::put(file, raw); std::filesystem::remove(directory() / "saved.bin");
    EXPECT_EQ(session->read("intent").error, Error::recovery_required); EXPECT_FALSE(session->valid());
    EXPECT_FALSE(restart().ok());
}
TEST_F(RootRecords, HardlinkAndSymlinkAliasesFail) {
    create(); const auto file = path("intent");
    ASSERT_EQ(::link(file.c_str(), (root.path / "alias").c_str()), 0); EXPECT_FALSE(session->check().ok());
    std::filesystem::remove(root.path / "alias"); auto opened = restart(); ASSERT_TRUE(opened.ok()); session = opened.session;
    std::filesystem::rename(file, root.path / "target"); ASSERT_EQ(::symlink((root.path / "target").c_str(), file.c_str()), 0);
    EXPECT_FALSE(session->read("intent").ok());
}
TEST_F(RootRecords, NamespaceMutationAndManifestReplacementInvalidateHandle) {
    create(); file_test::put(directory() / "unknown", "x"); EXPECT_FALSE(session->check().ok());
    std::filesystem::remove(directory() / "unknown"); auto opened = restart(); ASSERT_TRUE(opened.ok()); session = opened.session;
    const auto raw = file_test::get(directory() / "manifest.json"); std::filesystem::rename(directory() / "manifest.json", directory() / "saved");
    file_test::put(directory() / "manifest.json", raw); std::filesystem::remove(directory() / "saved"); EXPECT_FALSE(session->check().ok());
}
TEST_F(RootRecords, UnexpectedParentEntryIsNotIgnored) {
    create(); file_test::put(root.path / "unexpected", "x"); EXPECT_FALSE(session->check().ok()); EXPECT_FALSE(restart().ok());
}
TEST_F(RootRecords, LostExtentOrShortVirginFileDoesNotBecomeARecord) {
    create(); const auto file = path("intent"); const auto original = info(file);
    ASSERT_EQ(::truncate(file.c_str(), 0), 0); EXPECT_EQ(info(file).inode, original.inode); EXPECT_EQ(info(file).blocks, 0);
    EXPECT_FALSE(session->read("intent").ok()); EXPECT_FALSE(restart().ok());
}
TEST_F(RootRecords, PaddedTailTruncationAndHashCorruptionFailReopen) {
    for (unsigned kind = 0; kind < 4; ++kind) {
        file_test::TempRoot fresh; auto opened = platform::linux::open_durable_files(fresh.path); ASSERT_TRUE(opened.ok());
        auto store = std::make_unique<RootJobRecordStore>(std::move(opened.files)); auto job = store->create(plan); ASSERT_TRUE(job.ok());
        ASSERT_TRUE(job.session->put("intent", "payload").ok()); const auto file = fresh.path / ("job-" + plan.scope.reservation_id) / "r000.bin";
        auto raw = file_test::get(file);
        if (kind == 0) { raw.push_back('\0'); } if (kind == 1) { raw.resize(79); }
        if (kind == 2) { raw.back() ^= 1; } if (kind == 3) { raw[11] = '\1'; }
        file_test::put(file, raw); store.reset(); auto fs = platform::linux::open_existing_durable_files(fresh.path); ASSERT_TRUE(fs.ok());
        store = std::make_unique<RootJobRecordStore>(std::move(fs.files)); SCOPED_TRACE(kind); EXPECT_FALSE(store->open(plan).ok());
    }
}
TEST_F(RootRecords, ManifestUnknownDuplicateAndWrongNumericTypesFail) {
    for (unsigned kind = 0; kind < 4; ++kind) {
        file_test::TempRoot fresh; auto fs = file_test::files(fresh.path); auto store = std::make_unique<RootJobRecordStore>(std::move(fs));
        auto job = store->create(plan); ASSERT_TRUE(job.ok()); const auto file = fresh.path / ("job-" + plan.scope.reservation_id) / "manifest.json";
        auto raw = file_test::get(file); auto j = nlohmann::json::parse(raw);
        if (kind == 0) { j["extra"] = 1; } if (kind == 1) { j["version"] = true; } if (kind == 2) { j["scope"]["generation"] = -1; }
        raw = j.dump() + '\n'; if (kind == 3) { raw.insert(1, "\"version\":1,"); }
        file_test::put(file, raw); store.reset(); store = std::make_unique<RootJobRecordStore>(file_test::files(fresh.path));
        SCOPED_TRACE(kind); EXPECT_FALSE(store->open(plan).ok());
    }
}
TEST_F(RootRecords, WriteCutsPreserveEvidenceAndExactRetryDoesNotRewrite) {
    create(); const auto file = path("intent"); const auto inode = info(file).inode;
    io->cut = CutIo::Cut::sync; io->armed = true; EXPECT_FALSE(session->put("intent", "recoverable").ok()); EXPECT_FALSE(session->valid());
    EXPECT_EQ(info(file).inode, inode); const auto writes = io->writes;
    auto opened = owner->open(plan); ASSERT_TRUE(opened.ok()); session = opened.session;
    ASSERT_EQ(session->read("intent").state, RootJobRecordState::complete_bytes); ASSERT_TRUE(session->put("intent", "recoverable").ok());
    EXPECT_EQ(io->writes, writes); EXPECT_EQ(info(file).inode, inode);
}
TEST_F(RootRecords, PartialAndTruncateCutsNeverOverwriteOnRestart) {
    for (const auto cut : {CutIo::Cut::partial, CutIo::Cut::truncate}) {
        file_test::TempRoot fresh; auto hook = std::make_shared<CutIo>(); auto fs = platform::linux::open_durable_files(fresh.path, hook); ASSERT_TRUE(fs.ok());
        auto store = std::make_unique<RootJobRecordStore>(std::move(fs.files)); auto job = store->create(plan); ASSERT_TRUE(job.ok());
        hook->cut = cut; hook->armed = true; EXPECT_FALSE(job.session->put("intent", "not-complete").ok());
        const auto file = fresh.path / ("job-" + plan.scope.reservation_id) / "r000.bin"; const auto raw = file_test::get(file); store.reset(); hook->armed = false;
        fs = platform::linux::open_existing_durable_files(fresh.path, hook); ASSERT_TRUE(fs.ok()); store = std::make_unique<RootJobRecordStore>(std::move(fs.files));
        EXPECT_FALSE(store->open(plan).ok()); EXPECT_EQ(file_test::get(file), raw);
    }
}
TEST_F(RootRecords, CheckedCloseFailureIsNotSuccess) {
    create(); io->cut = CutIo::Cut::close; io->armed = true;
    EXPECT_FALSE(session->put("receipt", "ack-lost").ok()); EXPECT_FALSE(session->valid());
    auto reopened = owner->open(plan); ASSERT_TRUE(reopened.ok()); EXPECT_EQ(reopened.session->read("receipt").payload, "ack-lost");
}
TEST_F(RootRecords, ExpiredOrRevokedOperationCannotWrite) {
    create(); storage::FileOperation op; op.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(session->put("intent", "never", op).error, Error::cancelled);
    auto opened = owner->open(plan); ASSERT_TRUE(opened.ok()); session = opened.session;
    bool allowed = false; op = {}; op.admitted = [](const void* value) noexcept { return *static_cast<const bool*>(value); }; op.admission_context = &allowed;
    EXPECT_EQ(session->put("intent", "never", op).error, Error::cancelled); EXPECT_EQ(file_test::get(path("intent")), std::string(4176, '\0'));
}
TEST_F(RootRecords, ActualProcessDeathKeepsCompleteOrPartialOriginalRecords) {
    owner.reset();
    for (const bool partial : {false, true}) {
        auto current = request(partial ? 2 : 1); const auto pid = ::fork(); ASSERT_GE(pid, 0);
        if (pid == 0) {
            auto hook = std::make_shared<CutIo>(); auto fs = platform::linux::open_durable_files(root.path, hook); if (!fs.ok()) { ::_exit(90); }
            RootJobRecordStore store(std::move(fs.files)); auto job = store.create(current); if (!job.ok()) { ::_exit(91); }
            hook->armed = true; hook->cut = partial ? CutIo::Cut::die : CutIo::Cut::none;
            const auto result = job.session->put("intent", "child-record"); ::_exit(result.ok() ? 0 : 92);
        }
        int status{}; ASSERT_EQ(::waitpid(pid, &status, 0), pid); ASSERT_TRUE(WIFEXITED(status)); EXPECT_EQ(WEXITSTATUS(status), partial ? 73 : 0);
        make(); auto reopened = owner->open(current);
        if (partial) { EXPECT_FALSE(reopened.ok()); } else { ASSERT_TRUE(reopened.ok()); EXPECT_EQ(reopened.session->read("intent").payload, "child-record"); }
        owner.reset();
    }
}
TEST_F(RootRecords, EnvelopeCannotBeTransplantedToAnotherJob) {
    create(); ASSERT_TRUE(session->put("intent", "payload").ok()); const auto raw = file_test::get(path("intent"));
    session.reset(); plan = request(2); create(); file_test::put(path("intent"), raw);
    EXPECT_EQ(session->read("intent").error, Error::recovery_required);
}
TEST_F(RootRecords, RewrittenValidEnvelopeIsDetectedWithinSession) {
    create(); ASSERT_TRUE(session->put("intent", "first").ok()); const auto original = file_test::get(path("intent"));
    // Even a consistent new payload/header hash cannot replace this session's seal.
    auto raw = original; raw.replace(80, 5, "other"); unsigned length{};
    ASSERT_EQ(EVP_Digest(raw.data() + 80, raw.size() - 80, reinterpret_cast<unsigned char*>(raw.data() + 48), &length, EVP_sha256(), nullptr), 1);
    ASSERT_EQ(length, 32U); file_test::put(path("intent"), raw);
    EXPECT_FALSE(session->read("intent").ok()); EXPECT_EQ(file_test::get(path("intent")), raw);
}
TEST_F(RootRecords, RootAndOwnerLockReplacementFailClosed) {
    create(); const auto lock = directory() / "owner.lock";
    std::filesystem::rename(lock, directory() / "old.lock"); file_test::put(lock, ""); std::filesystem::remove(directory() / "old.lock");
    EXPECT_FALSE(session->check().ok());
    owner.reset(); make(); EXPECT_FALSE(owner->open(plan).ok());
}
TEST_F(RootRecords, ParentRenameCannotRedirectReadsIntoAnotherRoot) {
    create(); const auto moved = root.path.string() + "-moved"; std::filesystem::rename(root.path, moved);
    std::filesystem::create_directory(root.path); ::chmod(root.path.c_str(), 0700);
    EXPECT_FALSE(session->check().ok()); owner.reset(); session.reset();
    std::filesystem::remove(root.path); std::filesystem::rename(moved, root.path);
}
TEST_F(RootRecords, ManifestWriteAcknowledgementLossCanOnlyReopenExactJob) {
    owner.reset(); auto control = std::make_shared<file_test::FaultControl>(); control->forward_record_operations = true;
    control->fault = [](std::string_view method, std::string_view path, bool after) -> std::optional<platform::FileError> {
        if (method == "record_write" && path == "manifest.json" && after) { return platform::FileError::io; } return {};
    };
    owner = std::make_unique<RootJobRecordStore>(std::make_unique<file_test::FaultFiles>(file_test::files(root.path), control));
    EXPECT_FALSE(owner->create(plan).ok()); EXPECT_TRUE(std::filesystem::exists(directory() / "manifest.json"));
    control->fault = {}; auto reopened = owner->open(plan); ASSERT_TRUE(reopened.ok()); EXPECT_TRUE(reopened.session->check().ok());
}
TEST_F(RootRecords, AdmissionRevokedAfterPhysicalWriteInvalidatesResult) {
    owner.reset(); bool allowed = true; auto control = std::make_shared<file_test::FaultControl>(); control->forward_record_operations = true;
    owner = std::make_unique<RootJobRecordStore>(std::make_unique<file_test::FaultFiles>(file_test::files(root.path), control)); create();
    control->observe = [&](std::string_view method, std::string_view path, bool after) {
        if (method == "record_write" && path == "r000.bin" && after) { allowed = false; }
    };
    storage::FileOperation op; op.admitted = [](const void* value) noexcept { return *static_cast<const bool*>(value); }; op.admission_context = &allowed;
    EXPECT_EQ(session->put("intent", "written-before-revoke", op).error, Error::cancelled); EXPECT_FALSE(session->valid());
    control->observe = {}; auto reopened = owner->open(plan); ASSERT_TRUE(reopened.ok());
    EXPECT_EQ(reopened.session->read("intent").payload, "written-before-revoke");
}
TEST_F(RootRecords, ExistingInstallContextSlotIdentifiersArePreserved) {
    plan.scope.source_slot = "A"; plan.scope.target_slot = "2root_B.0";
    const storage::ConfigInstallContext context{identifier(21), 1, {{plan.scope.source_slot, std::string(64, 'a'), 0, {}, {}},
        {plan.scope.target_slot, std::string(64, 'b'), 1, plan.scope.installation_operation, plan.scope.job_id}}};
    ASSERT_TRUE(storage::encode_config_install_context(context)); create();
    auto reopened = restart(); ASSERT_TRUE(reopened.ok()); EXPECT_EQ(reopened.session->request().scope, plan.scope);
}
TEST_F(RootRecords, ReadingUnusedBytesDoesNotSyncOrClaimExtentCapacity) {
    create(); const auto before = io->syncs; const auto file = path("intent");
    auto read = session->read("intent"); ASSERT_TRUE(read.ok()); EXPECT_EQ(read.state, RootJobRecordState::unused_bytes); EXPECT_EQ(io->syncs, before);
    const auto old = info(file); const int fd = ::open(file.c_str(), O_RDWR | O_CLOEXEC); ASSERT_GE(fd, 0);
    const auto result = ::fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 8192); const auto closed = ::close(fd);
    ASSERT_EQ(result, 0); ASSERT_EQ(closed, 0); EXPECT_EQ(info(file).size, old.size); ASSERT_EQ(info(file).blocks, 0);
    read = session->read("intent"); ASSERT_TRUE(read.ok()); EXPECT_EQ(read.state, RootJobRecordState::unused_bytes); EXPECT_EQ(io->syncs, before);
    const auto allocated = io->allocations;
    EXPECT_FALSE(session->check().ok()); EXPECT_FALSE(session->valid()); EXPECT_EQ(io->allocations, allocated); EXPECT_EQ(info(file).blocks, 0);
}
TEST_F(RootRecords, ExtraAllocationPastEofCannotHideAHoleInReservedRange) {
    create(); const auto file = path("intent"); const auto old = info(file); const int fd = ::open(file.c_str(), O_RDWR | O_CLOEXEC); ASSERT_GE(fd, 0);
    const auto punched = ::fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, 4096);
    const auto extra = ::fallocate(fd, FALLOC_FL_KEEP_SIZE, 8192, 4096); const auto closed = ::close(fd);
    ASSERT_EQ(punched, 0); ASSERT_EQ(extra, 0); ASSERT_EQ(closed, 0); EXPECT_EQ(info(file).size, old.size); ASSERT_GE(info(file).blocks, old.blocks);
    const auto allocated = io->allocations; EXPECT_FALSE(session->check().ok()); EXPECT_EQ(io->allocations, allocated);
    EXPECT_FALSE(owner->open(plan).ok()); EXPECT_EQ(io->allocations, allocated);
}
}
