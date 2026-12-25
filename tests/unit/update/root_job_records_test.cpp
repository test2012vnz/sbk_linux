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
    void reopen_faults(const std::shared_ptr<file_test::FaultControl>& faults) {
        session.reset(); owner.reset();
        auto opened=platform::linux::open_durable_files(root.path,io); ASSERT_TRUE(opened.ok());
        owner=std::make_unique<RootJobRecordStore>(std::make_unique<file_test::FaultFiles>(std::move(opened.files),faults),4,64U*1024U);
        auto result=owner->open(plan); ASSERT_TRUE(result.ok()); session=std::move(result.session);
    }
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
TEST_F(RootRecords, StrictCaptureVerifiesUnusedCapacityAsOneReadOnlyBatch) {
    create(); ASSERT_TRUE(session->put("intent","first").ok());
    auto faults=std::make_shared<file_test::FaultControl>(); faults->forward_record_operations=true;
    reopen_faults(faults);
    unsigned batches{};
    faults->observe=[&](auto method,auto,bool after){if(method=="verify_unused_records"&&!after){++batches;}};
    const auto syncs=io->syncs,writes=io->writes,allocations=io->allocations;
    const auto captured=session->capture(8320,{},RootJobRecordCapture::verify_unused_extents);
    ASSERT_TRUE(captured.ok()); ASSERT_EQ(captured.records.size(),3U);
    EXPECT_EQ(captured.records[0].payload,"first");
    EXPECT_EQ(captured.records[1].state,RootJobRecordState::unused_bytes);
    EXPECT_EQ(captured.records[2].state,RootJobRecordState::unused_bytes);
    EXPECT_EQ(batches,1U); EXPECT_EQ(io->syncs,syncs); EXPECT_EQ(io->writes,writes); EXPECT_EQ(io->allocations,allocations);
    batches=0; EXPECT_TRUE(session->check().ok()); EXPECT_EQ(batches,1U);
    batches=0;
    const auto retained = session->inspect_retention_binding();
    ASSERT_TRUE(retained.ok());
    EXPECT_TRUE(retained.binding);
    EXPECT_EQ(batches, 1U);
    EXPECT_EQ(io->syncs,syncs); EXPECT_EQ(io->writes,writes); EXPECT_EQ(io->allocations,allocations);
}
TEST_F(RootRecords, RetentionBindingRejectsMutationBeforeUnusedExtentVerification) {
    create();
    auto faults = std::make_shared<file_test::FaultControl>();
    faults->forward_record_operations = true;
    reopen_faults(faults);
    const auto target = path("witness");
    bool injected{};
    faults->observe = [&](auto method, auto, bool after) {
        if (method == "verify_unused_records" && !after && !injected) {
            std::fstream file(target, std::ios::in | std::ios::out | std::ios::binary);
            file.put('x');
            file.close();
            ASSERT_TRUE(file);
            injected = true;
        }
    };
    const auto retained = session->inspect_retention_binding();
    EXPECT_TRUE(injected);
    EXPECT_EQ(retained.error, Error::recovery_required);
    EXPECT_FALSE(retained.binding);
}

TEST_F(RootRecords, PinnedCaptureRechecksBytesAndExtentsWithoutASecondClassificationRead) {
    create();
    ASSERT_TRUE(session->put("intent", "first").ok());
    auto faults = std::make_shared<file_test::FaultControl>();
    faults->forward_record_operations = true;
    reopen_faults(faults);
    const auto full = session->capture(8320, {}, RootJobRecordCapture::verify_unused_extents);
    const auto pinned = session->pin_capture(8320);
    ASSERT_TRUE(full.ok());
    ASSERT_TRUE(pinned.ok() && pinned.pin);
    const auto& snapshot = pinned.pin->snapshot();
    ASSERT_EQ(snapshot.records.size(), full.records.size());
    for (std::size_t i = 0; i < snapshot.records.size(); ++i) {
        EXPECT_EQ(snapshot.records[i].state, full.records[i].state);
        EXPECT_EQ(snapshot.records[i].payload, full.records[i].payload);
    }
    unsigned classification_reads{}, batches{}, comparisons{};
    faults->observe = [&](auto method, auto, bool after) {
        if (after) { return; }
        if (method == "read") { ++classification_reads; }
        if (method == "verify_unused_records") { ++batches; }
        if (method == "verify_record") { ++comparisons; }
    };
    const auto syncs = io->syncs, writes = io->writes, allocations = io->allocations;
    ASSERT_TRUE(session->verify_capture(*pinned.pin).ok());
    EXPECT_EQ(classification_reads, 0U);
    EXPECT_EQ(batches, 1U);
    EXPECT_GE(comparisons, 3U); // Two manifest checks and one complete record.
    EXPECT_EQ(io->syncs, syncs);
    EXPECT_EQ(io->writes, writes);
    EXPECT_EQ(io->allocations, allocations);

    auto altered = file_test::get(path("intent"));
    altered.back() = 'x';
    file_test::put(path("intent"), altered);
    EXPECT_FALSE(session->verify_capture(*pinned.pin).ok());
    EXPECT_FALSE(session->valid());
}

