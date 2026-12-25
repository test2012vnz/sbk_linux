#include "support/durable_test_support.hpp"
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <functional>
#include <linux/falloc.h>
#include <sys/wait.h>
#include <utility>

namespace {
using namespace file_test;
using sbk::edge::platform::linux::open_durable_files;
using sbk::edge::platform::linux::open_existing_durable_files;
using sbk::edge::platform::linux::LinuxFileIo;

TEST(DurableFiles, RoundTripExclusiveCreateAndReadCeiling) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->create_directory("stage").ok());
    ASSERT_TRUE(fs->write_new("stage/data.json", "abcdef").ok());
    EXPECT_EQ(fs->write_new("stage/data.json", "overwrite").error, FileError::exists);
    EXPECT_EQ(fs->read("stage/data.json", 6).bytes, "abcdef");
    EXPECT_EQ(fs->read("stage/data.json", 5).error, FileError::limit);
    EXPECT_TRUE(fs->read("stage/data.json", 5).bytes.empty());
    EXPECT_TRUE(fs->sync_directory("stage").ok()); EXPECT_TRUE(fs->sync_directory("").ok());
    EXPECT_GT(fs->space().available_bytes, 0U);
}
TEST(DurableFiles, ExclusiveOwnerAndReleaseDoNotUnlinkLock) {
    TempRoot root;
    { auto first = files(root.path); EXPECT_EQ(open_durable_files(root.path).error, FileError::locked); }
    EXPECT_TRUE(std::filesystem::is_regular_file(root.path / "owner.lock"));
    EXPECT_TRUE(open_durable_files(root.path).ok());
}
TEST(DurableFiles, NewDirectoryKeepsPrivateExecuteBitsUnderIpcUmaskWithoutRepairingExistingPaths) {
    TempRoot root;auto fs=files(root.path);
    std::filesystem::create_directory(root.path/"existing");ASSERT_EQ(::chmod((root.path/"existing").c_str(),0755),0);
    struct Mask {mode_t previous{::umask(0177)};~Mask(){::umask(previous);}} mask;
    ASSERT_TRUE(fs->create_directory("generations").ok());ASSERT_TRUE(fs->create_directory("generations/stage").ok());
    ASSERT_TRUE(fs->write_new("generations/stage/data.json","{}\n").ok());
    EXPECT_TRUE(fs->sync_directory("generations/stage").ok());
    struct stat info{};ASSERT_EQ(::stat((root.path/"generations/stage").c_str(),&info),0);EXPECT_EQ(info.st_mode&07777U,0700U);
    EXPECT_EQ(fs->create_directory("existing").error,FileError::exists);
    ASSERT_EQ(::stat((root.path/"existing").c_str(),&info),0);EXPECT_EQ(info.st_mode&07777U,0755U);
    EXPECT_EQ(fs->create_directory("existing/child").error,FileError::unsafe);EXPECT_FALSE(std::filesystem::exists(root.path/"existing/child"));
}
TEST(DurableFiles, ExistingOpenNeverCreatesMissingRootOrLock) {
    TempRoot root;
    EXPECT_EQ(open_existing_durable_files(root.path).error,FileError::missing);
    EXPECT_TRUE(std::filesystem::is_empty(root.path));
    EXPECT_EQ(open_existing_durable_files(root.path/"missing").error,FileError::missing);
    EXPECT_FALSE(std::filesystem::exists(root.path/"missing"));
}
TEST(DurableFiles, ChildRootCreatesExclusivePrivateOwnerAndReopensWithoutMutation) {
    TempRoot root;auto parent=files(root.path);
    struct Mask {mode_t previous{::umask(0177)};~Mask(){::umask(previous);}} mask;
    auto first=parent->open_root("branch",FileRootMode::create);ASSERT_TRUE(first.ok());ASSERT_TRUE(first.files);
    EXPECT_EQ(parent->open_root("branch",FileRootMode::create).error,FileError::exists);
    EXPECT_EQ(parent->open_root("branch",FileRootMode::existing).error,FileError::locked);
    ASSERT_TRUE(first.files->write_new("data","source bytes").ok());first.files.reset();
    auto reopened=parent->open_root("branch",FileRootMode::existing);ASSERT_TRUE(reopened.ok());ASSERT_TRUE(reopened.files);
    EXPECT_EQ(reopened.files->read("data",32).bytes,"source bytes");parent.reset();
    EXPECT_TRUE(reopened.files->check_root().ok());
    EXPECT_TRUE(open_existing_durable_files(root.path).ok());
}
TEST(DurableFiles, ChildExistingRootNeverCreatesMissingDirectoryOrOwnerLock) {
    TempRoot root;auto parent=files(root.path);
    EXPECT_EQ(parent->open_root("missing",FileRootMode::existing).error,FileError::missing);
    EXPECT_FALSE(std::filesystem::exists(root.path/"missing"));ASSERT_TRUE(parent->create_directory("incomplete").ok());
    EXPECT_EQ(parent->open_root("incomplete",FileRootMode::existing).error,FileError::missing);
    EXPECT_FALSE(std::filesystem::exists(root.path/"incomplete/owner.lock"));
    EXPECT_EQ(parent->open_root("incomplete",FileRootMode::create).error,FileError::exists);
    for(const std::string_view name:{"", ".", "..", "../escape", "a/b", "/absolute", "owner.lock"}) {
        EXPECT_EQ(parent->open_root(name,FileRootMode::create).error,FileError::invalid_path)<<name;
    }
    std::filesystem::create_symlink(root.path/"incomplete",root.path/"link");
    EXPECT_EQ(parent->open_root("link",FileRootMode::existing).error,FileError::unsafe);
}
class ChildRootSyncIo final : public LinuxFileIo {
public:
    unsigned calls{},fail_at{};
    std::function<void(unsigned)> observe;
    int sync(int fd) override {
        ++calls;if(observe){observe(calls);}if(calls==fail_at){errno=EIO;return -1;}return LinuxFileIo::sync(fd);
    }
};
TEST(DurableFiles, ChildRootSyncFailureLeavesUnselectedDirectoryAndNeverReportsSuccess) {
    TempRoot root;auto io=std::make_shared<ChildRootSyncIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    for(unsigned failed=1;failed<=4;++failed) {
        const auto name="branch"+std::to_string(failed);io->calls=0;io->fail_at=failed;
        const auto child=opened.files->open_root(name,FileRootMode::create);
        EXPECT_EQ(child.error,FileError::io);EXPECT_FALSE(child.files);EXPECT_EQ(io->calls,failed);
        EXPECT_TRUE(std::filesystem::is_directory(root.path/name));EXPECT_TRUE(std::filesystem::is_regular_file(root.path/name/"owner.lock"));
        EXPECT_EQ(opened.files->open_root(name,FileRootMode::create).error,FileError::exists);
        io->fail_at=0;io->calls=0;auto existing=opened.files->open_root(name,FileRootMode::existing);
        ASSERT_TRUE(existing.ok());EXPECT_EQ(io->calls,0U); // Existing never repairs or syncs.
    }
}
TEST(DurableFiles, ChildCreateUsesPinnedParentAndRejectsContainerReplacementDuringSync) {
    TempRoot base;const auto root=base.path/"container";std::filesystem::create_directory(root);ASSERT_EQ(::chmod(root.c_str(),0700),0);
    auto io=std::make_shared<ChildRootSyncIo>();auto opened=open_durable_files(root,io);ASSERT_TRUE(opened.ok());
    io->observe=[&](unsigned call){if(call==1){std::filesystem::rename(root,base.path/"old");std::filesystem::create_directory(root);ASSERT_EQ(::chmod(root.c_str(),0700),0);}};
    const auto rejected=opened.files->open_root("branch",FileRootMode::create);EXPECT_EQ(rejected.error,FileError::unsafe);EXPECT_FALSE(rejected.files);
    EXPECT_TRUE(std::filesystem::is_regular_file(base.path/"old/branch/owner.lock"));EXPECT_TRUE(std::filesystem::is_empty(root));
}
TEST(DurableFiles, ExistingOpenPinsExclusiveSafeLockAndDetectsReplacement) {
    TempRoot root;
    { auto owner=files(root.path); EXPECT_EQ(open_existing_durable_files(root.path).error,FileError::locked); }
    auto existing=open_existing_durable_files(root.path); ASSERT_TRUE(existing.ok());
    std::filesystem::rename(root.path/"owner.lock",root.path/"old.lock");
    put(root.path/"owner.lock",""); EXPECT_EQ(existing.files->check_root().error,FileError::unsafe);
    existing.files.reset(); std::filesystem::remove(root.path/"owner.lock");
    std::filesystem::create_symlink(root.path/"old.lock",root.path/"owner.lock");
    EXPECT_EQ(open_existing_durable_files(root.path).error,FileError::unsafe);
    EXPECT_TRUE(std::filesystem::is_symlink(root.path/"owner.lock"));
    std::filesystem::remove(root.path/"owner.lock");
    ASSERT_EQ(::mkfifo((root.path/"owner.lock").c_str(),0600),0);
    EXPECT_EQ(open_existing_durable_files(root.path).error,FileError::unsafe);
    EXPECT_TRUE(std::filesystem::is_fifo(root.path/"owner.lock"));
}
TEST(DurableFiles, RejectsTraversalAndReservedLockName) {
    TempRoot root; auto fs = files(root.path);
    for (const std::string path : {"", "../escape", "/absolute", "a//b", "a/../b", "a/", ".", "a/./b", "owner.lock", "UPPER"}) {
        EXPECT_EQ(fs->write_new(path, "x").error, FileError::invalid_path) << path;
    }
    EXPECT_EQ(fs->read(std::string("nul\0name", 8), 1).error, FileError::invalid_path);
    EXPECT_EQ(fs->read("missing", 0).error, FileError::limit);
}
TEST(DurableFiles, RefusesSymlinkHardlinkFifoAndUnsafeMode) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->write_new("data", "safe").ok());
    std::filesystem::create_symlink(root.path / "data", root.path / "link");
    EXPECT_EQ(fs->read("link", 16).error, FileError::unsafe);
    EXPECT_EQ(fs->remove_file("link").error, FileError::unsafe);
    std::filesystem::create_hard_link(root.path / "data", root.path / "hard");
    EXPECT_EQ(fs->read("hard", 16).error, FileError::unsafe);
    std::filesystem::remove(root.path / "hard");
    ASSERT_EQ(::mkfifo((root.path / "fifo").c_str(), 0600), 0);
    EXPECT_EQ(fs->read("fifo", 16).error, FileError::unsafe);
    ASSERT_EQ(::chmod((root.path / "data").c_str(), 0644), 0);
    EXPECT_EQ(fs->read("data", 16).error, FileError::unsafe);
}
TEST(DurableFiles, RefusesUnsafeRootAncestorsAndLockObjects) {
    TempRoot root;
    std::filesystem::create_symlink(root.path, root.path / "link");
    EXPECT_FALSE(open_durable_files(root.path / "link").ok());
    EXPECT_EQ(open_durable_files("relative").error, FileError::invalid_path);
    ASSERT_EQ(::chmod(root.path.c_str(), 0755), 0);
    EXPECT_EQ(open_durable_files(root.path).error, FileError::unsafe);
    ASSERT_EQ(::chmod(root.path.c_str(), 0700), 0);
    ASSERT_EQ(::mkfifo((root.path / "owner.lock").c_str(), 0600), 0);
    EXPECT_EQ(open_durable_files(root.path).error, FileError::unsafe);
}
TEST(DurableFiles, DetectsReplacedRootAndLockInode) {
    TempRoot parent; const auto root = parent.path / "private";
    std::filesystem::create_directory(root); ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
    auto fs = files(root);
    std::filesystem::rename(root, parent.path / "old");
    std::filesystem::create_directory(root); ASSERT_EQ(::chmod(root.c_str(), 0700), 0);
    EXPECT_EQ(fs->write_new("data", "x").error, FileError::unsafe);
    fs.reset(); auto replaced = files(root);
    std::filesystem::rename(root / "owner.lock", root / "old.lock");
    put(root / "owner.lock", "");
    EXPECT_EQ(replaced->check_root().error, FileError::unsafe);
}
TEST(DurableFiles, PublishDoesNotReplaceExistingDirectoryAndReplaceIsAtomic) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->create_directory("source").ok()); ASSERT_TRUE(fs->create_directory("dest").ok());
    EXPECT_EQ(fs->publish_directory("source", "dest").error, FileError::exists);
    ASSERT_TRUE(fs->remove_directory("dest").ok()); ASSERT_TRUE(fs->publish_directory("source", "dest").ok());
    ASSERT_TRUE(fs->write_new("old", "old").ok()); ASSERT_TRUE(fs->write_new("temp", "new").ok());
    ASSERT_TRUE(fs->replace_file("temp", "old").ok()); EXPECT_EQ(fs->read("old", 8).bytes, "new");
    EXPECT_TRUE(fs->sync_directory("").ok());
}
class ShortIo final : public LinuxFileIo {
public:
    unsigned writes{}, reads{}, syncs{}; bool fail_close{}, zero_write{}, persistent_interrupt{}, early_eof{};
    std::ptrdiff_t write(int fd, const char* bytes, std::size_t count) override {
        if (persistent_interrupt || writes++ == 0) { errno = EINTR; return -1; }
        if (zero_write) { return 0; }
        return LinuxFileIo::write(fd, bytes, std::min(count, std::size_t{2}));
    }
    std::ptrdiff_t read(int fd, char* bytes, std::size_t count) override {
        if (reads++ == 0) { errno = EINTR; return -1; }
        if (early_eof) { return 0; }
        return LinuxFileIo::read(fd, bytes, std::min(count, std::size_t{2}));
    }
    int sync(int fd) override { if (syncs++ == 0) { errno = EINTR; return -1; } return LinuxFileIo::sync(fd); }
    int close(int fd) override { const auto r = LinuxFileIo::close(fd); if (fail_close) { errno = EIO; return -1; } return r; }
};
TEST(DurableFiles, HandlesShortIoAndInterruptedSync) {
    TempRoot root; auto io = std::make_shared<ShortIo>(); auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok()); EXPECT_TRUE(opened.files->write_new("data", "abcdefgh").ok());
    EXPECT_EQ(opened.files->read("data", 8).bytes, "abcdefgh"); EXPECT_GT(io->writes, 2U); EXPECT_GT(io->reads, 2U);
}
TEST(DurableFiles, ZeroWriteCloseErrorAndInterruptBudgetDoNotLeavePartialFile) {
    for (const int mode : {0, 1, 2}) {
        TempRoot root; auto io = std::make_shared<ShortIo>();
        io->zero_write = mode == 0; io->fail_close = mode == 1; io->persistent_interrupt = mode == 2;
        auto opened = open_durable_files(root.path, io); ASSERT_TRUE(opened.ok());
        EXPECT_EQ(opened.files->write_new("data", "abcdef").error, FileError::io);
        EXPECT_FALSE(std::filesystem::exists(root.path / "data"));
    }
}
TEST(DurableFiles, ListingHasCeilingAndNoPartialResult) {
    TempRoot root; auto fs = files(root.path);
    ASSERT_TRUE(fs->write_new("one", "1").ok()); ASSERT_TRUE(fs->write_new("two", "2").ok());
    const auto result = fs->list("", 1); EXPECT_EQ(result.error, FileError::limit); EXPECT_TRUE(result.entries.empty());
    EXPECT_EQ(fs->list("", 257).error, FileError::limit);
}
TEST(DurableFiles, UnexpectedEofDoesNotReturnSuccessfulPartialBytes) {
    TempRoot root; put(root.path / "data", "abcdef");
    auto io = std::make_shared<ShortIo>(); io->early_eof = true; auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok()); const auto result = opened.files->read("data", 64);
    EXPECT_EQ(result.error, FileError::io); EXPECT_TRUE(result.bytes.empty());
}

TEST(DurableFiles, ReadIntoUsesCallerBufferAndHonorsLimitsAndTypes) {
    TempRoot root;
    auto io = std::make_shared<ShortIo>();
    auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok());
    put(root.path / "data", "abcdef");
    put(root.path / "empty", "");
    std::array<char, 8> buffer{};
    buffer.fill('!');
    EXPECT_EQ(opened.files->read_into("data", std::span{buffer}.first(5)).error, FileError::limit);
    EXPECT_EQ(io->reads, 0U);
    const auto result = opened.files->read_into("data", buffer);
    ASSERT_TRUE(result.ok());
    EXPECT_EQ(result.bytes, 6U);
    EXPECT_EQ(std::string_view(buffer.data(), buffer.size()), "abcdef!!");
    EXPECT_GT(io->reads, 3U);
    EXPECT_EQ(opened.files->read_into("empty", buffer).bytes, 0U);
    EXPECT_EQ(opened.files->read_into("data", {}).error, FileError::limit);
    EXPECT_EQ(opened.files->read_into("../data", buffer).error, FileError::invalid_path);
    std::filesystem::create_symlink(root.path / "data", root.path / "link");
    EXPECT_EQ(opened.files->read_into("link", buffer).error, FileError::unsafe);
    ASSERT_EQ(::mkfifo((root.path / "fifo").c_str(), 0600), 0);
    EXPECT_EQ(opened.files->read_into("fifo", buffer).error, FileError::unsafe);
}