TEST_F(RootRecords, PinnedCaptureRejectsForeignSessionsAndExpiredOperations) {
    create();
    const auto pinned = session->pin_capture(8320);
    ASSERT_TRUE(pinned.ok() && pinned.pin);
    const auto foreign = restart();
    ASSERT_TRUE(foreign.ok());
    EXPECT_EQ(foreign.session->verify_capture(*pinned.pin).error, Error::invalid_request);
    EXPECT_TRUE(foreign.session->valid());
    const auto fresh = foreign.session->pin_capture(8320);
    ASSERT_TRUE(fresh.ok() && fresh.pin);
    const sbk::edge::storage::FileOperation expired{std::chrono::steady_clock::now(), {}, nullptr, nullptr};
    EXPECT_EQ(foreign.session->verify_capture(*fresh.pin, expired).error, Error::cancelled);
    EXPECT_FALSE(foreign.session->valid());
}
TEST_F(RootRecords, StrictCaptureRejectsAChangeAfterZeroReadsBeforeReturningAnyView) {
    create();
    auto faults=std::make_shared<file_test::FaultControl>(); faults->forward_record_operations=true;
    reopen_faults(faults);
    const auto target=path("witness"); bool injected{};
    faults->observe=[&](auto method,auto,bool after){
        if(method=="verify_unused_records"&&!after&&!injected){
            std::fstream file(target,std::ios::in|std::ios::out|std::ios::binary);
            file.put('x'); file.close(); ASSERT_TRUE(file); injected=true;
        }
    };
    const auto captured=session->capture(8320,{},RootJobRecordCapture::verify_unused_extents);
    EXPECT_TRUE(injected); EXPECT_FALSE(captured.ok()); EXPECT_TRUE(captured.records.empty()); EXPECT_FALSE(session->valid());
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
    const auto syncs=io->syncs,allocations=io->allocations;
    const auto snapshot=owner->inspect_inventory();
    ASSERT_TRUE(snapshot.ok());EXPECT_EQ(snapshot.limit,4U);ASSERT_EQ(snapshot.jobs.size(),4U);
    for(const auto& row:snapshot.jobs){EXPECT_TRUE(row.scope);EXPECT_TRUE(row.retention_binding);EXPECT_GT(row.reserved_bytes,0U);}
    EXPECT_EQ(io->syncs,syncs);EXPECT_EQ(io->allocations,allocations);
    EXPECT_EQ(owner->create(request(5)).error, Error::capacity);
    EXPECT_EQ(owner->create(request()).error, Error::conflict);
    EXPECT_EQ(owner->probe_reservation(request(5).scope.reservation_id).error,Error::capacity);
    EXPECT_EQ(owner->probe_reservation(plan.scope.reservation_id).error,Error::conflict);
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(root.path), std::filesystem::directory_iterator{}), 5);
}
TEST_F(RootRecords, RetentionBindingKeepsIdentitiesAndTracksRecordContents) {
    create();
    const auto allocated=session->inventory();
    session.reset();
    const auto before=owner->inspect_inventory();
    ASSERT_TRUE(before.ok());ASSERT_EQ(before.jobs.size(),1U);
    const auto& empty=before.jobs.front().retention_binding;
    ASSERT_TRUE(empty);
    EXPECT_EQ(empty->reservation,allocated.root);
    EXPECT_EQ(empty->reservation_lock,allocated.owner_lock);
    EXPECT_EQ(empty->manifest,allocated.records.front().file);
    {
        auto opened=owner->open(plan);
        ASSERT_TRUE(opened.ok());
        ASSERT_TRUE(opened.session->put("intent","new retained bytes").ok());
    }
    const auto after=owner->inspect_inventory();
    ASSERT_TRUE(after.ok());ASSERT_EQ(after.jobs.size(),1U);
    const auto& written=after.jobs.front().retention_binding;
    ASSERT_TRUE(written);
    auto unchanged=*empty;
    unchanged.records_sha256=written->records_sha256;
    EXPECT_EQ(*written,unchanged);
    EXPECT_NE(written->records_sha256,empty->records_sha256);
    owner.reset();make();
    const auto reopened=owner->inspect_inventory();
    ASSERT_TRUE(reopened.ok());ASSERT_EQ(reopened.jobs.size(),1U);
    EXPECT_EQ(reopened.jobs.front().retention_binding,written);
}
TEST_F(RootRecords, CommittedRetirementResumesAfterProcessExitAtEachMutation) {
    struct Cut { std::string_view method, leaf; };
    const std::array cuts{Cut{"publish", ".retiring"}, Cut{"unlink", "r000.bin"}, Cut{"unlink", "manifest.json"},
        Cut{"unlink", "/owner.lock"}, Cut{"rmdir", ".retiring"}};
    for (const auto& cut:cuts) {
        SCOPED_TRACE(std::string(cut.method) + " " + std::string(cut.leaf));
        file_test::TempRoot fixture;
        const auto wrap=[&](const std::shared_ptr<file_test::FaultControl>& faults) {
            return std::make_unique<RootJobRecordStore>(std::make_unique<file_test::FaultFiles>(
                file_test::files(fixture.path),faults),2);
        };
        auto faults=std::make_shared<file_test::FaultControl>();
        faults->forward_record_operations=true;
        auto job=request(2), kept=request(3);
        kept.scope.generation=2;
        auto store=wrap(faults);
        auto old=store->create(job);
        ASSERT_TRUE(old.ok());
        ASSERT_TRUE(old.session->put("intent","retire this record").ok());
        const auto saved=old.session->inspect_retention_binding();
        ASSERT_TRUE(saved.ok() && saved.binding);
        const RootJobRecordRetirement decision{job.scope.reservation_id,*saved.binding};
        old.session.reset();
        auto live=store->create(kept);
        ASSERT_TRUE(live.ok());
        ASSERT_TRUE(live.session->put("intent","still retained").ok());
        live.session.reset();
        EXPECT_EQ(store->probe_reservation(identifier(4)).error,Error::capacity);
        store.reset();

        const auto child=::fork();
        ASSERT_GE(child,0);
        if (child==0) {
            faults->observe=[&](auto method,auto path,bool after) {
                if (after && method==cut.method && path.ends_with(cut.leaf)) { ::_exit(83); }
            };
            auto worker=wrap(faults);
            const auto outcome=worker->reclaim_retired(decision);
            ::_exit(outcome.ok() ? 84 : 85);
        }
        int status{};
        ASSERT_EQ(::waitpid(child,&status,0),child);
        ASSERT_TRUE(WIFEXITED(status));
        ASSERT_EQ(WEXITSTATUS(status),83);
        store=wrap(faults);
        const auto pending=store->inspect_inventory();
        ASSERT_TRUE(pending.ok());
        const auto row=std::ranges::find(pending.jobs,decision.reservation_id,&RootJobRecordInventoryRow::reservation_id);
        if (cut.method=="rmdir") {
            EXPECT_EQ(row,pending.jobs.end());
        } else {
            ASSERT_NE(row,pending.jobs.end());
            EXPECT_TRUE(row->retiring);
            EXPECT_EQ(pending.jobs.size(),2U);
            EXPECT_EQ(store->probe_reservation(identifier(4)).error,Error::recovery_required);
            EXPECT_EQ(store->create(request(4)).error,Error::recovery_required);
            EXPECT_FALSE(store->open_retained({}).ok());
        }
        {
            const auto replay=store->open_retained({}, {}, std::span(&decision,1));
            ASSERT_TRUE(replay.ok());
            ASSERT_EQ(replay.sessions.size(),1U);
            EXPECT_EQ(replay.sessions.front()->read("intent").payload,"still retained");
        }
        ASSERT_TRUE(store->reclaim_retired(decision).ok());
        EXPECT_TRUE(store->reclaim_retired(decision).ok());
        EXPECT_EQ(store->inspect_inventory().jobs.size(),1U);
        EXPECT_TRUE(store->probe_reservation(identifier(4)).ok());
        EXPECT_TRUE(store->create(request(4)).ok());
    }
}
TEST_F(RootRecords, RetirementRefusesWrongContentBindingAndReplacedDetachedRecord) {
    create();
    ASSERT_TRUE(session->put("intent","original contents").ok());
    const auto observed=session->inspect_retention_binding();
    ASSERT_TRUE(observed.ok() && observed.binding);
    session.reset();
    const RootJobRecordRetirement decision{plan.scope.reservation_id,*observed.binding};
    auto wrong=decision;
    wrong.binding.records_sha256.front()^=1;
    EXPECT_EQ(owner->reclaim_retired(wrong).error,Error::recovery_required);
    ASSERT_TRUE(std::filesystem::exists(directory()/"manifest.json"));

    auto detached=directory();
    detached+=".retiring";
    std::filesystem::rename(directory(),detached);
    file_test::TempRoot backup;
    const auto record=detached/"r000.bin";
    const auto original=file_test::get(record);
    std::filesystem::rename(record,backup.path/"original");
    file_test::put(record,original);
    EXPECT_EQ(owner->reclaim_retired(decision).error,Error::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(detached/"manifest.json"));
    EXPECT_TRUE(std::filesystem::exists(detached/"r001.bin"));
    EXPECT_EQ(file_test::get(record),original);
}
TEST_F(RootRecords, RetirementChecksTheChildLockAgainAfterAcquiringIt) {
    create();
    const auto original=session->inspect_retention_binding();
    ASSERT_TRUE(original.ok() && original.binding);
    const RootJobRecordRetirement decision{plan.scope.reservation_id,*original.binding};
    session.reset();
    owner.reset();
    auto detached=directory();
    detached+=".retiring";
    std::filesystem::rename(directory(),detached);
    file_test::TempRoot saved;
    auto faults=std::make_shared<file_test::FaultControl>();
    faults->forward_record_operations=true;
    faults->observe=[&](auto method,auto path,bool after) {
        if (!after && method=="open_existing_root" && path==detached.filename().string()) {
            std::filesystem::rename(detached/"owner.lock",saved.path/"owner.lock");
            file_test::put(detached/"owner.lock","");
        }
    };
    owner=std::make_unique<RootJobRecordStore>(std::make_unique<file_test::FaultFiles>(file_test::files(root.path),faults));
    EXPECT_EQ(owner->reclaim_retired(decision).error,Error::recovery_required);
    EXPECT_TRUE(std::filesystem::exists(saved.path/"owner.lock"));
    EXPECT_TRUE(std::filesystem::exists(detached/"r000.bin"));
    EXPECT_TRUE(std::filesystem::exists(detached/"manifest.json"));
}
TEST_F(RootRecords, RetainedSessionsCannotWriteOrBeOmittedByAnotherActiveReservation) {
    create(); ASSERT_TRUE(session->put("intent","previous").ok());
    const auto original=session->inventory();
    session.reset();
    auto next=owner->create(request(2)); ASSERT_TRUE(next.ok());
    EXPECT_EQ(owner->open_retained(plan.scope.reservation_id).error,Error::busy);
    auto history=owner->open_retained(next.session->request().scope.reservation_id);
    ASSERT_TRUE(history.ok()); ASSERT_EQ(history.sessions.size(),1U);
    const auto& old=history.sessions.front();
    EXPECT_EQ(old->inventory(),original);
    EXPECT_EQ(old->read("intent").payload,"previous");
    EXPECT_EQ(old->put("intent","previous").error,Error::invalid_request);
    EXPECT_TRUE(next.session->put("intent","new").ok());
    next.session.reset();
    EXPECT_EQ(owner->create(request(3)).error,Error::busy);
    owner->stop();
    EXPECT_FALSE(old->valid());
}
TEST_F(RootRecords, PartialJobCountsAgainstQuotaAndIsNeverRecreated) {
    owner.reset(); make(1, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(owner->create(plan).error, Error::capacity); EXPECT_TRUE(std::filesystem::is_directory(directory()));
    EXPECT_EQ(owner->create(plan).error, Error::conflict); EXPECT_EQ(owner->create(request(2)).error, Error::capacity);
    const auto charged=owner->inspect_inventory();
    ASSERT_TRUE(charged.ok());ASSERT_EQ(charged.jobs.size(),1U);
    EXPECT_EQ(charged.jobs.front().reservation_id,plan.scope.reservation_id);
    EXPECT_FALSE(charged.jobs.front().scope);
    owner.reset(); make(1); EXPECT_FALSE(owner->open(plan).ok());
}
TEST_F(RootRecords, InventoryKeepsAReplacedSlotChargedWithoutClaimingItsResources) {
    create();EXPECT_EQ(owner->inspect_inventory().error,Error::busy);
    EXPECT_EQ(owner->open_retained({}).error,Error::busy);
    const auto receipt=path("receipt");
    const auto original=file_test::get(receipt);
    session.reset();
    const file_test::TempRoot backup;
    const auto held=backup.path/"original";
    std::filesystem::rename(receipt,held);
    file_test::put(receipt,original);
    const auto snapshot=owner->inspect_inventory();
    ASSERT_TRUE(snapshot.ok());ASSERT_EQ(snapshot.jobs.size(),1U);
    EXPECT_FALSE(snapshot.jobs.front().scope);
    EXPECT_FALSE(snapshot.jobs.front().retention_binding);
    EXPECT_TRUE(std::filesystem::exists(receipt));
    EXPECT_EQ(owner->open_retained({}).sessions.size(),1U); // Manifest is readable. The replaced slot still fails capture.
    storage::FileOperation expired;expired.deadline=std::chrono::steady_clock::now();
    EXPECT_EQ(owner->inspect_inventory(expired).error,Error::cancelled);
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