TEST(DurableFiles, ReadIntoReturnsNoLengthAfterShortReadOrCloseFailure) {
    TempRoot root;
    put(root.path / "data", "abcdef");
    auto io = std::make_shared<ShortIo>();
    auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok());
    std::array<char, 6> buffer{};
    io->early_eof = true;
    const auto short_read = opened.files->read_into("data", buffer);
    EXPECT_EQ(short_read.error, FileError::io);
    EXPECT_EQ(short_read.bytes, 0U);
    io->early_eof = false;
    io->fail_close = true;
    const auto failed_close = opened.files->read_into("data", buffer);
    EXPECT_EQ(failed_close.error, FileError::io);
    EXPECT_EQ(failed_close.bytes, 0U);
}
class AllocationIo final : public LinuxFileIo {
public:
    int allocation_error{},create_error{};
    unsigned allocations{},fail_at{};
    int allocate(int fd,std::uint64_t bytes) override {
        if (allocations++==fail_at && allocation_error) { errno=allocation_error; return -1; }
        return LinuxFileIo::allocate(fd,bytes);
    }
    int create_reserved(int directory,const char* leaf) override {
        if (create_error) { errno=create_error; return -1; }
        return LinuxFileIo::create_reserved(directory,leaf);
    }
};
TEST(DurableFilesReservation, ReservesRealFilesBeforeAnyPayloadAndEnforcesBoundaries) {
    TempRoot root; auto fs=files(root.path);
    ASSERT_TRUE(fs->create_directory("stage").ok());
    const std::array<FileAllocation,2> allocation{{{"stage/a",8192},{"stage/b",3}}};
    auto reserved=fs->reserve_new_files(allocation,0);
    ASSERT_TRUE(reserved.ok()); ASSERT_TRUE(reserved.files);
    struct stat info{}; ASSERT_EQ(::stat((root.path/"stage/a").c_str(),&info),0);
    EXPECT_EQ(info.st_size,8192); EXPECT_GT(info.st_blocks,0);
    EXPECT_EQ(fs->write_new("stage/a","overwrite").error,FileError::exists);
    EXPECT_EQ(reserved.files->finish().error,FileError::limit);
    const std::string payload(8192,'x');
    EXPECT_EQ(reserved.files->append("stage/missing",std::span{payload.data(),1}).error,FileError::invalid_path);
    ASSERT_TRUE(reserved.files->append("stage/a",payload).ok());
    const std::string short_bytes="abc";
    ASSERT_TRUE(reserved.files->append("stage/b",short_bytes).ok());
    EXPECT_EQ(reserved.files->append("stage/b",std::span{payload.data(),1}).error,FileError::limit);
    ASSERT_TRUE(reserved.files->finish().ok());
    EXPECT_EQ(get(root.path/"stage/a"),payload); EXPECT_EQ(get(root.path/"stage/b"),"abc");
    EXPECT_EQ(reserved.files->discard().error,FileError::exists);
}
TEST(DurableFilesReservation, RewritesLargeAllocatedChildWithoutCreatingOrAllocating) {
    TempRoot root;
    auto io = std::make_shared<AllocationIo>();
    auto opened = open_durable_files(root.path, io);
    ASSERT_TRUE(opened.ok());
    constexpr std::size_t capacity = 2 * reserved_chunk_bytes;
    const std::array wanted{FileAllocation{"future", capacity}};
    auto reserved = opened.files->reserve_new_files(wanted, 0);
    ASSERT_TRUE(reserved.ok());
    ASSERT_TRUE(reserved.files);
    const std::string initial(reserved_chunk_bytes, '\0');
    ASSERT_TRUE(reserved.files->append("future", initial).ok());
    ASSERT_TRUE(reserved.files->append("future", initial).ok());
    ASSERT_TRUE(reserved.files->finish().ok());
    ASSERT_TRUE(opened.files->sync_directory("").ok());
    reserved.files.reset();
    const auto entries = opened.files->list("", 2);
    ASSERT_TRUE(entries.ok());
    const auto found = std::ranges::find(entries.entries, "future", &FileEntry::name);
    ASSERT_NE(found, entries.entries.end());
    EXPECT_TRUE(opened.files->verify_allocated_file(*found).ok());
    const auto allocations = io->allocations;
    io->fail_at = allocations;
    io->create_error = io->allocation_error = ENOSPC;
    const std::string payload(reserved_chunk_bytes + 123, 'y');
    ASSERT_TRUE(opened.files->write_allocated_file(*found, payload).ok());
    EXPECT_EQ(io->allocations, allocations);
    EXPECT_EQ(get(root.path / "future"), payload);
    const FileEntry consumed{"future", false, payload.size(), found->identity};
    const auto published = opened.files->list("", 2);
    ASSERT_TRUE(published.ok());
    EXPECT_NE(std::ranges::find(published.entries, consumed), published.entries.end());
    EXPECT_TRUE(opened.files->write_allocated_file(consumed, payload).ok());
    EXPECT_EQ(io->allocations, allocations);
}
TEST(DurableFilesReservation, OwnsRootLeaseAfterOriginalAdapterIsDestroyed) {
    TempRoot root; auto fs=files(root.path);
    const std::array<FileAllocation,1> allocation{{{"data",1}}};
    auto reserved=fs->reserve_new_files(allocation,0); ASSERT_TRUE(reserved.ok());
    const auto identity=fs->root_identity(); ASSERT_TRUE(identity.ok()); EXPECT_NE(identity.identity.inode,0U);
    fs.reset(); EXPECT_EQ(open_durable_files(root.path).error,FileError::locked);
    const std::string payload="x";
    ASSERT_TRUE(reserved.files->append("data",payload).ok()); ASSERT_TRUE(reserved.files->finish().ok());
    reserved.files.reset(); EXPECT_TRUE(open_durable_files(root.path).ok());
}
TEST(DurableFilesReservation, InvalidAllocationSetsHaveNoEffects) {
    TempRoot root; auto fs=files(root.path);
    std::vector<FileAllocation> allocation{{"data",1},{"data",1}};
    EXPECT_EQ(fs->reserve_new_files(allocation,0).error,FileError::invalid_path);
    allocation={{"../escape",1}}; EXPECT_EQ(fs->reserve_new_files(allocation,0).error,FileError::invalid_path);
    allocation={{"data",reserved_bytes_limit+1}}; EXPECT_EQ(fs->reserve_new_files(allocation,0).error,FileError::limit);
    allocation={{"data",0}}; EXPECT_EQ(fs->reserve_new_files(allocation,0).error,FileError::limit);
    allocation.assign(reserved_file_limit+1,{"data",1});
    EXPECT_EQ(fs->reserve_new_files(allocation,0).error,FileError::limit);
    EXPECT_EQ(fs->list("",4).entries.size(),1U);
}
TEST(DurableFilesReservation, AllocationFailuresKeepPartialOwnershipForSafeDiscard) {
    for (const int error:{ENOSPC,EOPNOTSUPP}) {
        TempRoot root; auto io=std::make_shared<AllocationIo>(); io->allocation_error=error;
        auto opened=open_durable_files(root.path,io); ASSERT_TRUE(opened.ok());
        const std::array<FileAllocation,1> allocation{{{"data",4096}}};
        auto reserved=opened.files->reserve_new_files(allocation,0);
        EXPECT_EQ(reserved.error,error==ENOSPC?FileError::no_space:FileError::unsupported);
        ASSERT_TRUE(reserved.files); ASSERT_TRUE(reserved.files->discard().ok());
        EXPECT_FALSE(std::filesystem::exists(root.path/"data"));
    }
}
TEST(DurableFilesReservation, FloorIsCheckedAfterActualAllocationAndExistingFileIsUntouched) {
    TempRoot root; auto fs=files(root.path);
    const std::array<FileAllocation,1> allocation{{{"data",4096}}};
    auto reserved=fs->reserve_new_files(allocation,UINT64_MAX);
    EXPECT_EQ(reserved.error,FileError::no_space); ASSERT_TRUE(reserved.files);
    EXPECT_EQ(std::filesystem::file_size(root.path/"data"),4096U);
    ASSERT_TRUE(reserved.files->discard().ok());
    put(root.path/"data","keep");
    EXPECT_EQ(fs->reserve_new_files(allocation,0).error,FileError::exists);
    EXPECT_EQ(get(root.path/"data"),"keep");
}
TEST(DurableFilesReservation, InodeCreationFailureDoesNotReturnSuccessfulReservation) {
    TempRoot root; auto io=std::make_shared<AllocationIo>(); io->create_error=ENOSPC;
    auto opened=open_durable_files(root.path,io); ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> allocation{{{"data",4096}}};
    auto reserved=opened.files->reserve_new_files(allocation,0);
    EXPECT_EQ(reserved.error,FileError::no_space); EXPECT_FALSE(std::filesystem::exists(root.path/"data"));
    ASSERT_TRUE(reserved.files); EXPECT_TRUE(reserved.files->discard().ok());
}
TEST(DurableFilesReservation, ReplacementAndHardlinkPreventWriteAndDiscard) {
    for (const bool hardlink:{false,true}) {
        TempRoot root; auto fs=files(root.path);
        const std::array<FileAllocation,1> allocation{{{"data",1}}};
        auto reserved=fs->reserve_new_files(allocation,0); ASSERT_TRUE(reserved.ok());
        if (hardlink) { std::filesystem::create_hard_link(root.path/"data",root.path/"extra"); }
        else { std::filesystem::rename(root.path/"data",root.path/"old"); put(root.path/"data","keep"); }
        const std::string bytes="x";
        EXPECT_EQ(reserved.files->append("data",bytes).error,FileError::unsafe);
        EXPECT_EQ(reserved.files->discard().error,FileError::unsafe);
        EXPECT_TRUE(std::filesystem::exists(root.path/"data"));
        if (!hardlink) { EXPECT_EQ(get(root.path/"data"),"keep"); }
    }
}
TEST(DurableFilesReservation, ParentReplacementCannotRedirectWriteOrCleanup) {
    TempRoot root; auto fs=files(root.path); ASSERT_TRUE(fs->create_directory("stage").ok());
    const std::array<FileAllocation,1> allocation{{{"stage/data",1}}};
    auto reserved=fs->reserve_new_files(allocation,0); ASSERT_TRUE(reserved.ok());
    std::filesystem::rename(root.path/"stage",root.path/"old");
    ASSERT_TRUE(fs->create_directory("stage").ok()); put(root.path/"stage/data","keep");
    const std::string bytes="x";
    EXPECT_EQ(reserved.files->append("stage/data",bytes).error,FileError::unsafe);
    EXPECT_EQ(reserved.files->discard().error,FileError::unsafe);
    EXPECT_EQ(get(root.path/"stage/data"),"keep");
}
TEST(DurableFilesReservation, ShortIoAndSyncInterruptsAreHandledAndCloseFailureIsReported) {
    for (const bool close_failure:{false,true}) {
        TempRoot root; auto io=std::make_shared<ShortIo>(); io->fail_close=close_failure;
        auto opened=open_durable_files(root.path,io); ASSERT_TRUE(opened.ok());
        const std::array<FileAllocation,1> allocation{{{"data",8}}};
        auto reserved=opened.files->reserve_new_files(allocation,0); ASSERT_TRUE(reserved.ok());
        const std::string bytes="abcdefgh"; ASSERT_TRUE(reserved.files->append("data",bytes).ok());
        EXPECT_EQ(reserved.files->finish().error,close_failure?FileError::io:FileError::none);
        EXPECT_EQ(get(root.path/"data"),bytes);
    }
}
TEST(DurableFilesReservation, CancellationStopsFurtherWritesAndDestructorLeavesEvidence) {
    TempRoot root; auto fs=files(root.path);
    const std::array<FileAllocation,1> allocation{{{"data",1}}};
    auto reserved=fs->reserve_new_files(allocation,0); ASSERT_TRUE(reserved.ok());
    const FileWork denied{[](const void*) noexcept{return false;},nullptr};
    const std::string bytes="x";
    EXPECT_EQ(reserved.files->append("data",bytes,denied).error,FileError::cancelled);
    EXPECT_EQ(reserved.files->append("data",bytes).error,FileError::cancelled);
    reserved.files.reset(); EXPECT_TRUE(std::filesystem::exists(root.path/"data"));
    const std::array<FileAllocation,1> next{{{"next",1}}};
    EXPECT_EQ(fs->reserve_new_files(next,0,denied).error,FileError::cancelled);
    EXPECT_FALSE(std::filesystem::exists(root.path/"next"));
}
TEST(DurableFilesReservation, ExistingConfirmationAllocatesAndSyncsWithoutPayloadWriteOrDiscard) {
    TempRoot root; auto io=std::make_shared<ShortIo>(); auto opened=open_durable_files(root.path,io); ASSERT_TRUE(opened.ok());
    put(root.path/"data","keep");
    const std::array<FileAllocation,1> allocation{{{"data",4}}};
    auto confirmed=opened.files->confirm_existing_files(allocation,0); ASSERT_TRUE(confirmed.ok()); ASSERT_TRUE(confirmed.files);
    const std::string overwrite="xxxx";
    EXPECT_EQ(confirmed.files->append("data",overwrite).error,FileError::unsupported);
    EXPECT_EQ(confirmed.files->discard().error,FileError::unsupported);
    EXPECT_TRUE(confirmed.files->finish().ok()); EXPECT_EQ(io->writes,0U); EXPECT_EQ(get(root.path/"data"),"keep");
}
TEST(DurableFilesReservation, ExistingConfirmationRefusesMissingWrongSizeLinksAndAllocationFailure) {
    TempRoot root; auto io=std::make_shared<AllocationIo>(); auto opened=open_durable_files(root.path,io); ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> allocation{{{"data",4}}};
    EXPECT_EQ(opened.files->confirm_existing_files(allocation,0).error,FileError::missing);
    EXPECT_FALSE(std::filesystem::exists(root.path/"data"));
    put(root.path/"data","keep-long"); EXPECT_EQ(opened.files->confirm_existing_files(allocation,0).error,FileError::limit);
    EXPECT_EQ(get(root.path/"data"),"keep-long");
    put(root.path/"data","keep"); std::filesystem::create_hard_link(root.path/"data",root.path/"link");
    EXPECT_EQ(opened.files->confirm_existing_files(allocation,0).error,FileError::unsafe);
    std::filesystem::remove(root.path/"link"); io->allocation_error=ENOSPC;
    auto failed=opened.files->confirm_existing_files(allocation,0); EXPECT_EQ(failed.error,FileError::no_space); ASSERT_TRUE(failed.files);
    EXPECT_EQ(failed.files->discard().error,FileError::unsupported); EXPECT_EQ(get(root.path/"data"),"keep");
}
FileNodeId observed_node(const std::filesystem::path& path) {
    struct stat info{};if(::stat(path.c_str(),&info)!=0){throw std::runtime_error("fixture node");}
    return {static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino)};
}
class RecordIo final : public LinuxFileIo {
public:
    unsigned allocations{},reads{},writes{},truncates{},syncs{};
    unsigned fail_sync{},truncate_interrupts{};int truncate_error{};bool fail_close{},read_eof{};
    std::size_t max_read_bytes{};
    std::vector<FileNodeId> synced;
    FileError mapping_error{FileError::none};
    std::function<void()> before_write,before_truncate,after_read;
    std::function<void(unsigned)> after_sync;
    int allocate(int fd,std::uint64_t bytes) override {++allocations;return LinuxFileIo::allocate(fd,bytes);}
    std::ptrdiff_t read(int fd,char* bytes,std::size_t count) override {
        ++reads;
        if(read_eof){return 0;}
        const auto result=LinuxFileIo::read(fd,bytes,max_read_bytes?std::min(count,max_read_bytes):count);
        auto callback=std::move(after_read);
        if(callback){callback();}
        return result;
    }
    std::ptrdiff_t write(int fd,const char* bytes,std::size_t count) override {
        ++writes;auto callback=std::move(before_write);if(callback){callback();}return LinuxFileIo::write(fd,bytes,count);
    }
    int truncate(int fd,std::uint64_t bytes) override {
        ++truncates;auto callback=std::move(before_truncate);if(callback){callback();}
        if(truncate_interrupts){--truncate_interrupts;errno=EINTR;return -1;}
        if(truncate_error){errno=truncate_error;return -1;}return LinuxFileIo::truncate(fd,bytes);
    }
    int sync(int fd) override {
        struct stat info{};if(::fstat(fd,&info)!=0){return -1;}
        synced.push_back({static_cast<std::uint64_t>(info.st_dev),static_cast<std::uint64_t>(info.st_ino)});
        if(++syncs==fail_sync){errno=EIO;return -1;}const auto result=LinuxFileIo::sync(fd);
        if(after_sync){after_sync(syncs);}return result;
    }
    int close(int fd) override {
        const auto result=LinuxFileIo::close(fd);if(fail_close){errno=EIO;return -1;}return result;
    }
    FileResult verify_allocation(int fd,std::uint64_t bytes) override {
        return mapping_error==FileError::none?LinuxFileIo::verify_allocation(fd,bytes):FileResult{mapping_error};
    }
};
TEST(DurableRecordReservation, CapacityAndAllAncestorNamesAreDurableBeforeAnyRecordBytes) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    ASSERT_TRUE(opened.files->create_directory("stage").ok());ASSERT_TRUE(opened.files->create_directory("stage/nested").ok());
    const std::array<FileAllocation,2> rows{{{"stage/nested/a",8192},{"stage/nested/b",4096}}};
    auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());ASSERT_TRUE(reserved.files);
    const auto inventory=reserved.files->inventory();ASSERT_EQ(inventory.records.size(),2U);
    EXPECT_EQ(inventory.root,observed_node(root.path));EXPECT_EQ(inventory.owner_lock,observed_node(root.path/"owner.lock"));
    EXPECT_EQ(inventory.records[0].parent,observed_node(root.path/"stage/nested"));
    EXPECT_EQ(inventory.records[0].file,observed_node(root.path/"stage/nested/a"));EXPECT_EQ(inventory.records[0].capacity_bytes,8192U);
    struct stat info{};ASSERT_EQ(::stat((root.path/"stage/nested/a").c_str(),&info),0);EXPECT_GT(info.st_blocks,0);
    EXPECT_EQ(get(root.path/"stage/nested/a"),std::string(8192,'\0'));EXPECT_EQ(io->writes,0U);
    const std::vector<FileNodeId> expected{inventory.owner_lock,inventory.records[0].file,inventory.records[1].file,
        observed_node(root.path/"stage/nested"),observed_node(root.path/"stage"),inventory.root};
    EXPECT_EQ(io->synced,expected);
    const std::string payload="{\"boot\":\"next\"}\n";
    ASSERT_TRUE(reserved.files->write_record(rows[0].path,payload).ok());
    EXPECT_EQ(observed_node(root.path/rows[0].path),inventory.records[0].file);
    EXPECT_EQ(get(root.path/rows[0].path),payload);EXPECT_EQ(reserved.files->inventory(),inventory);
    EXPECT_EQ(reserved.files->write_record(rows[0].path,payload).error,FileError::exists);
    EXPECT_EQ(get(root.path/rows[1].path),std::string(4096,'\0'));
}
TEST(DurableRecordReservation, StrictResumeRetainsTheOwnerLeaseAndWritesTheOriginalInode) {
    TempRoot root;RecordReservationInventory saved;
    const std::array<FileAllocation,1> rows{{{"future",4096}}};
    {auto fs=files(root.path);auto reserved=fs->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());saved=reserved.files->inventory();
        fs.reset();EXPECT_EQ(open_existing_durable_files(root.path).error,FileError::locked);}
    auto io=std::make_shared<RecordIo>();auto opened=open_existing_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    auto resumed=opened.files->resume_unused_records(saved,0);ASSERT_TRUE(resumed.ok());ASSERT_TRUE(resumed.files);
    EXPECT_EQ(resumed.files->inventory(),saved);EXPECT_GT(io->reads,0U);EXPECT_EQ(io->writes,0U);EXPECT_EQ(io->truncates,0U);
    opened.files.reset();EXPECT_EQ(open_existing_durable_files(root.path).error,FileError::locked);
    const std::string payload="future record with a different size\n";ASSERT_TRUE(resumed.files->write_record("future",payload).ok());
    EXPECT_EQ(observed_node(root.path/"future"),saved.records[0].file);EXPECT_EQ(get(root.path/"future"),payload);
    resumed.files.reset();auto again=open_existing_durable_files(root.path);ASSERT_TRUE(again.ok());
    EXPECT_FALSE(again.files->resume_unused_records(saved,0).ok());EXPECT_EQ(get(root.path/"future"),payload);
}
TEST(DurableRecordReservation, ReopeningAfterRootOrOwnerLockReplacementCannotAdoptOldCapacity) {
    for(const bool replace_root:{false,true}){
        TempRoot base;const auto root=base.path/"private";std::filesystem::create_directory(root);ASSERT_EQ(::chmod(root.c_str(),0700),0);
        RecordReservationInventory saved;
        {auto fs=files(root);const std::array<FileAllocation,1> rows{{{"future",64}}};auto reserved=fs->reserve_records(rows,0);
            ASSERT_TRUE(reserved.ok());saved=reserved.files->inventory();}
        if(replace_root){
            std::filesystem::rename(root,base.path/"old");std::filesystem::create_directory(root);ASSERT_EQ(::chmod(root.c_str(),0700),0);
            put(root/"owner.lock","");std::filesystem::rename(base.path/"old/future",root/"future");
        }else{std::filesystem::rename(root/"owner.lock",root/"old.lock");put(root/"owner.lock","");}
        EXPECT_EQ(observed_node(root/"future"),saved.records[0].file);auto reopened=open_existing_durable_files(root);ASSERT_TRUE(reopened.ok());
        EXPECT_EQ(reopened.files->resume_unused_records(saved,0).error,FileError::unsafe);EXPECT_EQ(get(root/"future"),std::string(64,'\0'));
    }
}
TEST(DurableRecordReservation, RevocationDuringReserveSyncDoesNotReachRecordBytes) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    bool live=true;const FileWork work{[](const void* value) noexcept{return *static_cast<const bool*>(value);},&live};
    io->after_sync=[&](unsigned call){if(call==1){live=false;}};
    const std::array<FileAllocation,1> rows{{{"future",64}}};auto failed=opened.files->reserve_records(rows,0,work);
    EXPECT_EQ(failed.error,FileError::cancelled);ASSERT_TRUE(failed.files);const std::string payload="blocked";
    EXPECT_EQ(failed.files->write_record("future",payload).error,FileError::cancelled);EXPECT_EQ(io->writes,0U);EXPECT_EQ(io->syncs,1U);
    EXPECT_EQ(get(root.path/"future"),std::string(64,'\0'));
}
TEST(DurableRecordReservation, RevocationDuringTruncateStopsBeforeAnotherSyncAndKeepsUnselectedPayload) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",64}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    bool live=true;const FileWork work{[](const void* value) noexcept{return *static_cast<const bool*>(value);},&live};
    io->syncs=0;io->before_truncate=[&]{live=false;};const std::string payload="unselected";
    EXPECT_EQ(reserved.files->write_record("future",payload,work).error,FileError::cancelled);EXPECT_EQ(io->syncs,0U);
    EXPECT_EQ(get(root.path/"future"),payload);EXPECT_EQ(reserved.files->write_record("future",payload).error,FileError::cancelled);
}
TEST(DurableRecordReservation, ProcessDeathAfterDurableCapacityCanResumeWithoutCreatingANewFile) {
    TempRoot root;int channel[2];ASSERT_EQ(::pipe(channel),0);
    struct Ids {FileNodeId root,lock,parent,file;};
    const auto child=::fork();ASSERT_GE(child,0);
    if(child==0){
        ::close(channel[0]);auto opened=open_durable_files(root.path);if(!opened.ok()){::_exit(91);}
        const std::array<FileAllocation,1> rows{{{"future",4096}}};auto reserved=opened.files->reserve_records(rows,0);
        if(!reserved.ok()){::_exit(92);}const auto& inventory=reserved.files->inventory();
        const Ids ids{inventory.root,inventory.owner_lock,inventory.records[0].parent,inventory.records[0].file};
        if(::write(channel[1],&ids,sizeof(ids))!=static_cast<ssize_t>(sizeof(ids))){::_exit(93);}::_exit(86);
    }
    ::close(channel[1]);Ids ids{};const auto count=::read(channel[0],&ids,sizeof(ids));::close(channel[0]);int status{};
    ASSERT_EQ(::waitpid(child,&status,0),child);ASSERT_TRUE(WIFEXITED(status));ASSERT_EQ(WEXITSTATUS(status),86);
    ASSERT_EQ(count,static_cast<ssize_t>(sizeof(ids)));const RecordReservationInventory saved{ids.root,ids.lock,{{"future",4096,ids.parent,ids.file}}};
    auto opened=open_existing_durable_files(root.path);ASSERT_TRUE(opened.ok());auto resumed=opened.files->resume_unused_records(saved,0);
    ASSERT_TRUE(resumed.ok());const std::string payload="new boot\n";ASSERT_TRUE(resumed.files->write_record("future",payload).ok());
    EXPECT_EQ(observed_node(root.path/"future"),ids.file);EXPECT_EQ(get(root.path/"future"),payload);
}
TEST(DurableRecordReservation, ResumeRefusesForeignIdentitiesAndPayloadWithoutAllocationOrRepair) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",4096}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto saved=reserved.files->inventory();reserved.files.reset();io->allocations=0;
    for(unsigned fault=0;fault<5;++fault){auto wrong=saved;
        switch(fault){case 0:++wrong.root.inode;break;case 1:++wrong.owner_lock.inode;break;case 2:++wrong.records[0].parent.inode;break;
            case 3:++wrong.records[0].file.inode;break;default:--wrong.records[0].capacity_bytes;break;}
        EXPECT_FALSE(opened.files->resume_unused_records(wrong,0).ok());EXPECT_EQ(io->allocations,0U);
    }
    put(root.path/"future",std::string(4095,'\0')+'x');EXPECT_EQ(observed_node(root.path/"future"),saved.records[0].file);
    EXPECT_EQ(opened.files->resume_unused_records(saved,0).error,FileError::unsafe);EXPECT_EQ(io->allocations,0U);
    EXPECT_EQ(get(root.path/"future"),std::string(4095,'\0')+'x');EXPECT_EQ(io->writes,0U);EXPECT_EQ(io->truncates,0U);
}
TEST(DurableRecordReservation, MissingReplacedAndAliasedReservationsAreNeverCreatedOrOverwritten) {
    for(unsigned fault=0;fault<5;++fault){
        TempRoot root;auto fs=files(root.path);ASSERT_TRUE(fs->create_directory("stage").ok());
        const std::array<FileAllocation,1> rows{{{"stage/future",16}}};auto reserved=fs->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
        const auto saved=reserved.files->inventory();reserved.files.reset();
        switch(fault){
        case 0:std::filesystem::remove(root.path/"stage/future");break;
        case 1:std::filesystem::rename(root.path/"stage/future",root.path/"stage/old");put(root.path/"stage/future",std::string(16,'\0'));break;
        case 2:std::filesystem::create_hard_link(root.path/"stage/future",root.path/"alias");break;
        case 3:ASSERT_EQ(::chmod((root.path/"stage/future").c_str(),0644),0);break;
        default:std::filesystem::rename(root.path/"stage",root.path/"old");ASSERT_TRUE(fs->create_directory("stage").ok());
            std::filesystem::rename(root.path/"old/future",root.path/"stage/future");break;
        }
        EXPECT_FALSE(fs->resume_unused_records(saved,0).ok());
        if(fault==0){EXPECT_FALSE(std::filesystem::exists(root.path/"stage/future"));}
        else{EXPECT_EQ(get(root.path/"stage/future"),std::string(16,'\0'));}
    }
}
TEST(DurableRecordReservation, QuotasAndRecordBoundariesRejectBeforePayloadAndPermitCorrectInput) {
    TempRoot root;auto fs=files(root.path);
    EXPECT_EQ(fs->reserve_records({},0).error,FileError::limit);
    const std::array<FileAllocation,1> too_big{{{"big",reserved_record_bytes_limit+1}}};
    EXPECT_EQ(fs->reserve_records(too_big,0).error,FileError::limit);EXPECT_FALSE(std::filesystem::exists(root.path/"big"));
    const std::array<FileAllocation,1> rows{{{"future",4}}};auto reserved=fs->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const std::string large="12345",payload="ok";
    EXPECT_EQ(reserved.files->write_record("future",{}).error,FileError::limit);
    EXPECT_EQ(reserved.files->write_record("future",large).error,FileError::limit);
    EXPECT_EQ(reserved.files->write_record("missing",payload).error,FileError::invalid_path);
    EXPECT_EQ(get(root.path/"future"),std::string(4,'\0'));ASSERT_TRUE(reserved.files->write_record("future",payload).ok());
    EXPECT_EQ(get(root.path/"future"),payload);
    RecordReservationInventory empty;EXPECT_EQ(fs->resume_unused_records(empty,0).error,FileError::limit);
    empty.records.assign(reserved_file_limit+1,{"future",4,{},{}});EXPECT_EQ(fs->resume_unused_records(empty,0).error,FileError::limit);
    const std::array<FileAllocation,1> maximum{{{"max",reserved_record_bytes_limit}}};auto exact=fs->reserve_records(maximum,0);ASSERT_TRUE(exact.ok());
    const std::string full(static_cast<std::size_t>(reserved_record_bytes_limit),'x');ASSERT_TRUE(exact.files->write_record("max",full).ok());
    EXPECT_EQ(get(root.path/"max"),full);
}
TEST(DurableRecordReservation, ResumeRejectsInvalidInventoryBeforeScanningAndUnupgradedAdaptersDeny) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",4}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto saved=reserved.files->inventory();reserved.files.reset();io->reads=0;io->allocations=0;
    for(const auto& name:{std::string(1025,'a'),std::string("../escape"),std::string("owner.lock")}){
        auto wrong=saved;wrong.records[0].path=name;EXPECT_EQ(opened.files->resume_unused_records(wrong,0).error,FileError::invalid_path);
        EXPECT_EQ(opened.files->verify_unused_records(wrong).error,FileError::invalid_path);
        EXPECT_EQ(opened.files->open_unused_records(wrong,0).error,FileError::invalid_path);
    }
    auto wrong=saved;wrong.records[0].capacity_bytes=reserved_record_bytes_limit+1;
    EXPECT_EQ(opened.files->resume_unused_records(wrong,0).error,FileError::limit);
    EXPECT_EQ(io->reads,0U);EXPECT_EQ(io->allocations,0U);EXPECT_EQ(get(root.path/"future"),std::string(4,'\0'));
    TempRoot other;auto control=std::make_shared<FaultControl>();FaultFiles unupgraded(files(other.path),control);
    EXPECT_EQ(unupgraded.reserve_records(rows,0,{}).error,FileError::unsupported);
    EXPECT_EQ(unupgraded.resume_unused_records(saved,0,{}).error,FileError::unsupported);
    EXPECT_EQ(unupgraded.verify_unused_records(saved,{}).error,FileError::unsupported);
    EXPECT_EQ(unupgraded.open_unused_records(saved,0,{}).error,FileError::unsupported);
    EXPECT_FALSE(std::filesystem::exists(other.path/"future"));
}
TEST(DurableRecordReservation, EveryReserveSyncFailureLeavesUnselectedCapacityAndCannotWrite) {
    for(unsigned failed=1;failed<=3;++failed){
        TempRoot root;auto io=std::make_shared<RecordIo>();io->fail_sync=failed;auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
        const std::array<FileAllocation,1> rows{{{"future",4096}}};auto reserved=opened.files->reserve_records(rows,0);
        EXPECT_EQ(reserved.error,FileError::io);ASSERT_TRUE(reserved.files);const std::string payload="blocked";
        EXPECT_EQ(reserved.files->write_record("future",payload).error,FileError::io);EXPECT_EQ(io->writes,0U);
        reserved.files.reset();EXPECT_EQ(get(root.path/"future"),std::string(4096,'\0'));
    }
}
TEST(DurableRecordReservation, AllocationAndFloorFailuresKeepPartialFilesWithoutWritePermission) {
    for(const int error:{ENOSPC,EOPNOTSUPP}){
        TempRoot root;auto io=std::make_shared<AllocationIo>();io->allocation_error=error;
        auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
        const std::array<FileAllocation,1> rows{{{"future",4096}}};auto failed=opened.files->reserve_records(rows,0);
        const auto wanted=error==ENOSPC?FileError::no_space:FileError::unsupported;EXPECT_EQ(failed.error,wanted);ASSERT_TRUE(failed.files);
        const std::string payload="record";EXPECT_EQ(failed.files->write_record("future",payload).error,wanted);
        failed.files.reset();EXPECT_TRUE(std::filesystem::exists(root.path/"future"));EXPECT_TRUE(get(root.path/"future").empty());
    }
    TempRoot root;auto fs=files(root.path);const std::array<FileAllocation,1> rows{{{"future",4096}}};
    auto failed=fs->reserve_records(rows,UINT64_MAX);EXPECT_EQ(failed.error,FileError::no_space);ASSERT_TRUE(failed.files);
    EXPECT_EQ(get(root.path/"future"),std::string(4096,'\0'));
}
TEST(DurableRecordReservation, ResumeAndSealHandleShortIoWithoutChangingTheReservedInode) {
    TempRoot root;auto io=std::make_shared<ShortIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",64}}};auto first=opened.files->reserve_records(rows,0);ASSERT_TRUE(first.ok());
    const auto saved=first.files->inventory();first.files.reset();auto resumed=opened.files->resume_unused_records(saved,0);ASSERT_TRUE(resumed.ok());
    const std::string payload="short io record\n";ASSERT_TRUE(resumed.files->write_record("future",payload).ok());
    EXPECT_GT(io->reads,2U);EXPECT_GT(io->writes,2U);EXPECT_EQ(get(root.path/"future"),payload);
    EXPECT_EQ(observed_node(root.path/"future"),saved.records[0].file);
}
TEST(DurableRecordReservation, SealFailureLatchesAndNeverDeletesOrOverwritesAnotherRecord) {
    for(unsigned fault=0;fault<4;++fault){
        TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
        const std::array<FileAllocation,2> rows{{{"future",4096},{"later",4096}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
        const auto saved=reserved.files->inventory();io->syncs=0;
        if(fault==0){io->truncate_error=ENOSPC;}else if(fault==1){io->fail_sync=1;}else if(fault==2){io->fail_close=true;}else{io->fail_sync=2;}
        const std::string payload="bounded record\n";EXPECT_FALSE(reserved.files->write_record("future",payload).ok());
        EXPECT_FALSE(reserved.files->write_record("later",payload).ok());EXPECT_EQ(get(root.path/"later"),std::string(4096,'\0'));
        EXPECT_EQ(observed_node(root.path/"future"),saved.records[0].file);reserved.files.reset();
        EXPECT_TRUE(get(root.path/"future").starts_with(payload));
        EXPECT_FALSE(opened.files->resume_unused_records(saved,0).ok());
    }
}
TEST(DurableRecordReservation, TruncateInterruptsAreBoundedAndResumeEofDoesNotAuthorizeWrite) {
    for(const unsigned interrupts:{2U,100U}){
        TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
        const std::array<FileAllocation,1> rows{{{"future",64}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
        io->truncate_interrupts=interrupts;const std::string payload="record";
        EXPECT_EQ(reserved.files->write_record("future",payload).error,interrupts==2?FileError::none:FileError::io);
        EXPECT_LE(io->truncates,32U);
    }
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",64}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto saved=reserved.files->inventory();reserved.files.reset();io->read_eof=true;io->allocations=0;
    EXPECT_EQ(opened.files->resume_unused_records(saved,0).error,FileError::io);EXPECT_EQ(io->allocations,0U);EXPECT_EQ(io->writes,0U);
}
TEST(DurableRecordReservation, CancellationAndReplacementKeepEvidenceAndForeignNamesUntouched) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const FileWork denied{[](const void*) noexcept{return false;},nullptr};const std::array<FileAllocation,1> rows{{{"future",64}}};
    EXPECT_EQ(opened.files->reserve_records(rows,0,denied).error,FileError::cancelled);EXPECT_FALSE(std::filesystem::exists(root.path/"future"));
    auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());const std::string payload="record";
    EXPECT_EQ(reserved.files->write_record("future",payload,denied).error,FileError::cancelled);
    EXPECT_EQ(reserved.files->write_record("future",payload).error,FileError::cancelled);EXPECT_EQ(io->writes,0U);
    reserved.files.reset();const std::array<FileAllocation,1> second{{{"other",64}}};auto next=opened.files->reserve_records(second,0);ASSERT_TRUE(next.ok());
    io->before_write=[&]{std::filesystem::rename(root.path/"other",root.path/"old");put(root.path/"other","foreign");};
    EXPECT_EQ(next.files->write_record("other",payload).error,FileError::unsafe);EXPECT_EQ(get(root.path/"other"),"foreign");
}
TEST(DurableRecordReservation, VerificationReadsTheOriginalInodeBeforeAndAfterPublicationWithoutMutation) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"stage",4096}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();const std::string body="sealed record\n";ASSERT_TRUE(reserved.files->write_record("stage",body).ok());
    ASSERT_TRUE(opened.files->write_new("main","old").ok());io->allocations=0;io->writes=0;io->truncates=0;io->syncs=0;
    EXPECT_TRUE(opened.files->verify_reserved_record(inventory,"stage","stage",body).ok());
    ASSERT_TRUE(opened.files->replace_file("stage","main").ok());
    EXPECT_TRUE(opened.files->verify_reserved_record(inventory,"stage","main",body).ok());
    EXPECT_EQ(observed_node(root.path/"main"),inventory.records[0].file);
    EXPECT_EQ(io->allocations,0U);EXPECT_EQ(io->writes,0U);EXPECT_EQ(io->truncates,0U);EXPECT_EQ(io->syncs,0U);
}
TEST(DurableRecordReservation, VerificationRejectsSamePayloadOnAnotherInodeAndChangedScope) {
    TempRoot root;auto fs=files(root.path);const std::array<FileAllocation,1> rows{{{"stage",64}}};auto reserved=fs->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();const std::string body="payload";ASSERT_TRUE(reserved.files->write_record("stage",body).ok());
    put(root.path/"foreign",body);EXPECT_EQ(fs->verify_reserved_record(inventory,"stage","foreign",body).error,FileError::unsafe);
    const std::string wrong="changed";EXPECT_EQ(fs->verify_reserved_record(inventory,"stage","stage",wrong).error,FileError::unsafe);
    auto changed=inventory;++changed.owner_lock.inode;EXPECT_EQ(fs->verify_reserved_record(changed,"stage","stage",body).error,FileError::unsafe);
    changed=inventory;changed.records.push_back(changed.records.front());EXPECT_EQ(fs->verify_reserved_record(changed,"stage","stage",body).error,FileError::invalid_path);
    const FileWork denied{[](const void*) noexcept{return false;},nullptr};EXPECT_EQ(fs->verify_reserved_record(inventory,"stage","stage",body,denied).error,FileError::cancelled);
    EXPECT_EQ(get(root.path/"stage"),body);EXPECT_EQ(get(root.path/"foreign"),body);
}
TEST(DurableRecordReservation, VerificationReportsShortReadAndCloseErrorsWithoutRepair) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"stage",64}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();const std::string body="payload";ASSERT_TRUE(reserved.files->write_record("stage",body).ok());
    io->read_eof=true;EXPECT_EQ(opened.files->verify_reserved_record(inventory,"stage","stage",body).error,FileError::io);
    io->read_eof=false;io->fail_close=true;EXPECT_EQ(opened.files->verify_reserved_record(inventory,"stage","stage",body).error,FileError::io);
    EXPECT_EQ(get(root.path/"stage"),body);EXPECT_EQ(observed_node(root.path/"stage"),inventory.records[0].file);
}
TEST(DurableRecordReservation, StrictCapacityVerificationIsReadOnlyAndOpenNeverAllocates) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",4096}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();reserved.files.reset();const auto allocations=io->allocations,syncs=io->syncs,writes=io->writes;
    EXPECT_TRUE(opened.files->verify_unused_records(inventory).ok());EXPECT_EQ(io->allocations,allocations);EXPECT_EQ(io->syncs,syncs);EXPECT_EQ(io->writes,writes);
    auto strict=opened.files->open_unused_records(inventory,0);ASSERT_TRUE(strict.ok());ASSERT_TRUE(strict.files);EXPECT_EQ(strict.files->inventory(),inventory);
    EXPECT_EQ(io->allocations,allocations);ASSERT_TRUE(strict.files->write_record("future",std::string_view("written")).ok());
    EXPECT_EQ(observed_node(root.path/"future"),inventory.records[0].file);EXPECT_EQ(get(root.path/"future"),"written");
    EXPECT_FALSE(opened.files->verify_unused_records(inventory).ok());EXPECT_EQ(io->allocations,allocations);
}
TEST(DurableRecordReservation, StrictCapacityLossIsNotRepaired) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",4096}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();reserved.files.reset();const auto allocations=io->allocations;
    const auto path=root.path/"future";const int fd=::open(path.c_str(),O_RDWR|O_CLOEXEC);ASSERT_GE(fd,0);
    const auto punched=::fallocate(fd,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,4096);const auto closed=::close(fd);ASSERT_EQ(punched,0);ASSERT_EQ(closed,0);
    struct stat before{};ASSERT_EQ(::stat(path.c_str(),&before),0);ASSERT_EQ(before.st_blocks,0);
    EXPECT_EQ(opened.files->verify_unused_records(inventory).error,FileError::unsafe);
    EXPECT_EQ(opened.files->open_unused_records(inventory,0).error,FileError::unsafe);EXPECT_EQ(io->allocations,allocations);
    struct stat after{};ASSERT_EQ(::stat(path.c_str(),&after),0);EXPECT_EQ(after.st_ino,before.st_ino);EXPECT_EQ(after.st_blocks,0);EXPECT_EQ(get(path),std::string(4096,'\0'));
}
TEST(DurableRecordReservation, StrictMappingReadAndCloseFailuresRefuseWithoutRepair) {
    TempRoot root;auto io=std::make_shared<RecordIo>();auto opened=open_durable_files(root.path,io);ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",4096}}};auto reserved=opened.files->reserve_records(rows,0);ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();reserved.files.reset();const auto allocations=io->allocations,syncs=io->syncs;
    io->mapping_error=FileError::unsupported;EXPECT_EQ(opened.files->verify_unused_records(inventory).error,FileError::unsupported);
    EXPECT_EQ(opened.files->open_unused_records(inventory,0).error,FileError::unsupported);io->mapping_error=FileError::none;
    io->read_eof=true;EXPECT_EQ(opened.files->verify_unused_records(inventory).error,FileError::io);io->read_eof=false;
    io->fail_close=true;EXPECT_EQ(opened.files->verify_unused_records(inventory).error,FileError::io);io->fail_close=false;
    EXPECT_EQ(io->allocations,allocations);EXPECT_EQ(io->syncs,syncs);EXPECT_EQ(io->writes,0U);
    EXPECT_TRUE(opened.files->verify_unused_records(inventory).ok());
}

TEST(DurableRecordReservation, StrictCapacityChecksEveryReturnedByteOfShortReads) {
    TempRoot root;
    auto io=std::make_shared<RecordIo>();
    auto opened=open_durable_files(root.path,io);
    ASSERT_TRUE(opened.ok());
    constexpr unsigned chunk_bytes=4096;
    const std::array<FileAllocation,1> rows{{{"future",2*chunk_bytes+3}}};
    auto reserved=opened.files->reserve_records(rows,0);
    ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();
    reserved.files.reset();
    io->max_read_bytes=chunk_bytes;
    const auto initial_reads=io->reads;
    ASSERT_TRUE(opened.files->verify_unused_records(inventory).ok());
    EXPECT_EQ(io->reads-initial_reads,3U);

    for(const off_t offset:std::array<off_t,3>{0,chunk_bytes-1,2*chunk_bytes+2}){
        const int fd=::open((root.path/"future").c_str(),O_WRONLY|O_CLOEXEC);
        ASSERT_GE(fd,0);
        const char nonzero='x',zero='\0';
        const auto written=::pwrite(fd,&nonzero,1,offset);
        const auto rejected=opened.files->verify_unused_records(inventory);
        const auto restored=::pwrite(fd,&zero,1,offset);
        const auto closed=::close(fd);
        ASSERT_EQ(written,1);
        ASSERT_EQ(restored,1);
        ASSERT_EQ(closed,0);
        EXPECT_EQ(rejected.error,FileError::unsafe) << offset;
        EXPECT_TRUE(opened.files->verify_unused_records(inventory).ok());
    }
    struct ReadLimit {
        const RecordIo& io;
        unsigned first_read;
    } limit{*io,io->reads+1};
    const FileWork stop_after_read{[](const void* context) noexcept {
        const auto& value=*static_cast<const ReadLimit*>(context);
        return value.io.reads<value.first_read;
    },&limit};
    EXPECT_EQ(opened.files->verify_unused_records(inventory,stop_after_read).error,FileError::cancelled);
    EXPECT_TRUE(opened.files->verify_unused_records(inventory).ok());
}

TEST(DurableRecordReservation, StrictCapacityRejectsSameBytesInodeReplacementAfterRead) {
    TempRoot root;
    auto io=std::make_shared<RecordIo>();
    auto opened=open_durable_files(root.path,io);
    ASSERT_TRUE(opened.ok());
    const std::array<FileAllocation,1> rows{{{"future",4096}}};
    auto reserved=opened.files->reserve_records(rows,0);
    ASSERT_TRUE(reserved.ok());
    const auto inventory=reserved.files->inventory();
    reserved.files.reset();
    const auto path=root.path/"future";
    const auto old=root.path/"old";
    io->after_read=[&] {
        std::filesystem::rename(path,old);
        put(path,std::string(4096,'\0'));
        ASSERT_EQ(::chmod(path.c_str(),0600),0);
    };
    EXPECT_EQ(opened.files->verify_unused_records(inventory).error,FileError::unsafe);
    EXPECT_EQ(observed_node(old),inventory.records.front().file);
    EXPECT_NE(observed_node(path),inventory.records.front().file);
}
std::array<FileEntry,2> exchange_files_fixture(DurableFiles& fs){
    const std::array<FileAllocation,2> wanted{{{"left",4096},{"right",4096}}};
    auto reserved=fs.reserve_new_files(wanted,0);
    if(!reserved.ok()||!reserved.files){throw std::runtime_error("exchange fixture reserve");}
    const std::string left(4096,'a'),right(4096,'b');
    if(!reserved.files->append("left",std::span(left)).ok()||!reserved.files->append("right",std::span(right)).ok()||
       !reserved.files->finish().ok()||!fs.sync_directory("").ok()){throw std::runtime_error("exchange fixture sync");}
    const auto all=fs.list("",3);if(!all.ok()){throw std::runtime_error("exchange fixture list");}
    std::array<FileEntry,2> out;
    for(const auto& row:all.entries){if(row.name=="left"){out[0]=row;}if(row.name=="right"){out[1]=row;}}
    return out;
}
TEST(DurableAllocatedExchange, AtomicExchangeKeepsBothOriginalInodesAndTheirCapacity){
    TempRoot root;auto fs=files(root.path);auto entries=exchange_files_fixture(*fs);
    const auto original_left=entries[0].identity,original_right=entries[1].identity;
    for(unsigned i=0;i<6;++i){
        ASSERT_TRUE(fs->exchange_allocated_files(entries[0],entries[1]).ok());ASSERT_TRUE(fs->sync_directory("").ok());
        EXPECT_EQ(fs->read("left",4096).bytes,std::string(4096,i%2==0?'b':'a'));
        const auto listing=fs->list("",3);ASSERT_TRUE(listing.ok());EXPECT_EQ(listing.entries.size(),3U);
        for(const auto& row:listing.entries){if(row.name=="left"){entries[0]=row;}if(row.name=="right"){entries[1]=row;}}
        EXPECT_EQ(entries[0].identity,i%2==0?original_right:original_left);
        EXPECT_EQ(entries[1].identity,i%2==0?original_left:original_right);
        EXPECT_TRUE(fs->verify_allocated_file(entries[0]).ok());EXPECT_TRUE(fs->verify_allocated_file(entries[1]).ok());
    }
}
TEST(DurableAllocatedExchange, StaleIdentityOrMissingExtentCannotExchangeNames){
    TempRoot root;auto fs=files(root.path);const auto entries=exchange_files_fixture(*fs);
    auto stale=entries[0];++stale.identity.inode;
    EXPECT_FALSE(fs->exchange_allocated_files(stale,entries[1]).ok());
    EXPECT_EQ(fs->read("right",4096).bytes,std::string(4096,'b'));
    const int fd=::open((root.path/"left").c_str(),O_RDWR|O_CLOEXEC);ASSERT_GE(fd,0);
    ASSERT_EQ(::fallocate(fd,FALLOC_FL_PUNCH_HOLE|FALLOC_FL_KEEP_SIZE,0,4096),0);ASSERT_EQ(::close(fd),0);
    EXPECT_FALSE(fs->exchange_allocated_files(entries[0],entries[1]).ok());
    EXPECT_EQ(fs->read("right",4096).bytes,std::string(4096,'b'));
}
TEST(DurableAllocatedExchange, CancellationAfterExchangeReportsAmbiguousCompletionWithoutUndo){
    TempRoot root;auto fs=files(root.path);const auto entries=exchange_files_fixture(*fs);
    const FileWork cancelled{[](const void*) noexcept{return false;},nullptr};
    EXPECT_EQ(fs->exchange_allocated_files(entries[0],entries[1],cancelled).error,FileError::cancelled);
    struct State {std::filesystem::path left;FileNodeId next;};const State state{root.path/"left",entries[1].identity};
    const FileWork until_exchange{[](const void* context) noexcept{
        const auto& value=*static_cast<const State*>(context);struct stat info{};
        return ::stat(value.left.c_str(),&info)==0&&static_cast<std::uint64_t>(info.st_ino)!=value.next.inode;
    },&state};
    EXPECT_EQ(fs->exchange_allocated_files(entries[0],entries[1],until_exchange).error,FileError::cancelled);
    EXPECT_EQ(fs->read("left",4096).bytes,std::string(4096,'b'));
    EXPECT_EQ(fs->read("right",4096).bytes,std::string(4096,'a'));
}
}  // namespace
